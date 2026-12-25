#pragma once

#include "ayu/features/telegram_mcp_policy.h"
#include "ayu/features/telegram_mcp_protocol.h"

#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtNetwork/QLocalServer>
#include <QtNetwork/QLocalSocket>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace Ayu::Mcp {

struct BackendCallResult {
	bool ok = false;
	QJsonObject data = {};
	QString error = {};
	bool deniedByNever = false;

	static BackendCallResult Ok(QJsonObject payload = {}) {
		return { true, std::move(payload), {}, false };
	}
	static BackendCallResult Fail(QString message) {
		return { false, {}, std::move(message), false };
	}
	static BackendCallResult DeniedNever(QString message) {
		return { false, {}, std::move(message), true };
	}
};

struct DesignOperationResult {
	bool ok = false;
	QString error = {};
	int revision = 0;
	int undoDepth = 0;
	QJsonObject appliedDiff = {};
	QJsonObject snapshot = {};

	[[nodiscard]] QJsonObject toJson() const;
};

struct DesignBridge {
	std::function<DesignOperationResult(const QJsonObject &patch, const QString &reason)> applyPatch = {};
	std::function<DesignOperationResult()> undoLast = {};
	std::function<QJsonObject()> activeDesign = {};
};

class TelegramMcpBackend {
public:
	virtual ~TelegramMcpBackend() = default;

	[[nodiscard]] virtual qint64 selfUserId() const = 0;
	[[nodiscard]] virtual QString chatTitle(const QString &chatId) const {
		Q_UNUSED(chatId);
		return {};
	}

	// Read-only (ALLOW by default, filtered against Secret Chats & 777000)
	[[nodiscard]] virtual BackendCallResult listChats(int limit) = 0;
	[[nodiscard]] virtual BackendCallResult listUnread(int limit) = 0;
	[[nodiscard]] virtual BackendCallResult searchChats(const QString &query, int limit) = 0;
	[[nodiscard]] virtual BackendCallResult readMessages(const QString &chatId, int limit) = 0;
	[[nodiscard]] virtual BackendCallResult getSelectedMessages() {
		return BackendCallResult::Fail(QStringLiteral("get_selected_messages is not supported by this backend"));
	}
	[[nodiscard]] virtual BackendCallResult getChatInfo(const QString &chatId) = 0;
	[[nodiscard]] virtual BackendCallResult downloadMedia(const QJsonObject &params) {
		Q_UNUSED(params);
		return BackendCallResult::Fail(QStringLiteral("download_media is not supported by this backend"));
	}

	// Strictly local-only non-clobbering draft staging (zero cloud sync)
	[[nodiscard]] virtual BackendCallResult stageReplyDraft(const QJsonObject &params) {
		Q_UNUSED(params);
		return BackendCallResult::Fail(QStringLiteral("stage_reply_draft is not supported by this backend"));
	}

	// Mutating (create_draft is ALLOW unless tainted; others are ASK)
	[[nodiscard]] virtual BackendCallResult createDraft(const QJsonObject &params) = 0;
	[[nodiscard]] virtual BackendCallResult sendMessage(const QJsonObject &params) = 0;
	[[nodiscard]] virtual BackendCallResult editMessage(const QJsonObject &params) = 0;
	[[nodiscard]] virtual BackendCallResult deleteMessage(const QJsonObject &params) = 0;
	[[nodiscard]] virtual BackendCallResult pinMessage(const QJsonObject &params) = 0;
	[[nodiscard]] virtual BackendCallResult muteChat(const QJsonObject &params) = 0;
};

[[nodiscard]] QString DefaultSocketPath();

// Ensures the parent directory exists, is owner-only (0700), not a symlink,
// and owned by geteuid(). Fails closed otherwise.
[[nodiscard]] bool EnsureSecureSocketDir(
	const QString &socketPath,
	QString *errorOut = nullptr);

// Validates an optional media export savePath (must reside under $HOME or
// $XDG_RUNTIME_DIR/ayugram-mcp-media and never inside sensitive dirs like
// tdata, .ssh, .gnupg, .aws, .kube, keyrings, or browser profiles).
[[nodiscard]] bool ValidateSafeMediaSavePath(
	const QString &savePath,
	QString *resolvedOut = nullptr,
	QString *errorOut = nullptr);

// Validates an existing readable local file path for stage_reply_draft
// attachmentPath (must be a canonical regular file under $HOME, $XDG_RUNTIME_DIR,
// or /tmp, outside sensitive directories, <= 20 MiB).
[[nodiscard]] bool ValidateSafeStagingAttachmentPath(
	const QString &filePath,
	QString *resolvedOut = nullptr,
	QString *errorOut = nullptr);

[[nodiscard]] QString DefaultMediaExportDir();

class TelegramMcpServer final : public QObject {
public:
	explicit TelegramMcpServer(
		std::shared_ptr<TelegramMcpBackend> backend = nullptr,
		DesignBridge designBridge = {},
		QObject *parent = nullptr);
	~TelegramMcpServer() override;

	[[nodiscard]] bool start(
		const QString &socketPath = DefaultSocketPath(),
		QString *errorOut = nullptr);
	void stop();
	[[nodiscard]] bool isListening() const;
	[[nodiscard]] QString socketPath() const;

	void setBackend(std::shared_ptr<TelegramMcpBackend> backend);
	void setDesignBridge(DesignBridge bridge);
	void setApprovalTtlMs(qint64 ttlMs);
	void setClock(std::function<qint64()> nowMsFn);
	void setOnApprovalsChanged(std::function<void()> callback);
	void setOnPolicyChanged(std::function<void()> callback);
	void setOnDesignChanged(std::function<void(const DesignOperationResult &)> callback);

	[[nodiscard]] PolicyEngine &policy();
	[[nodiscard]] const PolicyEngine &policy() const;

	// Direct JSON-RPC 2.0 dispatcher (also invoked for every Unix socket frame).
	// Uses server-assigned peerScopeKey rather than untrusted LLM sessionId.
	[[nodiscard]] QJsonObject handleRpcObject(const QJsonObject &frame);
	[[nodiscard]] QJsonObject handleRpcObjectForScope(
		const QJsonObject &frame,
		const QString &peerScopeKey);

	// Convenience inspection helpers for Desktop UI / tests.
	[[nodiscard]] std::vector<ApprovalTicket> listApprovals(bool pendingOnly = false);
	[[nodiscard]] std::optional<ApprovalTicket> getApproval(const QString &approvalId);
	void expireStaleApprovals();

private:
	struct ClientConnection {
		QLocalSocket *socket = nullptr;
		FrameDecoder decoder;
		QString peerScopeKey;
	};

	void onNewConnection();
	void onClientReadyRead(QLocalSocket *socket);
	void onClientDisconnected(QLocalSocket *socket);

	[[nodiscard]] QJsonObject handleServerInfo(const QJsonValue &id, const QString &peerScope);
	[[nodiscard]] QJsonObject handlePolicyGet(const QJsonValue &id, const QJsonObject &params, const QString &peerScope);
	[[nodiscard]] QJsonObject handlePolicyEvaluate(const QJsonValue &id, const QJsonObject &params, const QString &peerScope);
	[[nodiscard]] QJsonObject handlePolicySetRule(const QJsonValue &id, const QJsonObject &params, const QString &peerScope);
	[[nodiscard]] QJsonObject handleToolsList(const QJsonValue &id);
	[[nodiscard]] QJsonObject handleToolsCall(const QJsonValue &id, const QJsonObject &params, const QString &peerScope);
	[[nodiscard]] QJsonObject handleApprovalsList(const QJsonValue &id, const QJsonObject &params, const QString &peerScope);
	[[nodiscard]] QJsonObject handleApprovalsGet(const QJsonValue &id, const QJsonObject &params);
	[[nodiscard]] QJsonObject handleApprovalsDecide(const QJsonValue &id, const QJsonObject &params);

	[[nodiscard]] BackendCallResult executeAction(
		const QString &action,
		const QJsonObject &arguments,
		const QString &sessionId);

	[[nodiscard]] QJsonObject filterChatsPayload(const QJsonObject &payload) const;
	[[nodiscard]] QJsonObject processReadMessagesPayload(
		const QString &chatId,
		const QString &sessionId,
		const QJsonObject &payload);

	[[nodiscard]] qint64 nowMs() const;
	void pruneHistoricalApprovals();

	std::shared_ptr<TelegramMcpBackend> _backend;
	DesignBridge _designBridge;
	PolicyEngine _policy;
	QLocalServer _server;
	QString _socketPath;
	qint64 _approvalTtlMs = kDefaultApprovalTtlMs;
	std::function<qint64()> _clock;
	std::function<void()> _onApprovalsChanged;
	std::function<void()> _onPolicyChanged;
	std::function<void(const DesignOperationResult &)> _onDesignChanged;
	std::map<QLocalSocket*, std::unique_ptr<ClientConnection>> _clients;
	std::vector<ApprovalTicket> _approvals;
	quint64 _nextConnSeq = 1;
};

} // namespace Ayu::Mcp
