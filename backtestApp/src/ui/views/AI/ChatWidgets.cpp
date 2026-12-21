#include "ui/views/AI/ChatWidgets.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtMath>

namespace aichat {

namespace {
const char* ACCENT = "#2563eb";
constexpr int COLUMN_MAX_WIDTH = 980;

void styleTables(QTextFrame* frame)
{
    for (QTextFrame* child : frame->childFrames()) {
        if (auto* table = qobject_cast<QTextTable*>(child)) {
            QTextTableFormat fmt = table->format();
            fmt.setBorder(1);
            fmt.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            fmt.setBorderBrush(QColor("#e5e7eb"));
            fmt.setBorderCollapse(true);
            fmt.setCellPadding(6);
            fmt.setCellSpacing(0);
            fmt.setWidth(QTextLength(QTextLength::PercentageLength, 100));
            fmt.setTopMargin(6);
            fmt.setBottomMargin(10);
            table->setFormat(fmt);
            for (int col = 0; col < table->columns(); ++col) {
                QTextTableCell cell = table->cellAt(0, col);
                QTextCharFormat cf = cell.format();
                cf.setBackground(QColor("#f3f4f6"));
                cf.setFontWeight(QFont::DemiBold);
                cell.setFormat(cf);
            }
            for (int row = 1; row < table->rows(); ++row) {
                if (row % 2 == 0) {
                    for (int col = 0; col < table->columns(); ++col) {
                        QTextTableCell cell = table->cellAt(row, col);
                        QTextCharFormat cf = cell.format();
                        cf.setBackground(QColor("#fafafa"));
                        cell.setFormat(cf);
                    }
                }
            }
        }
        styleTables(child);
    }
}
} // namespace

// ===========================================================================
// MarkdownView
// ===========================================================================

MarkdownView::MarkdownView(QWidget* parent) : QTextBrowser(parent)
{
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setOpenExternalLinks(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setStyleSheet("QTextBrowser { background: transparent; color: #1f2937; }");
    viewport()->setAutoFillBackground(false);
    document()->setDocumentMargin(0);
    connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
            this, &MarkdownView::updateHeight);
}

void MarkdownView::setMarkdownText(const QString& markdown)
{
    setMarkdown(markdown);
    styleDocument();
    updateHeight();
}

void MarkdownView::styleDocument()
{
    QTextDocument* doc = document();
    const qreal base = font().pointSizeF() > 0 ? font().pointSizeF() : 10.0;
    QTextCursor cursor(doc);
    cursor.beginEditBlock();

    for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
        QTextBlockFormat bf = block.blockFormat();
        const int level = bf.headingLevel();
        QTextCursor bc(block);

        if (level > 0) {
            static const qreal scale[] = {1.0, 1.4, 1.22, 1.1, 1.0, 1.0, 1.0};
            QTextCharFormat cf;
            cf.setFontPointSize(base * scale[std::min(level, 6)]);
            cf.setFontWeight(QFont::Bold);
            cf.setForeground(QColor("#111827"));
            bc.select(QTextCursor::BlockUnderCursor);
            bc.mergeCharFormat(cf);
            bf.setTopMargin(level <= 2 ? 14 : 10);
            bf.setBottomMargin(6);
        } else if (block.textList()) {
            bf.setLineHeight(130, QTextBlockFormat::ProportionalHeight);
            bf.setTopMargin(0);
            bf.setBottomMargin(3);
        } else {
            bf.setLineHeight(135, QTextBlockFormat::ProportionalHeight);
            if (bf.bottomMargin() < 6)
                bf.setBottomMargin(6);
        }
        QTextCursor fc(block);
        fc.setBlockFormat(bf);

        // Inline code: light grey background
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (fragment.isValid() && fragment.charFormat().fontFixedPitch()) {
                QTextCursor cc(doc);
                cc.setPosition(fragment.position());
                cc.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
                QTextCharFormat cf;
                cf.setBackground(QColor("#f3f4f6"));
                cf.setForeground(QColor("#be185d"));
                cc.mergeCharFormat(cf);
            }
        }
    }
    styleTables(doc->rootFrame());
    cursor.endEditBlock();
}

void MarkdownView::updateHeight()
{
    document()->setTextWidth(viewport()->width());
    const int h = qCeil(document()->size().height()) + 2;
    if (h != height())
        setFixedHeight(h);
}

void MarkdownView::resizeEvent(QResizeEvent* event)
{
    QTextBrowser::resizeEvent(event);
    updateHeight();
}

void MarkdownView::wheelEvent(QWheelEvent* event)
{
    event->ignore(); // propagate to the conversation scroll area
}

// ===========================================================================
// ChatMessage
// ===========================================================================

ChatMessage::ChatMessage(Role role, QWidget* parent) : QFrame(parent), m_role(role)
{
    auto* outer = new QHBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    m_bubble = new QFrame(this);
    auto* layout = new QVBoxLayout(m_bubble);

    if (role == Role::User) {
        m_bubble->setObjectName("userBubble");
        m_bubble->setStyleSheet(QString("QFrame#userBubble { background: %1; border-radius: 16px; "
                                        "border-bottom-right-radius: 4px; }").arg(ACCENT));
        layout->setContentsMargins(14, 9, 14, 9);
        m_textLabel = new QLabel(m_bubble);
        m_textLabel->setWordWrap(true);
        m_textLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_textLabel->setStyleSheet("QLabel { color: white; background: transparent; }");
        layout->addWidget(m_textLabel);
        outer->addStretch(1);
        outer->addWidget(m_bubble);
    } else if (role == Role::Notice) {
        m_bubble->setObjectName("noticeBubble");
        m_bubble->setStyleSheet("QFrame#noticeBubble { background: #fffbeb; border: 1px solid #fde68a; border-radius: 10px; }");
        layout->setContentsMargins(12, 8, 12, 8);
        m_textLabel = new QLabel(m_bubble);
        m_textLabel->setWordWrap(true);
        m_textLabel->setOpenExternalLinks(true);
        m_textLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
        m_textLabel->setStyleSheet("QLabel { color: #92400e; background: transparent; }");
        layout->addWidget(m_textLabel);
        outer->addWidget(m_bubble, 1);
    } else {
        m_bubble->setObjectName("assistantCard");
        m_bubble->setStyleSheet("QFrame#assistantCard { background: white; border: 1px solid #e5e7eb; border-radius: 14px; }");
        layout->setContentsMargins(18, 14, 18, 12);
        layout->setSpacing(8);

        // Header: avatar, name, status, copy button
        auto* header = new QHBoxLayout();
        header->setSpacing(8);
        auto* avatar = new QLabel("C", m_bubble);
        avatar->setFixedSize(26, 26);
        avatar->setAlignment(Qt::AlignCenter);
        avatar->setStyleSheet("QLabel { background: #d97757; color: white; border-radius: 13px; font-weight: bold; }");
        auto* name = new QLabel("Claude", m_bubble);
        name->setStyleSheet("QLabel { font-weight: 600; color: #111827; background: transparent; border: none; }");
        m_statusLabel = new QLabel(m_bubble);
        m_statusLabel->setStyleSheet("QLabel { color: #6b7280; background: transparent; border: none; }");
        m_copyButton = new QToolButton(m_bubble);
        m_copyButton->setText(tr("Copy"));
        m_copyButton->setToolTip(tr("Copy the answer as Markdown"));
        m_copyButton->setCursor(Qt::PointingHandCursor);
        m_copyButton->setStyleSheet("QToolButton { border: none; color: #6b7280; padding: 2px 6px; border-radius: 6px; background: transparent; }"
                                    "QToolButton:hover { background: #f3f4f6; color: #111827; }");
        m_copyButton->setVisible(false);
        connect(m_copyButton, &QToolButton::clicked, this, [this]() {
            QApplication::clipboard()->setText(m_markdown);
            m_copyButton->setText(tr("Copied ✓"));
            QTimer::singleShot(1500, m_copyButton, [b = m_copyButton]() { b->setText(tr("Copy")); });
        });
        header->addWidget(avatar);
        header->addWidget(name);
        header->addWidget(m_statusLabel, 1);
        header->addWidget(m_copyButton);
        layout->addLayout(header);

        // Data consulted through MCP
        m_toolsLabel = new QLabel(m_bubble);
        m_toolsLabel->setWordWrap(true);
        m_toolsLabel->setTextFormat(Qt::RichText);
        m_toolsLabel->setStyleSheet("QLabel { color: #6b7280; background: transparent; border: none; }");
        m_toolsLabel->setVisible(false);
        layout->addWidget(m_toolsLabel);

        m_view = new MarkdownView(m_bubble);
        m_view->setVisible(false);
        layout->addWidget(m_view);

        m_footerLabel = new QLabel(m_bubble);
        m_footerLabel->setStyleSheet("QLabel { color: #9ca3af; background: transparent; border: none; }");
        m_footerLabel->setVisible(false);
        layout->addWidget(m_footerLabel);

        outer->addWidget(m_bubble, 1);

        m_renderTimer = new QTimer(this);
        m_renderTimer->setSingleShot(true);
        m_renderTimer->setInterval(70);
        connect(m_renderTimer, &QTimer::timeout, this, &ChatMessage::render);

        m_typingTimer = new QTimer(this);
        m_typingTimer->setInterval(400);
        connect(m_typingTimer, &QTimer::timeout, this, [this]() { m_dots = (m_dots + 1) % 4; updateStatus(); });
    }
}

void ChatMessage::setPlainText(const QString& text)
{
    if (m_textLabel)
        m_textLabel->setText(text);
    if (m_role == Role::User)
        setBubbleMaxWidth(m_bubble->maximumWidth() < QWIDGETSIZE_MAX ? m_bubble->maximumWidth() : 600);
}

void ChatMessage::setBubbleMaxWidth(int width)
{
    if (m_role != Role::User)
        return;
    m_bubble->setMaximumWidth(width);
    // A word-wrapped QLabel prefers a narrow width: size the bubble to its text, up to the maximum
    const QFontMetrics fm(m_textLabel->font());
    int textWidth = 0;
    for (const QString& line : m_textLabel->text().split('\n'))
        textWidth = std::max(textWidth, fm.horizontalAdvance(line));
    const int margins = m_bubble->layout()->contentsMargins().left() + m_bubble->layout()->contentsMargins().right();
    m_textLabel->setMinimumWidth(std::min(textWidth + 4, width - margins));
}

void ChatMessage::appendText(const QString& text)
{
    m_markdown += text;
    if (m_renderTimer && !m_renderTimer->isActive())
        m_renderTimer->start();
}

void ChatMessage::ensureParagraphBreak()
{
    if (!m_markdown.isEmpty() && !m_markdown.endsWith("\n\n"))
        m_markdown += m_markdown.endsWith('\n') ? "\n" : "\n\n";
}

void ChatMessage::addToolCall(const QString& toolName)
{
    if (!m_toolsLabel)
        return;
    m_toolCalls << toolName;

    // Readable, de-duplicated list: "overview · trades ×3 · equity curve"
    QStringList unique;
    QMap<QString, int> counts;
    for (const QString& t : m_toolCalls) {
        QString label = t;
        label.remove("get_");
        label.replace('_', ' ');
        if (!counts.contains(label)) unique << label;
        counts[label]++;
    }
    QStringList parts;
    for (const QString& u : unique)
        parts << (counts[u] > 1 ? QString("%1 ×%2").arg(u).arg(counts[u]) : u).toHtmlEscaped();
    m_toolsLabel->setText(tr("<span style='color:#9ca3af'>Data consulted</span>&nbsp; %1")
                              .arg(parts.join(" <span style='color:#d1d5db'>·</span> ")));
    m_toolsLabel->setVisible(true);
    updateStatus();
}

void ChatMessage::setRunning(bool running)
{
    m_running = running;
    if (!m_typingTimer)
        return;
    if (running) {
        m_typingTimer->start();
    } else {
        m_typingTimer->stop();
        render();
        m_copyButton->setVisible(!m_markdown.isEmpty());
    }
    updateStatus();
}

void ChatMessage::updateStatus()
{
    if (!m_statusLabel)
        return;
    if (!m_running) {
        m_statusLabel->clear();
        return;
    }
    const QString dots = QString(".").repeated(m_dots);
    QString text = m_markdown.isEmpty()
        ? (m_toolCalls.isEmpty() ? tr("thinking") : tr("reading the backtest data"))
        : tr("writing");
    m_statusLabel->setText(QString("· %1%2").arg(text, dots));
}

void ChatMessage::setFooter(const QString& text)
{
    if (!m_footerLabel)
        return;
    m_footerLabel->setText(text);
    m_footerLabel->setVisible(!text.isEmpty());
}

void ChatMessage::setError(const QString& message)
{
    ensureParagraphBreak();
    m_markdown += QString("> ⚠ %1\n").arg(message);
    render();
}

void ChatMessage::render()
{
    if (!m_view)
        return;
    m_view->setVisible(!m_markdown.isEmpty());
    m_view->setMarkdownText(m_markdown);
}

// ===========================================================================
// ChatThread
// ===========================================================================

ChatThread::ChatThread(QWidget* parent) : QScrollArea(parent)
{
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setObjectName("chatThread");
    setStyleSheet("QScrollArea#chatThread { background: #f6f7f9; border: none; }"
                  "QWidget#chatContent { background: #f6f7f9; }"
                  "QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }"
                  "QScrollBar::handle:vertical { background: #d1d5db; border-radius: 3px; min-height: 30px; margin: 0 2px; }"
                  "QScrollBar::handle:vertical:hover { background: #9ca3af; }"
                  "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
                  "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }");

    auto* content = new QWidget(this);
    content->setObjectName("chatContent");
    auto* hbox = new QHBoxLayout(content);
    hbox->setContentsMargins(20, 20, 20, 20);

    m_column = new QWidget(content);
    m_column->setMaximumWidth(COLUMN_MAX_WIDTH);
    m_column->setStyleSheet("background: transparent;");
    m_columnLayout = new QVBoxLayout(m_column);
    m_columnLayout->setContentsMargins(0, 0, 0, 0);
    m_columnLayout->setSpacing(14);
    m_columnLayout->addStretch(1);

    hbox->addStretch(0);
    hbox->addWidget(m_column, 1);
    hbox->addStretch(0);
    setWidget(content);

    // Follow the stream unless the user scrolled up
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        m_stickToBottom = value >= verticalScrollBar()->maximum() - 40;
    });
    connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int max) {
        if (m_stickToBottom)
            verticalScrollBar()->setValue(max);
    });
}

void ChatThread::setEmptyState(QWidget* widget)
{
    m_emptyState = widget;
    m_columnLayout->insertWidget(0, widget);
    widget->setVisible(m_messages.isEmpty());
}

void ChatThread::addMessage(ChatMessage* message)
{
    if (m_emptyState)
        m_emptyState->setVisible(false);
    m_messages << message;
    m_columnLayout->insertWidget(m_columnLayout->count() - 1, message);
    updateBubbleWidths();
    m_stickToBottom = true;
    QTimer::singleShot(0, this, &ChatThread::scrollToBottom);
}

void ChatThread::clearMessages()
{
    for (ChatMessage* m : m_messages)
        m->deleteLater();
    m_messages.clear();
    if (m_emptyState)
        m_emptyState->setVisible(true);
    m_stickToBottom = true;
}

void ChatThread::scrollToBottom()
{
    verticalScrollBar()->setValue(verticalScrollBar()->maximum());
}

void ChatThread::resizeEvent(QResizeEvent* event)
{
    QScrollArea::resizeEvent(event);
    updateBubbleWidths();
}

void ChatThread::updateBubbleWidths()
{
    const int width = std::min(viewport()->width() - 40, COLUMN_MAX_WIDTH);
    for (ChatMessage* m : m_messages)
        m->setBubbleMaxWidth(static_cast<int>(width * 0.75));
}

// ===========================================================================
// ChatInput
// ===========================================================================

ChatInput::ChatInput(QWidget* parent) : QFrame(parent)
{
    setObjectName("chatInput");
    setStyleSheet("QFrame#chatInput { background: white; border: 1px solid #d1d5db; border-radius: 20px; }"
                  "QFrame#chatInput[focused=\"true\"] { border: 1px solid #93c5fd; }");

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(14, 6, 6, 6);
    layout->setSpacing(8);

    m_edit = new QPlainTextEdit(this);
    m_edit->setFrameShape(QFrame::NoFrame);
    m_edit->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_edit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_edit->setTabChangesFocus(true);
    m_edit->setStyleSheet("QPlainTextEdit { background: transparent; border: none; color: #111827; }");
    m_edit->document()->setDocumentMargin(4);
    m_edit->installEventFilter(this);
    connect(m_edit, &QPlainTextEdit::textChanged, this, [this]() { adjustHeight(); updateButton(); });

    m_sendButton = new QToolButton(this);
    m_sendButton->setFixedSize(34, 34);
    m_sendButton->setCursor(Qt::PointingHandCursor);
    connect(m_sendButton, &QToolButton::clicked, this, [this]() {
        if (m_busy) emit stopRequested();
        else submit();
    });

    layout->addWidget(m_edit, 1);
    layout->addWidget(m_sendButton, 0, Qt::AlignBottom);
    adjustHeight();
    updateButton();
}

void ChatInput::setBusy(bool busy)
{
    m_busy = busy;
    updateButton();
}

void ChatInput::setInputEnabled(bool enabled)
{
    m_enabled = enabled;
    m_edit->setReadOnly(!enabled);
    updateButton();
}

void ChatInput::setPlaceholderText(const QString& text)
{
    m_edit->setPlaceholderText(text);
}

void ChatInput::focusInput()
{
    m_edit->setFocus();
}

bool ChatInput::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_edit) {
        if (event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !(key->modifiers() & Qt::ShiftModifier)) {
                if (!m_busy)
                    submit();
                return true;
            }
        } else if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
            setProperty("focused", event->type() == QEvent::FocusIn);
            style()->unpolish(this);
            style()->polish(this);
        }
    }
    return QFrame::eventFilter(watched, event);
}

void ChatInput::submit()
{
    const QString text = m_edit->toPlainText().trimmed();
    if (text.isEmpty() || !m_enabled || m_busy)
        return;
    m_edit->clear();
    emit submitted(text);
}

void ChatInput::adjustHeight()
{
    const int lineHeight = m_edit->fontMetrics().lineSpacing();
    const int lines = std::clamp(static_cast<int>(m_edit->document()->size().height()), 1, 6);
    m_edit->setFixedHeight(lines * lineHeight + 2 * static_cast<int>(m_edit->document()->documentMargin()) + 4);
}

void ChatInput::updateButton()
{
    if (m_busy) {
        m_sendButton->setText("■");
        m_sendButton->setToolTip(tr("Stop"));
        m_sendButton->setEnabled(true);
        m_sendButton->setStyleSheet("QToolButton { background: #111827; color: white; border-radius: 17px; font-size: 13px; border: none; }"
                                    "QToolButton:hover { background: #374151; }");
        return;
    }
    const bool canSend = m_enabled && !m_edit->toPlainText().trimmed().isEmpty();
    m_sendButton->setText("↑");
    m_sendButton->setToolTip(tr("Send (Enter)"));
    m_sendButton->setEnabled(canSend);
    m_sendButton->setStyleSheet(QString("QToolButton { background: %1; color: white; border-radius: 17px; font-size: 17px; "
                                        "font-weight: bold; border: none; }"
                                        "QToolButton:hover { background: #1d4ed8; }"
                                        "QToolButton:disabled { background: #e5e7eb; color: #9ca3af; }").arg(ACCENT));
}

} // namespace aichat
