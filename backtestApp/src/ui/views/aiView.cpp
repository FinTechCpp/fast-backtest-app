#include "ui/views/aiView.h"

#include "components/AI/AiSettings.h"
#include "components/AI/ClaudeCodeRunner.h"
#include "components/AI/McpServer.h"
#include "ui/views/AI/ChatWidgets.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextDocument>
#include <QTime>
#include <QToolButton>
#include <QUrl>
#include <QDebug>

using aichat::ChatMessage;

namespace {
const char* SETTINGS_LANGUAGE_KEY = "language";
const char* SETTINGS_MODEL_KEY = "model";
const QString MCP_ALLOWED_TOOLS = QString("mcp__%1__*").arg(McpServer::SERVER_NAME);
const char* INSTALL_URL = "https://claude.com/claude-code";

const char* PRIMARY_BUTTON_STYLE =
    "QPushButton { background: #2563eb; color: white; border: none; border-radius: 8px; padding: 6px 14px; font-weight: 600; }"
    "QPushButton:hover { background: #1d4ed8; }"
    "QPushButton:disabled { background: #e5e7eb; color: #9ca3af; }";
const char* SECONDARY_BUTTON_STYLE =
    "QPushButton { background: white; color: #1f2937; border: 1px solid #d1d5db; border-radius: 8px; padding: 4px 12px; }"
    "QPushButton:hover { background: #f9fafb; }";
const char* COMBO_STYLE =
    "QComboBox { background: white; border: 1px solid #e5e7eb; border-radius: 8px; padding: 4px 10px; color: #374151; }"
    "QComboBox:hover { border-color: #d1d5db; }"
    "QComboBox::drop-down { border: none; width: 18px; }";
const char* SUGGESTION_STYLE =
    "QPushButton { text-align: left; background: white; border: 1px solid #e5e7eb; border-radius: 12px; "
    "padding: 12px 14px; color: #374151; }"
    "QPushButton:hover { border-color: #93c5fd; background: #f8fbff; }"
    "QPushButton:disabled { color: #9ca3af; background: #fbfbfc; }";
} // namespace

AIView::AIView(QWidget* parent) : BaseView(parent)
{
    m_mcpServer = new McpServer(&m_provider, this);
    m_runner = new ClaudeCodeRunner(this);

    setupUI();

    // MCP server
    connect(m_mcpServer, &McpServer::runningChanged, this, &AIView::updateMcpStatus);
    connect(m_mcpServer, &McpServer::toolCalled, this, [this](const QString& name, const QJsonObject&, bool isError) {
        if (isError)
            appendActivity(tr("⚠ Tool %1 returned an error").arg(name));
    });
    connect(m_mcpServer, &McpServer::clientInitialized, this, [this](const QString& client) {
        appendActivity(tr("MCP client connected: %1").arg(client.isEmpty() ? tr("unknown") : client));
    });
    m_mcpServer->start();
    updateMcpStatus();

    // Claude Code
    connect(m_runner, &ClaudeCodeRunner::installationChecked, this, &AIView::onInstallationChecked);
    connect(m_runner, &ClaudeCodeRunner::loginFinished, this, &AIView::onLoginFinished);
    connect(m_runner, &ClaudeCodeRunner::started, this, &AIView::onRunStarted);
    connect(m_runner, &ClaudeCodeRunner::textBlockStarted, this, &AIView::onTextBlockStarted);
    connect(m_runner, &ClaudeCodeRunner::textDelta, this, &AIView::onTextDelta);
    connect(m_runner, &ClaudeCodeRunner::toolUseStarted, this, &AIView::onToolUseStarted);
    connect(m_runner, &ClaudeCodeRunner::finished, this, &AIView::onRunFinished);
    connect(m_runner, &ClaudeCodeRunner::authenticationRequired, this, [this]() {
        m_claudeLoggedIn = false;
        setPill(m_claudePill, tr("● Claude: not signed in"), "warn");
        updateControls();
    });
    connect(m_runner, &ClaudeCodeRunner::mcpServerStatus, this, [this](const QString& name, const QString& status) {
        if (name == McpServer::SERVER_NAME && status != "connected") {
            appendActivity(tr("⚠ Claude Code could not connect to the backtest MCP server (%1)").arg(status));
            addNotice(tr("Claude could not reach the backtest data (MCP server status: %1). "
                         "Try ⋯ › Connect another MCP client › Restart MCP server.").arg(status.toHtmlEscaped()));
        }
    });

    checkInstallation();
}

AIView::~AIView()
{
    // Children are destroyed after this destructor: make sure they can no longer call back into the view
    m_mcpServer->disconnect(this);
    m_runner->disconnect(this);
}

// ===========================================================================
// UI
// ===========================================================================

void AIView::setPill(QLabel* pill, const QString& text, const QString& kind)
{
    static const QMap<QString, QPair<QString, QString>> colors{
        {"ok", {"#ecfdf5", "#047857"}},
        {"warn", {"#fffbeb", "#b45309"}},
        {"error", {"#fef2f2", "#b91c1c"}},
        {"neutral", {"#f3f4f6", "#4b5563"}},
    };
    const auto c = colors.value(kind, colors.value("neutral"));
    pill->setText(text);
    pill->setStyleSheet(QString("QLabel { background: %1; color: %2; border-radius: 11px; padding: 3px 10px; }")
                            .arg(c.first, c.second));
}

void AIView::setupUI()
{
    auto* root = new QWidget(this);
    root->setObjectName("aiRoot");
    root->setStyleSheet("QWidget#aiRoot { background: #f6f7f9; }");
    auto* layout = new QVBoxLayout(root);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    layout->addWidget(createHeader());

    // Conversation
    m_thread = new aichat::ChatThread(root);
    m_thread->setEmptyState(createEmptyState());
    layout->addWidget(m_thread, 1);

    // Technical log (hidden by default, see ⋯ menu)
    m_activityLog = new QPlainTextEdit(root);
    m_activityLog->setReadOnly(true);
    m_activityLog->setMaximumBlockCount(500);
    m_activityLog->setMaximumHeight(130);
    m_activityLog->setVisible(false);
    QFont mono = m_activityLog->font();
    mono.setFamily("monospace");
    mono.setStyleHint(QFont::Monospace);
    mono.setPointSizeF(mono.pointSizeF() * 0.9);
    m_activityLog->setFont(mono);
    m_activityLog->setStyleSheet("QPlainTextEdit { background: #111827; color: #d1d5db; border: none; padding: 6px; }");
    layout->addWidget(m_activityLog);

    // Input area, aligned with the conversation column
    auto* bottom = new QWidget(root);
    auto* bottomLayout = new QHBoxLayout(bottom);
    bottomLayout->setContentsMargins(20, 8, 20, 12);
    auto* column = new QWidget(bottom);
    column->setMaximumWidth(980);
    auto* columnLayout = new QVBoxLayout(column);
    columnLayout->setContentsMargins(0, 0, 0, 0);
    columnLayout->setSpacing(4);

    m_input = new aichat::ChatInput(column);
    connect(m_input, &aichat::ChatInput::submitted, this, &AIView::onQuestionSubmitted);
    connect(m_input, &aichat::ChatInput::stopRequested, this, &AIView::onStopClicked);
    columnLayout->addWidget(m_input);

    auto* footer = new QHBoxLayout();
    auto* hint = new QLabel(tr("Enter to send · Shift+Enter for a new line"), column);
    hint->setStyleSheet("QLabel { color: #9ca3af; }");
    m_runStatusLabel = new QLabel(column);
    m_runStatusLabel->setStyleSheet("QLabel { color: #6b7280; }");
    footer->addWidget(hint);
    footer->addStretch(1);
    footer->addWidget(m_runStatusLabel);
    columnLayout->addLayout(footer);

    bottomLayout->addStretch(0);
    bottomLayout->addWidget(column, 1);
    bottomLayout->addStretch(0);
    layout->addWidget(bottom);

    m_mainLayout->addWidget(root);
}

QWidget* AIView::createHeader()
{
    auto* header = new QFrame(this);
    header->setObjectName("aiHeader");
    header->setStyleSheet("QFrame#aiHeader { background: white; border-bottom: 1px solid #e5e7eb; }");
    auto* row = new QHBoxLayout(header);
    row->setContentsMargins(16, 10, 16, 10);
    row->setSpacing(8);

    // Title
    auto* titleBox = new QVBoxLayout();
    titleBox->setSpacing(0);
    auto* title = new QLabel(tr("Claude"), header);
    QFont titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.25);
    titleFont.setWeight(QFont::DemiBold);
    title->setFont(titleFont);
    title->setStyleSheet("QLabel { color: #111827; border: none; }");
    auto* subtitle = new QLabel(tr("AI analysis of the last backtest"), header);
    subtitle->setStyleSheet("QLabel { color: #6b7280; border: none; }");
    titleBox->addWidget(title);
    titleBox->addWidget(subtitle);
    row->addLayout(titleBox);
    row->addSpacing(12);

    // Status pills
    m_mcpPill = new QLabel(header);
    m_claudePill = new QLabel(header);
    setPill(m_claudePill, tr("● Claude: checking…"), "neutral");
    m_signInButton = new QPushButton(tr("Sign in"), header);
    m_signInButton->setStyleSheet(SECONDARY_BUTTON_STYLE);
    m_signInButton->setCursor(Qt::PointingHandCursor);
    m_signInButton->setToolTip(tr("Runs `claude auth login`: your browser opens to sign in with your Claude account."));
    m_signInButton->setVisible(false);
    connect(m_signInButton, &QPushButton::clicked, this, &AIView::onSignInClicked);
    row->addWidget(m_mcpPill);
    row->addWidget(m_claudePill);
    row->addWidget(m_signInButton);
    row->addStretch(1);

    // Language & model
    AI_SETTINGS;
    m_languageCombo = new QComboBox(header);
    m_languageCombo->setStyleSheet(COMBO_STYLE);
    m_languageCombo->setToolTip(tr("Language of Claude's answers"));
    m_languageCombo->addItem("Français", "fr");
    m_languageCombo->addItem("English", "en");
    m_languageCombo->setCurrentIndex(std::max(0, m_languageCombo->findData(aiSettings.value(SETTINGS_LANGUAGE_KEY, "fr"))));
    connect(m_languageCombo, &QComboBox::currentIndexChanged, this, [this]() {
        AI_SETTINGS;
        aiSettings.setValue(SETTINGS_LANGUAGE_KEY, m_languageCombo->currentData());
    });

    m_modelCombo = new QComboBox(header);
    m_modelCombo->setStyleSheet(COMBO_STYLE);
    m_modelCombo->setToolTip(tr("Claude model"));
    m_modelCombo->addItem(tr("Default model"), "");
    m_modelCombo->addItem("Opus", "opus");
    m_modelCombo->addItem("Sonnet", "sonnet");
    m_modelCombo->addItem("Haiku", "haiku");
    m_modelCombo->setCurrentIndex(std::max(0, m_modelCombo->findData(aiSettings.value(SETTINGS_MODEL_KEY, ""))));
    connect(m_modelCombo, &QComboBox::currentIndexChanged, this, [this]() {
        AI_SETTINGS;
        aiSettings.setValue(SETTINGS_MODEL_KEY, m_modelCombo->currentData());
    });
    row->addWidget(m_languageCombo);
    row->addWidget(m_modelCombo);

    // ⋯ menu
    m_moreButton = new QToolButton(header);
    m_moreButton->setText("⋯");
    m_moreButton->setToolTip(tr("More options"));
    m_moreButton->setPopupMode(QToolButton::InstantPopup);
    m_moreButton->setCursor(Qt::PointingHandCursor);
    m_moreButton->setStyleSheet("QToolButton { border: 1px solid #e5e7eb; border-radius: 8px; padding: 3px 10px; "
                                "background: white; font-size: 15px; color: #374151; }"
                                "QToolButton:hover { background: #f3f4f6; }"
                                "QToolButton::menu-indicator { image: none; width: 0; }");
    auto* menu = new QMenu(m_moreButton);

    m_newConversationAction = menu->addAction(tr("New conversation"), this, &AIView::onNewConversationClicked);
    menu->addSeparator();

    QMenu* mcpMenu = menu->addMenu(tr("Connect another MCP client"));
    mcpMenu->addAction(tr("Copy Claude Code command (claude mcp add …)"), this, [this]() {
        copyToClipboard(m_mcpServer->claudeCodeAddCommand(), tr("Claude Code command"));
    });
    mcpMenu->addAction(tr("Copy Claude Desktop configuration"), this, [this]() {
        copyToClipboard(QString::fromUtf8(QJsonDocument(m_mcpServer->claudeDesktopConfig()).toJson(QJsonDocument::Indented)),
                        tr("Claude Desktop configuration"));
    });
    mcpMenu->addAction(tr("Copy MCP JSON configuration (HTTP)"), this, [this]() {
        copyToClipboard(QString::fromUtf8(QJsonDocument(m_mcpServer->claudeCodeMcpConfig()).toJson(QJsonDocument::Indented)),
                        tr("MCP configuration"));
    });
    mcpMenu->addSeparator();
    mcpMenu->addAction(tr("Regenerate access token"), this, [this]() {
        if (QMessageBox::question(this, tr("Regenerate token"),
                                  tr("MCP clients configured with the current token will have to be reconfigured. Continue?"))
            == QMessageBox::Yes) {
            m_mcpServer->regenerateToken();
            appendActivity(tr("MCP access token regenerated"));
        }
    });
    mcpMenu->addAction(tr("Restart MCP server"), this, [this]() {
        m_mcpServer->stop();
        m_mcpServer->start();
        updateMcpStatus();
    });

    QMenu* claudeMenu = menu->addMenu(tr("Claude Code"));
    claudeMenu->addAction(tr("Check again"), this, &AIView::checkInstallation);
    claudeMenu->addAction(tr("Locate the claude executable…"), this, &AIView::onLocateClaudeClicked);
    claudeMenu->addAction(tr("Use automatic detection"), this, [this]() {
        m_runner->setExecutablePath(QString());
        checkInstallation();
    });
    claudeMenu->addAction(tr("Sign in to Claude…"), this, &AIView::onSignInClicked);
    claudeMenu->addAction(tr("Install Claude Code…"), this, []() { QDesktopServices::openUrl(QUrl(INSTALL_URL)); });

    menu->addSeparator();
    QAction* logAction = menu->addAction(tr("Show technical log"));
    logAction->setCheckable(true);
    connect(logAction, &QAction::toggled, this, [this](bool on) { m_activityLog->setVisible(on); });
    m_moreButton->setMenu(menu);
    row->addWidget(m_moreButton);

    // Primary action
    m_analyzeButton = new QPushButton(tr("Analyze backtest"), header);
    m_analyzeButton->setStyleSheet(PRIMARY_BUTTON_STYLE);
    m_analyzeButton->setCursor(Qt::PointingHandCursor);
    m_analyzeButton->setToolTip(tr("Start a new conversation with a complete critical report of the last backtest"));
    connect(m_analyzeButton, &QPushButton::clicked, this, &AIView::onAnalyzeClicked);
    row->addWidget(m_analyzeButton);

    return header;
}

QWidget* AIView::createEmptyState()
{
    auto* empty = new QWidget();
    empty->setStyleSheet("background: transparent;");
    auto* layout = new QVBoxLayout(empty);
    layout->setContentsMargins(0, 40, 0, 0);
    layout->setSpacing(10);
    layout->setAlignment(Qt::AlignHCenter | Qt::AlignTop);

    auto* avatar = new QLabel("C", empty);
    avatar->setFixedSize(52, 52);
    avatar->setAlignment(Qt::AlignCenter);
    QFont avatarFont = avatar->font();
    avatarFont.setPointSizeF(avatarFont.pointSizeF() * 1.8);
    avatarFont.setBold(true);
    avatar->setFont(avatarFont);
    avatar->setStyleSheet("QLabel { background: #d97757; color: white; border-radius: 26px; }");
    layout->addWidget(avatar, 0, Qt::AlignHCenter);

    auto* title = new QLabel(tr("Analyze your backtest with Claude"), empty);
    QFont titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.6);
    titleFont.setWeight(QFont::DemiBold);
    title->setFont(titleFont);
    title->setStyleSheet("QLabel { color: #111827; }");
    layout->addWidget(title, 0, Qt::AlignHCenter);

    auto* subtitle = new QLabel(tr("Claude reads the results of the last backtest — metrics, configuration, trades, equity curve "
                                   "and prices — then gives you a critical report and concrete improvement ideas."), empty);
    subtitle->setWordWrap(true);
    subtitle->setAlignment(Qt::AlignCenter);
    subtitle->setFixedWidth(620);
    subtitle->setStyleSheet("QLabel { color: #6b7280; }");
    layout->addWidget(subtitle, 0, Qt::AlignHCenter);

    m_emptyHint = new QLabel(empty);
    m_emptyHint->setWordWrap(true);
    m_emptyHint->setAlignment(Qt::AlignCenter);
    m_emptyHint->setOpenExternalLinks(true);
    m_emptyHint->setTextFormat(Qt::RichText);
    m_emptyHint->setFixedWidth(620);
    m_emptyHint->setStyleSheet("QLabel { background: #fffbeb; color: #92400e; border: 1px solid #fde68a; "
                               "border-radius: 10px; padding: 8px 12px; }");
    layout->addSpacing(6);
    layout->addWidget(m_emptyHint, 0, Qt::AlignHCenter);

    // Suggestions
    auto* grid = new QGridLayout();
    grid->setSpacing(10);
    const QList<QPair<QString, QString>> suggestions{
        {tr("Full critical report of the last backtest"), QString()},
        {tr("Which trades lose the most money, and why?"), tr("Which trades lose the most money, and why?")},
        {tr("At which hours and weekdays does the strategy work best?"), tr("At which hours and weekdays does the strategy work best?")},
        {tr("How could I reduce the maximum drawdown?"), tr("How could I reduce the maximum drawdown?")},
    };
    for (int i = 0; i < suggestions.size(); ++i) {
        auto* button = new QPushButton(suggestions[i].first, empty);
        button->setStyleSheet(SUGGESTION_STYLE);
        button->setCursor(Qt::PointingHandCursor);
        button->setMinimumWidth(300);
        button->setMinimumHeight(46);
        const QString question = suggestions[i].second;
        connect(button, &QPushButton::clicked, this, [this, question]() {
            if (question.isEmpty())
                onAnalyzeClicked();
            else
                onQuestionSubmitted(question);
        });
        grid->addWidget(button, i / 2, i % 2);
        m_suggestionButtons << button;
    }
    layout->addSpacing(10);
    layout->addLayout(grid);

    auto* privacy = new QLabel(tr("The data stays on this computer: Claude reads it through a local MCP server, "
                                  "using your own Claude Code account."), empty);
    privacy->setWordWrap(true);
    privacy->setAlignment(Qt::AlignCenter);
    privacy->setFixedWidth(620);
    privacy->setStyleSheet("QLabel { color: #9ca3af; }");
    layout->addSpacing(10);
    layout->addWidget(privacy, 0, Qt::AlignHCenter);

    // Word-wrapped labels in a centered layout: reserve the height they need
    for (QLabel* label : {subtitle, privacy})
        label->setMinimumHeight(label->heightForWidth(label->width()));

    return empty;
}

void AIView::updateMcpStatus()
{
    if (m_mcpServer->isRunning()) {
        setPill(m_mcpPill, tr("● Data server"), "ok");
        m_mcpPill->setToolTip(tr("Local MCP server running on %1").arg(m_mcpServer->url()));
    } else {
        setPill(m_mcpPill, tr("● Data server stopped"), "error");
        m_mcpPill->setToolTip(m_mcpServer->lastError());
    }
    updateControls();
}

void AIView::updateControls()
{
    if (!m_input)
        return;
    const bool running = m_runner->isRunning();
    const bool ready = m_claudeInstalled && m_mcpServer->isRunning() && m_provider.hasResults() && !running;

    m_analyzeButton->setEnabled(ready);
    for (QPushButton* b : m_suggestionButtons)
        b->setEnabled(ready);
    m_input->setBusy(running);
    m_input->setInputEnabled(ready || running);
    m_newConversationAction->setEnabled(!running && !m_thread->isEmpty());
    m_signInButton->setVisible(m_claudeInstalled && !m_claudeLoggedIn && !m_checkingInstallation);
    m_languageCombo->setEnabled(!running);
    m_modelCombo->setEnabled(!running);

    // Explain what is missing
    QString hint;
    if (m_checkingInstallation)
        hint = QString();
    else if (!m_claudeInstalled)
        hint = tr("Claude Code was not found. <a href='%1'>Install Claude Code</a> or Claude Desktop (which includes it), "
                  "then use ⋯ › Claude Code › Check again.").arg(INSTALL_URL);
    else if (!m_claudeLoggedIn)
        hint = tr("Sign in to Claude with the <b>Sign in</b> button above to start.");
    else if (!m_mcpServer->isRunning())
        hint = tr("The local data server is stopped: ⋯ › Connect another MCP client › Restart MCP server.");
    else if (!m_provider.hasResults())
        hint = tr("Run a backtest (or load a saved result) to start the analysis.");
    m_emptyHint->setText(hint);
    m_emptyHint->setVisible(!hint.isEmpty());
    if (!hint.isEmpty()) {
        // Height of the rich text at the label width (minus the 12px stylesheet padding on each side)
        QTextDocument doc;
        doc.setDefaultFont(m_emptyHint->font());
        doc.setHtml(hint);
        doc.setTextWidth(m_emptyHint->width() - 26);
        m_emptyHint->setFixedHeight(static_cast<int>(doc.size().height()) + 18);
    }

    if (running)
        m_input->setPlaceholderText(tr("Claude is answering…"));
    else if (ready)
        m_input->setPlaceholderText(m_thread->isEmpty() ? tr("Ask Claude anything about this backtest…")
                                                        : tr("Ask a follow-up question…"));
    else
        m_input->setPlaceholderText(tr("Not available yet — see the message above."));
}

void AIView::copyToClipboard(const QString& text, const QString& what)
{
    QApplication::clipboard()->setText(text);
    m_runStatusLabel->setText(tr("%1 copied (contains the local access token, keep it private)").arg(what));
    appendActivity(tr("%1 copied to the clipboard").arg(what));
}

void AIView::addNotice(const QString& html)
{
    auto* notice = new ChatMessage(ChatMessage::Role::Notice);
    notice->setPlainText(html);
    m_thread->addMessage(notice);
    updateControls();
}

void AIView::appendActivity(const QString& line)
{
    m_activityLog->appendPlainText(QString("[%1] %2").arg(QTime::currentTime().toString("HH:mm:ss"), line));
}

// ===========================================================================
// BaseView interface
// ===========================================================================

void AIView::updateData(BacktestResults* results)
{
    m_currentResults = results;
    const bool hadSession = m_runner->hasSession();
    m_provider.setResults(results);

    if (results && hadSession && !m_runner->isRunning()) {
        // The previous conversation was about another backtest
        m_runner->resetSession();
        addNotice(tr("New backtest results loaded: the next message starts a new conversation about them."));
    }
    updateControls();
}

void AIView::clear()
{
    m_currentResults = nullptr;
    m_provider.setResults(nullptr);
    updateControls();
}

// ===========================================================================
// Claude Code installation & sign-in
// ===========================================================================

void AIView::checkInstallation()
{
    m_checkingInstallation = true;
    setPill(m_claudePill, tr("● Claude: checking…"), "neutral");
    updateControls();
    m_runner->checkInstallation();
}

void AIView::onInstallationChecked(bool installed, const QString& version, bool loggedIn, const QString& authMethod,
                                   const QString& problem)
{
    m_checkingInstallation = false;
    m_claudeInstalled = installed;
    m_claudeLoggedIn = loggedIn;
    m_authMethod = authMethod;
    m_installProblem = problem;

    if (!installed) {
        setPill(m_claudePill, tr("● Claude Code not found"), "error");
        m_claudePill->setToolTip(problem);
        if (!problem.isEmpty())
            appendActivity(tr("⚠ %1").arg(problem));
    } else if (!loggedIn) {
        setPill(m_claudePill, tr("● Claude: not signed in"), "warn");
        m_claudePill->setToolTip(tr("Claude Code %1 — %2").arg(version, m_runner->executablePath()));
    } else {
        QString account = tr("signed in");
        if (authMethod == "claude.ai") account = tr("subscription");
        else if (authMethod == "api_key" || authMethod == "api_key_helper") account = tr("API key");
        setPill(m_claudePill, tr("● Claude · %1").arg(account), "ok");
        m_claudePill->setToolTip(tr("Claude Code %1 — %2").arg(version, m_runner->executablePath()));
    }
    updateControls();
}

void AIView::onSignInClicked()
{
    m_signInButton->setEnabled(false);
    setPill(m_claudePill, tr("● Complete the sign-in in your browser…"), "neutral");
    m_runner->startLogin();
}

void AIView::onLoginFinished(bool success, const QString& message)
{
    m_signInButton->setEnabled(true);
    if (!success) {
        QMessageBox::warning(this, tr("Sign in to Claude"),
                             tr("The sign-in did not complete.\n\n%1\n\n"
                                "You can also open a terminal, run `claude` and type /login.").arg(message));
    }
    checkInstallation();
}

void AIView::onLocateClaudeClicked()
{
    // Claude Code command-line tool (not the Claude Desktop application itself)
    const QString path = QFileDialog::getOpenFileName(this, tr("Locate the Claude Code executable (claude)"), QDir::homePath());
    if (path.isEmpty())
        return;
    m_runner->setExecutablePath(path);
    checkInstallation();
}

// ===========================================================================
// Conversation
// ===========================================================================

QString AIView::systemPrompt() const
{
    const QString language = m_languageCombo->currentData().toString() == "en" ? "English" : "French";
    return QString(
        "You are a senior quantitative analyst reviewing a trading strategy backtest produced by Fast Backtest App. "
        "All the data comes from the tools of the `%1` MCP server: call them to gather facts before drawing conclusions "
        "and never invent figures. Support each claim with numbers obtained from the tools. Be honest and critical: "
        "point out statistical weaknesses (small sample, overfitting risk, results driven by a few trades or a single "
        "period, costs and execution assumptions) as well as genuine strengths. When you suggest improvements, tie them "
        "to concrete parameters of the strategy configuration and to evidence in the data, and say how to validate them. "
        "Format answers in Markdown (headings, short paragraphs, tables when they help). Write in %2.")
        .arg(McpServer::SERVER_NAME, language);
}

QString AIView::analysisPrompt() const
{
    return QString(
        "Analyze the last backtest and write a report with these sections:\n"
        "1. Executive summary and overall verdict on the strategy.\n"
        "2. Performance and risk: returns versus buy & hold, drawdowns, risk-adjusted ratios.\n"
        "3. Where the edge comes from and where it is lost (long/short, close reasons, hours, weekdays, months, "
        "trade duration, notable trades).\n"
        "4. Robustness and reliability concerns.\n"
        "5. Prioritized, concrete improvement ideas with the parameters to change.\n"
        "6. Next tests to run to validate these ideas.");
}

void AIView::onAnalyzeClicked()
{
    if (!m_provider.hasResults() || m_runner->isRunning())
        return;
    // A full analysis always starts a fresh conversation
    m_runner->resetSession();
    m_thread->clearMessages();
    m_activityLog->clear();
    sendPrompt(analysisPrompt(), tr("Analyze the last backtest: full critical report."));
}

void AIView::onQuestionSubmitted(const QString& question)
{
    if (question.trimmed().isEmpty() || m_runner->isRunning() || !m_provider.hasResults())
        return;
    sendPrompt(question, question);
}

void AIView::sendPrompt(const QString& prompt, const QString& userText)
{
    auto* userMessage = new ChatMessage(ChatMessage::Role::User);
    userMessage->setPlainText(userText);
    m_thread->addMessage(userMessage);

    m_currentReply = new ChatMessage(ChatMessage::Role::Assistant);
    m_thread->addMessage(m_currentReply);
    m_currentReply->setRunning(true);

    ClaudeCodeRunner::RunOptions options;
    options.mcpConfig = m_mcpServer->claudeCodeMcpConfig();
    options.allowedTools = MCP_ALLOWED_TOOLS;
    options.appendSystemPrompt = systemPrompt();
    options.model = m_modelCombo->currentData().toString();
    m_runner->run(prompt, options);
    updateControls();
}

void AIView::onStopClicked()
{
    m_runner->cancel();
}

void AIView::onNewConversationClicked()
{
    if (m_runner->isRunning())
        return;
    m_runner->resetSession();
    m_thread->clearMessages();
    m_activityLog->clear();
    m_runStatusLabel->clear();
    updateControls();
    m_input->focusInput();
}

void AIView::onRunStarted()
{
    m_toolCallsInRun = 0;
    m_runTimer.start();
    m_runStatusLabel->clear();
    appendActivity(tr("Request started"));
    updateControls();
}

void AIView::onTextBlockStarted()
{
    // Separate consecutive text blocks (e.g. text, tool calls, then more text)
    if (m_currentReply)
        m_currentReply->ensureParagraphBreak();
}

void AIView::onTextDelta(const QString& text)
{
    if (m_currentReply)
        m_currentReply->appendText(text);
}

void AIView::onToolUseStarted(const QString& toolName, const QJsonObject& input)
{
    ++m_toolCallsInRun;
    QString shortName = toolName;
    shortName.remove(QString("mcp__%1__").arg(McpServer::SERVER_NAME));
    if (m_currentReply)
        m_currentReply->addToolCall(shortName);
    const QString args = input.isEmpty() ? QString() : QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Compact));
    appendActivity(QString("→ %1 %2").arg(shortName, args));
}

void AIView::onRunFinished(bool success, const QString& message, double costUsd)
{
    const double seconds = m_runTimer.isValid() ? m_runTimer.elapsed() / 1000.0 : 0.0;
    const bool canceled = message == tr("Analysis canceled.");

    if (m_currentReply) {
        m_currentReply->setRunning(false);
        QString footer = tr("%1 s · %n data request(s)", "", m_toolCallsInRun).arg(seconds, 0, 'f', 0);
        // With a Claude subscription the reported cost is only an API-equivalent estimate, not billed
        const bool payAsYouGo = m_authMethod == "api_key" || m_authMethod == "api_key_helper";
        if (success && payAsYouGo && costUsd > 0)
            footer += tr(" · API cost $%1").arg(costUsd, 0, 'f', 3);
        if (canceled)
            footer = tr("Stopped") + " · " + footer;
        else if (!success && !message.isEmpty())
            m_currentReply->setError(message);
        m_currentReply->setFooter(footer);
    }

    appendActivity(success ? tr("Request finished") : tr("✖ %1").arg(message));
    if (!success && !m_claudeLoggedIn)
        addNotice(tr("Claude Code is not signed in: click <b>Sign in</b> at the top of this tab to use your Claude account."));

    m_currentReply = nullptr;
    updateControls();
    m_input->focusInput();
}
