#pragma once

#include <QFrame>
#include <QScrollArea>
#include <QStringList>
#include <QTextBrowser>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTimer;
class QToolButton;
class QVBoxLayout;

/**
 * Building blocks of the chat-style interface of the AI tab:
 *  - MarkdownView: read-only Markdown renderer that grows with its content (no inner scrollbar)
 *  - ChatMessage: a user bubble, a Claude answer card or a notice
 *  - ChatThread: scrollable conversation with an empty state, sticks to the bottom while streaming
 *  - ChatInput: rounded, auto-growing input with a send / stop button
 */
namespace aichat {

/// Markdown renderer sized to its content, with table/heading/code styling.
class MarkdownView : public QTextBrowser
{
    Q_OBJECT
public:
    explicit MarkdownView(QWidget* parent = nullptr);
    void setMarkdownText(const QString& markdown);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override; ///< let the conversation scroll

private:
    void styleDocument();
    void updateHeight();
};

class ChatMessage : public QFrame
{
    Q_OBJECT
public:
    enum class Role { User, Assistant, Notice };

    explicit ChatMessage(Role role, QWidget* parent = nullptr);
    Role role() const { return m_role; }

    // User / notice
    void setPlainText(const QString& text);

    // Assistant (streaming)
    void appendText(const QString& text);
    void ensureParagraphBreak();
    void addToolCall(const QString& toolName);
    void setRunning(bool running);
    void setFooter(const QString& text);
    void setError(const QString& message);
    QString markdown() const { return m_markdown; }

    void setBubbleMaxWidth(int width);

private:
    void render();
    void updateStatus();

    Role m_role;
    QString m_markdown;
    QStringList m_toolCalls;
    bool m_running = false;
    int m_dots = 0;

    QFrame* m_bubble = nullptr;
    QLabel* m_textLabel = nullptr;      ///< user / notice text
    MarkdownView* m_view = nullptr;     ///< assistant Markdown
    QLabel* m_statusLabel = nullptr;
    QLabel* m_toolsLabel = nullptr;
    QLabel* m_footerLabel = nullptr;
    QToolButton* m_copyButton = nullptr;
    QTimer* m_renderTimer = nullptr;
    QTimer* m_typingTimer = nullptr;
};

class ChatThread : public QScrollArea
{
    Q_OBJECT
public:
    explicit ChatThread(QWidget* parent = nullptr);

    void setEmptyState(QWidget* widget);
    void addMessage(ChatMessage* message);
    void clearMessages();
    bool isEmpty() const { return m_messages.isEmpty(); }
    void scrollToBottom();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateBubbleWidths();

    QWidget* m_column = nullptr;
    QVBoxLayout* m_columnLayout = nullptr;
    QWidget* m_emptyState = nullptr;
    QList<ChatMessage*> m_messages;
    bool m_stickToBottom = true;
};

class ChatInput : public QFrame
{
    Q_OBJECT
public:
    explicit ChatInput(QWidget* parent = nullptr);

    void setBusy(bool busy);              ///< send button becomes a stop button
    void setInputEnabled(bool enabled);
    void setPlaceholderText(const QString& text);
    void focusInput();

signals:
    void submitted(const QString& text);
    void stopRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void submit();
    void adjustHeight();
    void updateButton();

    QPlainTextEdit* m_edit = nullptr;
    QToolButton* m_sendButton = nullptr;
    bool m_busy = false;
    bool m_enabled = true;
};

} // namespace aichat
