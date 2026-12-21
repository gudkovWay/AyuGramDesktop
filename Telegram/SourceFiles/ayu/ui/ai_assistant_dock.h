#pragma once

#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtWidgets/QWidget>

#include <cstdint>
#include <functional>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QVBoxLayout;

namespace Ayu::Obsidian {

class AiAssistantDock final : public QWidget {
	Q_OBJECT

public:
	struct ActiveChatInfo {
		QString chatId;
		QString chatTitle;
	};

	struct QuotedMessageContext {
		QString chatId;
		QString chatTitle;
		qint64 messageId = 0;
		QString text;
		QString mediaType;
	};

	explicit AiAssistantDock(QWidget *parent = nullptr);
	~AiAssistantDock() override;

	void setActiveChatContextProvider(std::function<QString()> provider);
	void setActiveChatInfoProvider(std::function<ActiveChatInfo()> provider);
	void setJumpToMessageHandler(std::function<void(const QString &chatHint, qint64 messageId)> handler);
	void setInsertIntoChatHandler(std::function<void(const QString &text)> handler);

	void notifyActiveChatChanged(const QString &chatId, const QString &chatTitle);
	void openWithQuotedMessage(
		const QuotedMessageContext &ctx,
		bool draftReplyMode = false,
		bool summarizeFromHere = false);

	void focusComposer();
	void showAssistantTab();
	void showPolicyTab();

Q_SIGNALS:
	void closeRequested();

protected:
	void paintEvent(QPaintEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;
	void showEvent(QShowEvent *event) override;
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	void refreshIfScaleChanged();
	void applyDesignStyles();
	void rebuildHeaderState();
	void rebuildTelemetryStrip();
	void rebuildApprovals();
	void rebuildDesignUndoBar();
	void rebuildChatStream();
	void rebuildContextChipRow();
	void rebuildPolicyList();
	void updateComposerButton();
	void handleAssistantDelta(const QString &threadId, const QString &messageId, const QString &fullText);
	void showThreadDropdown();
	void showModelMenu();
	void showLoopsMenu();
	void submitPrompt(const QString &overridePrompt = {}, bool draftReplyMode = false, bool summarizeFromQuoted = false);
	void setActiveTab(int index);
	[[nodiscard]] bool isScrollNearBottom() const;
	void applyScrollValue(int value);
	void pinScrollToBottom();
	void scrollToBottom();
	void updateJumpToBottomPill();
	void positionJumpToBottomPill();
	void updateContextScrollHeight();
	[[nodiscard]] ActiveChatInfo effectivePinnedChat() const;

	std::function<QString()> _contextProvider;
	std::function<ActiveChatInfo()> _chatInfoProvider;
	std::function<void(const QString &, qint64)> _jumpToMessageHandler;
	std::function<void(const QString &)> _insertIntoChatHandler;

	uint64_t _designListenerId = 0;
	int _lastScale = 0;
	int _activeTab = 0;
	bool _composerFocused = false;
	bool _chatPinDismissed = false;
	QString _pinnedChatId;
	QString _pinnedChatTitle;
	QuotedMessageContext _quotedContext;

	// Live streaming label (zero-thrash in-place delta updates) + scroll state
	QString _streamingMessageId;
	QPointer<QLabel> _streamingLabel;
	QString _lastRenderedThreadId;
	bool _hasUnseenStreamOutput = false;
	bool _stickToBottom = true;
	bool _programmaticScroll = false;
	bool _rebuildingStream = false;
	int _pendingScrollRestore = -1;

	// Header widgets
	QWidget *_header = nullptr;
	QPushButton *_threadPickerBtn = nullptr;
	QPushButton *_newThreadBtn = nullptr;
	QPushButton *_assistantTabBtn = nullptr;
	QPushButton *_policyTabBtn = nullptr;
	QPushButton *_closeBtn = nullptr;
	QPointer<QFrame> _threadPopover;

	// Stacked content
	QStackedWidget *_stack = nullptr;

	// Assistant tab: telemetry & controls strip
	QWidget *_telemetryStrip = nullptr;
	QLabel *_contextLabel = nullptr;
	QWidget *_contextTrack = nullptr;
	QWidget *_contextFill = nullptr;
	QPushButton *_compactBtn = nullptr;
	QPushButton *_modelBtn = nullptr;

	// Assistant tab: approvals, design bar, chat stream, composer
	QWidget *_approvalsSection = nullptr;
	QVBoxLayout *_approvalsLayout = nullptr;
	QWidget *_designBar = nullptr;
	QLabel *_designBarLabel = nullptr;
	QPushButton *_designUndoBtn = nullptr;
	QScrollArea *_chatScroll = nullptr;
	QWidget *_chatContainer = nullptr;
	QVBoxLayout *_chatLayout = nullptr;
	QPushButton *_jumpBottomPill = nullptr;

	QScrollArea *_contextScroll = nullptr;
	QWidget *_contextRowWidget = nullptr;
	QPushButton *_pinnedChatChip = nullptr;
	QPushButton *_quotedChip = nullptr;
	QPushButton *_loopsChip = nullptr;
	QPushButton *_quickDigestBtn = nullptr;
	QPushButton *_quickUnreadBtn = nullptr;
	QPushButton *_quickMentionsBtn = nullptr;
	QPushButton *_quickSaveMediaBtn = nullptr;
	QWidget *_composerFrame = nullptr;
	QPlainTextEdit *_composerEdit = nullptr;
	QPushButton *_sendStopBtn = nullptr;

	// Policy tab widgets
	QWidget *_guardCard = nullptr;
	QLabel *_guardTitle = nullptr;
	QLabel *_guardChip = nullptr;
	QPushButton *_guardResetBtn = nullptr;
	QLabel *_socketInfoLabel = nullptr;
	QScrollArea *_policyScroll = nullptr;
	QWidget *_policyContainer = nullptr;
	QVBoxLayout *_policyLayout = nullptr;
	QWidget *_accentCard = nullptr;
	QWidget *_accentSwatch = nullptr;
	QLabel *_accentTitle = nullptr;
	QLabel *_accentHexLabel = nullptr;
	QPushButton *_reloadDesignBtn = nullptr;
};

} // namespace Ayu::Obsidian
