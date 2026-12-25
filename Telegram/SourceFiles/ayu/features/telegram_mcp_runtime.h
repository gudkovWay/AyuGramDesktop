#pragma once

#include "ayu/features/telegram_mcp_policy.h"
#include "ayu/features/telegram_mcp_protocol.h"
#include "ayu/features/telegram_mcp_server.h"

#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QProcess>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace Main {
class Session;
} // namespace Main

namespace Ayu::Mcp {

struct AssistantToolTrace {
	QString name = {};
	QString label = {};
	bool ok = true;
	qint64 durationMs = 0;
	QString detail = {};
	QString artifactPath = {};
};

struct AssistantMessage {
	QString id = {};
	QString role = {}; // "user", "assistant", "system"
	QString text = {};
	QString status = {}; // "streaming", "done", "error", "compacted"
	qint64 timestampMs = 0;
	std::vector<AssistantToolTrace> toolTraces = {};
};

struct AssistantThread {
	QString threadId = {};
	QString title = {};
	bool pinned = false;
	qint64 createdAtMs = 0;
	qint64 updatedAtMs = 0;
	qint64 contextTokens = 0;
	qint64 contextWindow = 1000000;
	int sessionEpoch = 0;
	QString modelProvider = QStringLiteral("deepseek");
	QString modelId = QStringLiteral("deepseek-flash");
	QString modelName = QStringLiteral("DeepSeek-V4.1-Flash");
	QString thinkingLevel = QStringLiteral("low");
	QString lastCompactSummary = {};
	std::vector<AssistantMessage> messages = {};
};

struct ModelOption {
	QString provider = {};
	QString modelId = {};
	QString displayName = {};
	QStringList thinkingLevels = {};
	QString defaultThinking = {};
	qint64 contextWindow = 0;
};

struct AskRequest {
	QString prompt = {};
	QString pinnedChatId = {};
	QString pinnedChatTitle = {};
	qint64 quotedMessageId = 0;
	QString quotedMessageText = {};
	QString quotedMediaType = {};
	bool summarizeFromQuoted = false;
	bool draftReplyMode = false;
};

struct LoopSchedule {
	QString id = {};
	QString threadId = {};
	QString prompt = {};
	QString pinnedChatId = {};
	QString pinnedChatTitle = {};
	int intervalSecs = 300;
	qint64 createdAtMs = 0;
	qint64 lastRunAtMs = 0;
	qint64 nextRunAtMs = 0;
	bool enabled = true;
};

struct InjectionGuardStatus {
	bool enabled = true;
	bool tainted = false;
	int taintCount = 0;
	QString lastReason = {};
};

struct SelectedMessagesSnapshot {
	quint64 peerId = 0;
	qint64 topicRootId = 0;
	std::vector<qint64> msgIds;
};

struct StagedDraftAttachment {
	quint64 peerId = 0;
	qint64 topicRootId = 0;
	QString filePath;
	QString fileName;
	qint64 bytes = 0;
};

class Runtime final : public QObject {
	Q_OBJECT

public:
	[[nodiscard]] static Runtime &Instance();

	// Lifecycle: binds live Main::Session backend + starts $XDG_RUNTIME_DIR/ayugram-mcp.sock.
	void attachSession(Main::Session *session);
	void detachSession(Main::Session *session = nullptr);
	[[nodiscard]] Main::Session *attachedSession() const;

	// Local Unix-socket MCP server status
	[[nodiscard]] QString socketPath() const;
	[[nodiscard]] bool isSocketListening() const;
	[[nodiscard]] QString lastSocketError() const;
	[[nodiscard]] TelegramMcpServer *server();

	// UI hooks for get_selected_messages and strictly local stage_reply_draft
	void setSelectedMessagesProvider(std::function<SelectedMessagesSnapshot()> provider);
	void setActiveComposerTextProvider(std::function<QString(quint64 peerId, qint64 topicRootId)> provider);
	[[nodiscard]] std::optional<StagedDraftAttachment> stagedAttachment(
		quint64 peerId,
		qint64 topicRootId = 0) const;
	void clearStagedAttachment(quint64 peerId, qint64 topicRootId = 0);
	[[nodiscard]] bool isLocalOnlyStagedDraft(quint64 peerId, qint64 topicRootId = 0) const;
	void clearLocalOnlyStagedDraft(quint64 peerId, qint64 topicRootId = 0);

	// Multi-thread persistence (<workdir>/ai-assistant/threads.json)
	[[nodiscard]] std::vector<AssistantThread> threads() const;
	[[nodiscard]] QString activeThreadId() const;
	[[nodiscard]] AssistantThread activeThread() const;
	bool selectThread(const QString &threadId);
	[[nodiscard]] QString createThread(const QString &title = {});
	bool renameThread(const QString &threadId, const QString &title);
	bool deleteThread(const QString &threadId);
	bool clearThread(const QString &threadId = {});
	bool togglePinThread(const QString &threadId);
	[[nodiscard]] QString forkThreadFromMessage(
		const QString &threadId,
		const QString &messageId);

	// Local AI Assistant chat controller (never sent to Telegram servers)
	void askAssistant(const AskRequest &req);
	void askAssistant(
		const QString &prompt,
		const QString &activeChatId,
		const QString &activeChatTitle);
	void askAssistant(const QString &prompt, const QString &activeChatContext = {});
	void stopAssistant();
	void newAssistantSession();
	void retryLastMessage();
	void compactActiveThread(const QString &instructions = {});
	[[nodiscard]] std::vector<ModelOption> availableModels() const;
	bool setThreadModel(
		const QString &threadId,
		const QString &provider,
		const QString &modelId,
		const QString &thinkingLevel);
	[[nodiscard]] bool isAssistantBusy() const;
	[[nodiscard]] bool isCompacting() const;
	[[nodiscard]] QString assistantStatusText() const;
	[[nodiscard]] std::vector<AssistantMessage> assistantHistory() const;

	// Policy, Approvals & Design controls for the Dock UI
	[[nodiscard]] std::vector<ApprovalTicket> pendingApprovals() const;
	[[nodiscard]] std::vector<PolicyRuleDescriptor> policyRules() const;
	[[nodiscard]] InjectionGuardStatus injectionGuardState() const;
	[[nodiscard]] QJsonObject decideApproval(
		const QString &approvalId,
		bool approve,
		const QString &reason = QStringLiteral("desktop_ui"),
		const QJsonObject &editedPayload = {});
	[[nodiscard]] PolicyUpdateResult setRuleTier(
		const QString &action,
		PolicyTier tier);
	void resetInjectionGuardTaint();

	// Latest design.json patch telemetry for the compact undo bar
	[[nodiscard]] QJsonObject lastDesignDiff() const;
	[[nodiscard]] int lastDesignRevision() const;
	[[nodiscard]] QJsonObject undoLastDesign();

	// Local /loop scheduler (<workdir>/ai-assistant/loops.json; 0% idle timer when empty)
	[[nodiscard]] std::vector<LoopSchedule> activeLoops() const;
	[[nodiscard]] QString addLoop(
		int intervalSecs,
		const QString &prompt,
		const QString &pinnedChatId = {},
		const QString &pinnedChatTitle = {},
		const QString &threadId = {});
	bool removeLoop(const QString &loopId);

	// PascalCase convenience aliases
	void AskAssistant(const AskRequest &req) { askAssistant(req); }
	void AskAssistant(
			const QString &prompt,
			const QString &activeChatId,
			const QString &activeChatTitle) {
		askAssistant(prompt, activeChatId, activeChatTitle);
	}
	void AskAssistant(const QString &prompt, const QString &activeChatContext = {}) {
		askAssistant(prompt, activeChatContext);
	}
	void StopAssistant() { stopAssistant(); }
	void NewAssistantSession() { newAssistantSession(); }
	bool ClearThread(const QString &threadId = {}) { return clearThread(threadId); }
	[[nodiscard]] std::vector<AssistantMessage> AssistantHistory() const { return assistantHistory(); }
	[[nodiscard]] std::vector<ApprovalTicket> PendingApprovals() const { return pendingApprovals(); }
	[[nodiscard]] std::vector<PolicyRuleDescriptor> PolicyRules() const { return policyRules(); }
	[[nodiscard]] InjectionGuardStatus InjectionGuardState() const { return injectionGuardState(); }
	[[nodiscard]] QJsonObject DecideApproval(
			const QString &approvalId,
			bool approve,
			const QString &reason = QStringLiteral("desktop_ui"),
			const QJsonObject &editedPayload = {}) {
		return decideApproval(approvalId, approve, reason, editedPayload);
	}
	[[nodiscard]] PolicyUpdateResult SetRuleTier(const QString &action, PolicyTier tier) {
		return setRuleTier(action, tier);
	}
	[[nodiscard]] QString SocketPath() const { return socketPath(); }
	[[nodiscard]] bool IsSocketListening() const { return isSocketListening(); }

Q_SIGNALS:
	void socketStateChanged();
	void approvalsChanged();
	void policyChanged();
	void designChanged();
	void assistantUpdated();
	void assistantDelta(
		const QString &threadId,
		const QString &messageId,
		const QString &fullText);
	void threadsChanged();
	void contextChanged();
	void loopsChanged();
	void stagedDraftChanged(quint64 peerId, qint64 topicRootId);

private:
	explicit Runtime(QObject *parent = nullptr);
	~Runtime() override;

	struct Impl;
	std::unique_ptr<Impl> _impl;
};

} // namespace Ayu::Mcp
