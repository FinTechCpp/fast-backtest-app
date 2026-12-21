#pragma once

#include "ui/views/baseView.h"
#include "components/AI/BacktestDataProvider.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QPointer>

class QAction;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QToolButton;
class McpServer;
class ClaudeCodeRunner;

namespace aichat {
class ChatThread;
class ChatInput;
class ChatMessage;
}

/**
 * @brief "IA" results tab: chat with Claude about the last backtest.
 *
 * - Hosts the local MCP server (McpServer) that exposes the backtest data
 *   (BacktestDataProvider) to any MCP client.
 * - Runs the analysis with the user's own Claude Code installation (ClaudeCodeRunner),
 *   signed in with their Claude account/subscription, and streams the answers in a
 *   chat-style conversation (see ui/views/AI/ChatWidgets.h).
 */
class AIView : public BaseView
{
    Q_OBJECT

public:
    explicit AIView(QWidget* parent = nullptr);
    ~AIView() override;

    void updateData(BacktestResults* results) override;
    void clear() override;

protected:
    void setupUI() override;

private slots:
    void onAnalyzeClicked();
    void onQuestionSubmitted(const QString& question);
    void onStopClicked();
    void onNewConversationClicked();
    void onSignInClicked();
    void onLocateClaudeClicked();

    void onInstallationChecked(bool installed, const QString& version, bool loggedIn, const QString& authMethod,
                               const QString& problem);
    void onLoginFinished(bool success, const QString& message);
    void onRunStarted();
    void onTextBlockStarted();
    void onTextDelta(const QString& text);
    void onToolUseStarted(const QString& toolName, const QJsonObject& input);
    void onRunFinished(bool success, const QString& message, double costUsd);

private:
    QWidget* createHeader();
    QWidget* createEmptyState();
    void sendPrompt(const QString& prompt, const QString& userText);
    QString systemPrompt() const;
    QString analysisPrompt() const;
    void addNotice(const QString& html);
    void appendActivity(const QString& line);
    void updateControls();
    void updateMcpStatus();
    void checkInstallation();
    void copyToClipboard(const QString& text, const QString& what);
    static void setPill(QLabel* pill, const QString& text, const QString& kind);

    // Data & services
    BacktestDataProvider m_provider;
    McpServer* m_mcpServer = nullptr;
    ClaudeCodeRunner* m_runner = nullptr;

    // State
    bool m_claudeInstalled = false;
    bool m_claudeLoggedIn = false;
    bool m_checkingInstallation = false;
    QString m_authMethod;
    QString m_installProblem;
    int m_toolCallsInRun = 0;
    QElapsedTimer m_runTimer;
    QPointer<aichat::ChatMessage> m_currentReply;

    // Header
    QLabel* m_mcpPill = nullptr;
    QLabel* m_claudePill = nullptr;
    QPushButton* m_signInButton = nullptr;
    QComboBox* m_languageCombo = nullptr;
    QComboBox* m_modelCombo = nullptr;
    QToolButton* m_moreButton = nullptr;
    QAction* m_newConversationAction = nullptr;
    QPushButton* m_analyzeButton = nullptr;

    // Conversation
    aichat::ChatThread* m_thread = nullptr;
    aichat::ChatInput* m_input = nullptr;
    QLabel* m_emptyHint = nullptr;
    QList<QPushButton*> m_suggestionButtons;
    QPlainTextEdit* m_activityLog = nullptr;
    QLabel* m_runStatusLabel = nullptr;
};
