#include "components/AI/ClaudeCodeRunner.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include "components/AI/AiSettings.h"
#include <QStandardPaths>
#include <QTimer>
#include <QVersionNumber>
#include <QDebug>

namespace {
const char* SETTINGS_PATH_KEY = "claudeExecutable";
constexpr int AUX_TIMEOUT_MS = 20000;
constexpr int LOGIN_TIMEOUT_MS = 5 * 60 * 1000;

bool looksLikeAuthError(const QString& text)
{
    return text.contains("Not logged in", Qt::CaseInsensitive)
        || text.contains("/login", Qt::CaseInsensitive)
        || text.contains("Invalid API key", Qt::CaseInsensitive)
        || text.contains("authentication_error", Qt::CaseInsensitive)
        || text.contains("OAuth token has expired", Qt::CaseInsensitive);
}
} // namespace

ClaudeCodeRunner::ClaudeCodeRunner(QObject* parent) : QObject(parent)
{
    AI_SETTINGS;
    m_configuredExecutable = aiSettings.value(SETTINGS_PATH_KEY).toString();
    m_executable = !m_configuredExecutable.isEmpty() ? m_configuredExecutable : detectExecutable();
}

ClaudeCodeRunner::~ClaudeCodeRunner()
{
    for (QProcess* p : {m_process, m_auxProcess}) {
        if (p && p->state() != QProcess::NotRunning) {
            p->disconnect(this);
            p->kill();
            p->waitForFinished(1000);
        }
    }
}

void ClaudeCodeRunner::setExecutablePath(const QString& path)
{
    AI_SETTINGS;
    aiSettings.setValue(SETTINGS_PATH_KEY, path);
    m_configuredExecutable = path;
    m_executable = path.isEmpty() ? detectExecutable() : path;
}

namespace {
/// Newest Claude Code binary bundled by another Anthropic application, in folders
/// named after the Claude Code version, e.g. <base>/2.1.354/<hash>/claude.
QString newestBundledBinary(const QString& baseDir, const QString& relativeBinary)
{
    QDir base(baseDir);
    if (!base.exists())
        return QString();

    QString best;
    QVersionNumber bestVersion;
    for (const QString& versionDir : base.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QVersionNumber version = QVersionNumber::fromString(versionDir);
        if (version.isNull() || version < bestVersion)
            continue;
        // One more level (build hash) may sit between the version folder and the binary
        QStringList paths{base.filePath(versionDir + "/" + relativeBinary)};
        for (const QString& sub : QDir(base.filePath(versionDir)).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            paths << base.filePath(versionDir + "/" + sub + "/" + relativeBinary);
        for (const QString& p : paths) {
            if (QFileInfo(p).isExecutable()) {
                best = p;
                bestVersion = version;
                break;
            }
        }
    }
    return best;
}

/// Claude Code binary shipped inside the VS Code / Cursor extension (anthropic.claude-code-<version>-<platform>).
QString newestExtensionBinary(const QString& extensionsDir, const QString& binaryName)
{
    QString best;
    QVersionNumber bestVersion;
    const QStringList dirs = QDir(extensionsDir).entryList({"anthropic.claude-code-*"}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& dir : dirs) {
        const QVersionNumber version = QVersionNumber::fromString(dir.mid(QString("anthropic.claude-code-").size()));
        const QString path = extensionsDir + "/" + dir + "/resources/native-binary/" + binaryName;
        if (!version.isNull() && version >= bestVersion && QFileInfo(path).isExecutable()) {
            best = path;
            bestVersion = version;
        }
    }
    return best;
}
} // namespace

QString ClaudeCodeRunner::detectExecutable()
{
    // 1. A standalone Claude Code installation (PATH, then the usual install locations,
    //    since GUI applications do not always inherit the shell PATH)
    QString found = QStandardPaths::findExecutable("claude");
    if (!found.isEmpty())
        return found;

    const QString home = QDir::homePath();
#ifdef Q_OS_WIN
    const QString binaryName = "claude.exe";
    const QString appData = qEnvironmentVariable("APPDATA");
    QStringList candidates{
        home + "/.local/bin/claude.exe",      // native installer
        appData + "/npm/claude.cmd",          // npm global
    };
    const QString desktopBundle = appData + "/Claude/claude-code";
#elif defined(Q_OS_MACOS)
    const QString binaryName = "claude";
    QStringList candidates{
        home + "/.local/bin/claude",          // native installer
        "/opt/homebrew/bin/claude",           // Homebrew (Apple Silicon)
        "/usr/local/bin/claude",
        home + "/.npm-global/bin/claude",
        home + "/.claude/local/claude",
    };
    const QString desktopBundle = home + "/Library/Application Support/Claude/claude-code";
#else
    const QString binaryName = "claude";
    QStringList candidates{
        home + "/.local/bin/claude",          // native installer
        home + "/.claude/local/claude",       // legacy local install
        "/usr/local/bin/claude",
        home + "/.npm-global/bin/claude",
        "/usr/bin/claude",
    };
    const QString desktopBundle = home + "/.config/Claude/claude-code";
#endif
    for (const QString& c : candidates) {
        if (QFileInfo(c).isExecutable())
            return c;
    }

    // 2. The Claude Code binary bundled with Claude Desktop (same Claude account as the desktop app)
    found = newestBundledBinary(desktopBundle, binaryName);
    if (!found.isEmpty())
        return found;

    // 3. The Claude Code binary bundled with the VS Code / Cursor extension
    for (const QString& ext : {home + "/.vscode/extensions", home + "/.cursor/extensions"}) {
        found = newestExtensionBinary(ext, binaryName);
        if (!found.isEmpty())
            return found;
    }
    return QString();
}

QString ClaudeCodeRunner::workingDirectory() const
{
    // Neutral, empty folder: Claude Code must not pick up a project's .mcp.json, hooks or files
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/ai-workspace";
    QDir().mkpath(dir);
    return dir;
}

// ---------------------------------------------------------------------------
// Installation & authentication
// ---------------------------------------------------------------------------

void ClaudeCodeRunner::checkInstallation()
{
    if (m_auxProcess && m_auxProcess->state() != QProcess::NotRunning)
        return;

    if (m_executable.isEmpty() || !QFileInfo(m_executable).isExecutable()) {
        reportInvalidExecutable(m_executable.isEmpty() ? QString() : tr("%1 does not exist or is not executable.").arg(m_executable));
        return;
    }

    // Do not even start the Claude Desktop GUI application: it would open a window
    const QString fileName = QFileInfo(m_executable).fileName();
    if (fileName.startsWith("claude-desktop", Qt::CaseInsensitive) || m_executable.contains(".app/Contents/MacOS/Claude")
        || fileName.compare("Claude.exe", Qt::CaseSensitive) == 0) {
        reportInvalidExecutable(tr("%1 is the Claude Desktop application, not the Claude Code command-line tool.").arg(m_executable));
        return;
    }

    if (m_auxProcess)
        m_auxProcess->deleteLater();
    m_auxProcess = new QProcess(this);
    m_auxProcess->setWorkingDirectory(workingDirectory());
    connect(m_auxProcess, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        const QString version = QString::fromUtf8(m_auxProcess->readAllStandardOutput()).trimmed();
        // e.g. "2.1.354 (Claude Code)". Anything else (Claude Desktop, another program) cannot be driven.
        if (status != QProcess::NormalExit || exitCode != 0 || !version.contains("Claude Code")) {
            reportInvalidExecutable(tr("%1 is not the Claude Code command-line tool.").arg(QFileInfo(m_executable).fileName()));
            return;
        }
        runAuthStatus(version.section(' ', 0, 0));
    });
    connect(m_auxProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            reportInvalidExecutable(tr("Unable to start %1.").arg(m_executable));
    });
    QTimer::singleShot(AUX_TIMEOUT_MS, m_auxProcess, [p = m_auxProcess]() { if (p->state() != QProcess::NotRunning) p->kill(); });
    m_auxProcess->start(m_executable, {"--version"});
}

void ClaudeCodeRunner::reportInvalidExecutable(const QString& problem)
{
    // A manually configured path that does not work: fall back once to automatic detection
    if (!m_configuredExecutable.isEmpty() && m_executable == m_configuredExecutable) {
        const QString detected = detectExecutable();
        if (!detected.isEmpty() && detected != m_executable) {
            qWarning() << "Configured Claude executable rejected:" << problem << "- using" << detected;
            setExecutablePath(QString()); // back to automatic detection
            m_executable = detected;
            QTimer::singleShot(0, this, &ClaudeCodeRunner::checkInstallation);
            return;
        }
    }
    emit installationChecked(false, QString(), false, QString(), problem);
}

void ClaudeCodeRunner::runAuthStatus(const QString& version)
{
    m_auxProcess->deleteLater();
    m_auxProcess = new QProcess(this);
    m_auxProcess->setWorkingDirectory(workingDirectory());
    connect(m_auxProcess, &QProcess::finished, this, [this, version](int exitCode, QProcess::ExitStatus) {
        // `claude auth status` prints JSON and exits with 0 when logged in, 1 otherwise
        const QJsonDocument doc = QJsonDocument::fromJson(m_auxProcess->readAllStandardOutput());
        const QString authMethod = doc.object().value("authMethod").toString();
        const bool loggedIn = exitCode == 0 && authMethod != "none";
        emit installationChecked(true, version, loggedIn, authMethod, QString());
    });
    QTimer::singleShot(AUX_TIMEOUT_MS, m_auxProcess, [p = m_auxProcess]() { if (p->state() != QProcess::NotRunning) p->kill(); });
    m_auxProcess->start(m_executable, {"auth", "status"});
}

void ClaudeCodeRunner::startLogin()
{
    if (m_executable.isEmpty()) {
        emit loginFinished(false, tr("Claude Code is not installed."));
        return;
    }
    if (m_auxProcess && m_auxProcess->state() != QProcess::NotRunning) {
        emit loginFinished(false, tr("Another Claude Code command is already running."));
        return;
    }

    if (m_auxProcess)
        m_auxProcess->deleteLater();
    m_auxProcess = new QProcess(this);
    m_auxProcess->setWorkingDirectory(workingDirectory());
    m_auxProcess->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_auxProcess, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        const QString output = QString::fromUtf8(m_auxProcess->readAll()).trimmed();
        const bool ok = status == QProcess::NormalExit && exitCode == 0;
        emit loginFinished(ok, output);
    });
    connect(m_auxProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            emit loginFinished(false, m_auxProcess->errorString());
    });
    QTimer::singleShot(LOGIN_TIMEOUT_MS, m_auxProcess, [p = m_auxProcess]() { if (p->state() != QProcess::NotRunning) p->kill(); });

    // Opens the browser on the Claude sign-in page (subscription account)
    m_auxProcess->start(m_executable, {"auth", "login"});
}

// ---------------------------------------------------------------------------
// Conversation
// ---------------------------------------------------------------------------

bool ClaudeCodeRunner::isRunning() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

void ClaudeCodeRunner::run(const QString& prompt, const RunOptions& options)
{
    if (isRunning())
        return;
    if (m_executable.isEmpty()) {
        emit finished(false, tr("Claude Code (the `claude` command) was not found."), 0.0);
        return;
    }

    QStringList args{
        "-p", prompt,
        "--output-format", "stream-json",
        "--verbose",
        "--include-partial-messages",
        "--mcp-config", QString::fromUtf8(QJsonDocument(options.mcpConfig).toJson(QJsonDocument::Compact)),
        "--strict-mcp-config",          // ignore any other MCP server configured by the user
        "--tools", "",                  // no built-in tool (no shell, no file access)
        "--allowedTools", options.allowedTools,
        "--max-turns", QString::number(options.maxTurns),
    };
    if (!options.appendSystemPrompt.isEmpty())
        args << "--append-system-prompt" << options.appendSystemPrompt;
    if (!options.model.isEmpty())
        args << "--model" << options.model;
    if (!m_sessionId.isEmpty())
        args << "--resume" << m_sessionId;

    if (m_process)
        m_process->deleteLater();
    m_process = new QProcess(this);
    m_process->setWorkingDirectory(workingDirectory());
    m_stdoutBuffer.clear();
    m_stderrBuffer.clear();
    m_sawStreamEvents = false;
    m_gotResult = false;
    m_canceled = false;

    connect(m_process, &QProcess::readyReadStandardOutput, this, &ClaudeCodeRunner::onReadyReadStdout);
    connect(m_process, &QProcess::readyReadStandardError, this, [this]() {
        m_stderrBuffer += m_process->readAllStandardError();
    });
    connect(m_process, &QProcess::finished, this, &ClaudeCodeRunner::onProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            emit finished(false, tr("Unable to start Claude Code: %1").arg(m_process->errorString()), 0.0);
    });

    qInfo() << "Starting Claude Code analysis" << (m_sessionId.isEmpty() ? "(new session)" : "(resumed session)");
    m_process->start(m_executable, args);
    m_process->closeWriteChannel();
    emit started();
}

void ClaudeCodeRunner::cancel()
{
    if (!isRunning())
        return;
    m_canceled = true;
    m_process->terminate();
    QTimer::singleShot(3000, m_process, [p = m_process]() { if (p->state() != QProcess::NotRunning) p->kill(); });
}

void ClaudeCodeRunner::onReadyReadStdout()
{
    m_stdoutBuffer += m_process->readAllStandardOutput();
    int newline;
    while ((newline = m_stdoutBuffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_stdoutBuffer.left(newline).trimmed();
        m_stdoutBuffer.remove(0, newline + 1);
        if (line.isEmpty())
            continue;
        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (doc.isObject())
            handleEvent(doc.object());
    }
}

void ClaudeCodeRunner::handleEvent(const QJsonObject& event)
{
    const QString type = event.value("type").toString();

    if (type == "system" && event.value("subtype").toString() == "init") {
        const QString sessionId = event.value("session_id").toString();
        if (!sessionId.isEmpty())
            m_sessionId = sessionId;
        for (const QJsonValue& server : event.value("mcp_servers").toArray()) {
            const QJsonObject s = server.toObject();
            emit mcpServerStatus(s.value("name").toString(), s.value("status").toString());
        }
        return;
    }

    if (type == "stream_event") {
        m_sawStreamEvents = true;
        const QJsonObject e = event.value("event").toObject();
        const QString eventType = e.value("type").toString();
        if (event.value("parent_tool_use_id").isString())
            return; // ignore sub-agent output
        if (eventType == "content_block_start" && e.value("content_block").toObject().value("type").toString() == "text") {
            emit textBlockStarted();
        } else if (eventType == "content_block_delta") {
            const QJsonObject delta = e.value("delta").toObject();
            if (delta.value("type").toString() == "text_delta")
                emit textDelta(delta.value("text").toString());
        }
        return;
    }

    if (type == "assistant") {
        if (event.value("parent_tool_use_id").isString())
            return;
        const QJsonArray content = event.value("message").toObject().value("content").toArray();
        for (const QJsonValue& v : content) {
            const QJsonObject block = v.toObject();
            const QString blockType = block.value("type").toString();
            if (blockType == "tool_use") {
                emit toolUseStarted(block.value("name").toString(), block.value("input").toObject());
            } else if (blockType == "text" && !m_sawStreamEvents) {
                // Fallback for CLI versions without partial messages
                emit textBlockStarted();
                emit textDelta(block.value("text").toString());
            }
        }
        return;
    }

    if (type == "result") {
        m_gotResult = true;
        const QString sessionId = event.value("session_id").toString();
        if (!sessionId.isEmpty())
            m_sessionId = sessionId;

        const bool isError = event.value("is_error").toBool() || event.value("subtype").toString().startsWith("error");
        const QString resultText = event.value("result").toString();
        const double cost = event.value("total_cost_usd").toDouble();

        if (isError && looksLikeAuthError(resultText))
            emit authenticationRequired();

        QString message = resultText;
        if (isError && message.isEmpty())
            message = tr("Claude Code stopped: %1").arg(event.value("subtype").toString());

        // Reported when the process exits, so that isRunning() is false for the receivers
        m_resultSuccess = !isError;
        m_resultMessage = isError ? message : QString();
        m_resultCost = cost;
    }
}

void ClaudeCodeRunner::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
    // Flush a last line without trailing newline
    if (!m_stdoutBuffer.trimmed().isEmpty()) {
        m_stdoutBuffer += '\n';
        onReadyReadStdout();
    }
    if (m_gotResult) {
        emit finished(m_resultSuccess, m_resultMessage, m_resultCost);
        return;
    }

    if (m_canceled) {
        emit finished(false, tr("Analysis canceled."), 0.0);
        return;
    }

    QString error = QString::fromUtf8(m_stderrBuffer).trimmed();
    if (looksLikeAuthError(error))
        emit authenticationRequired();
    if (error.isEmpty())
        error = tr("Claude Code exited unexpectedly (code %1).").arg(status == QProcess::NormalExit ? exitCode : -1);
    emit finished(false, error, 0.0);
}
