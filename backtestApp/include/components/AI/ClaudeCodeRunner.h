#pragma once

#include <QObject>
#include <QJsonObject>
#include <QProcess>
#include <QString>
#include <QStringList>

class QTimer;

/**
 * @brief Drives the user's own Claude Code CLI (`claude`) in non-interactive mode.
 *
 * The app never handles Anthropic credentials: the analysis runs inside the Claude Code
 * installation of the user, authenticated with their own account (Pro/Max subscription
 * via `claude auth login`). Claude Code connects back to the local McpServer to read the
 * backtest data through MCP tools.
 *
 * Output is read as stream-json and re-emitted as Qt signals (text deltas, tool calls,
 * final result). The Claude Code session id is kept so that follow-up questions continue
 * the same conversation (--resume).
 */
class ClaudeCodeRunner : public QObject
{
    Q_OBJECT

public:
    struct RunOptions {
        QJsonObject mcpConfig;        ///< {"mcpServers": {...}} passed with --mcp-config
        QString allowedTools;         ///< e.g. "mcp__backtest__*"
        QString appendSystemPrompt;   ///< Extra system instructions
        QString model;                ///< Alias ("opus", "sonnet"...) or empty for the user's default
        int maxTurns = 40;
    };

    explicit ClaudeCodeRunner(QObject* parent = nullptr);
    ~ClaudeCodeRunner() override;

    // ---- Installation / account ----
    QString executablePath() const { return m_executable; }
    void setExecutablePath(const QString& path); ///< Persisted in QSettings; empty = auto-detect
    static QString detectExecutable();

    /// Asynchronously runs `claude --version` then `claude auth status`; emits installationChecked().
    void checkInstallation();
    /// Runs `claude auth login` (opens the browser for the Claude account sign-in); emits loginFinished().
    void startLogin();

    // ---- Conversation ----
    bool isRunning() const;
    bool hasSession() const { return !m_sessionId.isEmpty(); }
    void resetSession() { m_sessionId.clear(); }

    /// Send a prompt. Continues the current session if there is one.
    void run(const QString& prompt, const RunOptions& options);
    void cancel();

signals:
    /// problem: why no usable Claude Code was found (empty when installed)
    void installationChecked(bool installed, const QString& version, bool loggedIn, const QString& authMethod,
                             const QString& problem);
    void loginFinished(bool success, const QString& message);

    void started();
    void textBlockStarted();
    void textDelta(const QString& text);
    void toolUseStarted(const QString& toolName, const QJsonObject& input);
    void mcpServerStatus(const QString& serverName, const QString& status);
    void finished(bool success, const QString& message, double costUsd);
    void authenticationRequired();

private slots:
    void onReadyReadStdout();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);

private:
    void handleEvent(const QJsonObject& event);
    QString workingDirectory() const;
    void runAuthStatus(const QString& version);
    void reportInvalidExecutable(const QString& problem);

    QString m_executable;
    QString m_configuredExecutable;     ///< Path chosen by the user (empty = automatic detection)
    QProcess* m_process = nullptr;
    QProcess* m_auxProcess = nullptr;   ///< --version / auth status / auth login
    QByteArray m_stdoutBuffer;
    QByteArray m_stderrBuffer;
    QString m_sessionId;
    bool m_sawStreamEvents = false;
    bool m_gotResult = false;
    bool m_resultSuccess = false;
    QString m_resultMessage;
    double m_resultCost = 0.0;
    bool m_canceled = false;
};
