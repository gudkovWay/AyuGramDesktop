#include "ayu/features/telegram_mcp_protocol.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonParseError>

namespace Ayu::Mcp {
namespace {

QString TruncatePreview(const QString &text, int maxLen = 180) {
	const auto compact = text.simplified();
	if (compact.size() <= maxLen) {
		return compact;
	}
	return compact.left(maxLen - 1) + QChar(0x2026);
}

QJsonObject MakeToolDef(
		const QString &name,
		const QString &description,
		const QJsonObject &properties,
		const QJsonArray &required = {}) {
	return {
		{ QStringLiteral("name"), name },
		{ QStringLiteral("description"), description },
		{ QStringLiteral("inputSchema"), QJsonObject{
			{ QStringLiteral("type"), QStringLiteral("object") },
			{ QStringLiteral("properties"), properties },
			{ QStringLiteral("required"), required },
			{ QStringLiteral("additionalProperties"), true },
		} },
	};
}

} // namespace

QString ApprovalStatusToString(ApprovalStatus status) {
	switch (status) {
	case ApprovalStatus::Pending: return QStringLiteral("pending");
	case ApprovalStatus::Approved: return QStringLiteral("approved");
	case ApprovalStatus::Executed: return QStringLiteral("executed");
	case ApprovalStatus::Rejected: return QStringLiteral("rejected");
	case ApprovalStatus::Expired: return QStringLiteral("expired");
	case ApprovalStatus::Failed: return QStringLiteral("failed");
	}
	return QStringLiteral("failed");
}

std::optional<ApprovalStatus> ApprovalStatusFromString(const QString &value) {
	const auto lower = value.trimmed().toLower();
	if (lower == QStringLiteral("pending")) return ApprovalStatus::Pending;
	if (lower == QStringLiteral("approved")) return ApprovalStatus::Approved;
	if (lower == QStringLiteral("executed")) return ApprovalStatus::Executed;
	if (lower == QStringLiteral("rejected")) return ApprovalStatus::Rejected;
	if (lower == QStringLiteral("expired")) return ApprovalStatus::Expired;
	if (lower == QStringLiteral("failed")) return ApprovalStatus::Failed;
	return std::nullopt;
}

QJsonObject ApprovalTicket::toJson() const {
	QJsonObject obj{
		{ QStringLiteral("approvalId"), approvalId },
		{ QStringLiteral("action"), action },
		{ QStringLiteral("source"), source },
		{ QStringLiteral("chatId"), chatId },
		{ QStringLiteral("chatTitle"), chatTitle },
		{ QStringLiteral("preview"), preview },
		{ QStringLiteral("payload"), payload },
		{ QStringLiteral("status"), ApprovalStatusToString(status) },
		{ QStringLiteral("escalatedByInjectionGuard"), escalatedByInjectionGuard },
		{ QStringLiteral("createdAtMs"), createdAtMs },
		{ QStringLiteral("expiresAtMs"), expiresAtMs },
	};
	if (decidedAtMs.has_value()) {
		obj.insert(QStringLiteral("decidedAtMs"), *decidedAtMs);
	}
	if (!decidedBy.isEmpty()) {
		obj.insert(QStringLiteral("decidedBy"), decidedBy);
	}
	if (!decisionReason.isEmpty()) {
		obj.insert(QStringLiteral("decisionReason"), decisionReason);
	}
	if (executionResult.has_value()) {
		obj.insert(QStringLiteral("executionResult"), *executionResult);
	}
	if (!executionError.isEmpty()) {
		obj.insert(QStringLiteral("executionError"), executionError);
	}
	return obj;
}

std::optional<JsonRpcRequest> ParseRpcRequest(
		const QJsonObject &frame,
		QString *errorOut) {
	if (frame.value(QStringLiteral("jsonrpc")).toString() != QStringLiteral("2.0")) {
		if (errorOut) *errorOut = QStringLiteral("jsonrpc must be '2.0'");
		return std::nullopt;
	}
	const auto methodVal = frame.value(QStringLiteral("method"));
	if (!methodVal.isString() || methodVal.toString().trimmed().isEmpty()) {
		if (errorOut) *errorOut = QStringLiteral("method must be a non-empty string");
		return std::nullopt;
	}
	QJsonObject params;
	if (frame.contains(QStringLiteral("params"))) {
		const auto paramsVal = frame.value(QStringLiteral("params"));
		if (paramsVal.isObject()) {
			params = paramsVal.toObject();
		} else if (!paramsVal.isNull() && !paramsVal.isUndefined()) {
			if (errorOut) *errorOut = QStringLiteral("params must be an object");
			return std::nullopt;
		}
	}
	JsonRpcRequest req;
	req.hasId = frame.contains(QStringLiteral("id"));
	req.id = req.hasId ? frame.value(QStringLiteral("id")) : QJsonValue::Null;
	req.method = methodVal.toString().trimmed();
	req.params = std::move(params);
	return req;
}

QJsonObject MakeRpcResult(const QJsonValue &id, const QJsonObject &result) {
	return {
		{ QStringLiteral("jsonrpc"), QStringLiteral("2.0") },
		{ QStringLiteral("id"), id },
		{ QStringLiteral("result"), result },
	};
}

QJsonObject MakeRpcError(
		const QJsonValue &id,
		int code,
		const QString &message,
		const QJsonObject &data) {
	QJsonObject errorObj{
		{ QStringLiteral("code"), code },
		{ QStringLiteral("message"), message },
	};
	if (!data.isEmpty()) {
		errorObj.insert(QStringLiteral("data"), data);
	}
	return {
		{ QStringLiteral("jsonrpc"), QStringLiteral("2.0") },
		{ QStringLiteral("id"), id },
		{ QStringLiteral("error"), errorObj },
	};
}

QByteArray EncodeNdjsonFrame(const QJsonObject &frame) {
	return QJsonDocument(frame).toJson(QJsonDocument::Compact) + '\n';
}

QString SourceLabelForAction(const QString &action) {
	if (action == QStringLiteral("send_message")) return QStringLiteral("Telegram · Send Message");
	if (action == QStringLiteral("edit_message")) return QStringLiteral("Telegram · Edit Message");
	if (action == QStringLiteral("delete_message")) return QStringLiteral("Telegram · Delete Message");
	if (action == QStringLiteral("pin_message")) return QStringLiteral("Telegram · Pin Message");
	if (action == QStringLiteral("mute_chat")) return QStringLiteral("Telegram · Mute Chat");
	if (action == QStringLiteral("download_media")) return QStringLiteral("Telegram · Download Media");
	if (action == QStringLiteral("create_draft")) return QStringLiteral("Telegram · Create Draft");
	if (action == QStringLiteral("stage_reply_draft")) return QStringLiteral("Telegram · Stage Local Draft");
	if (action == QStringLiteral("change_design")) return QStringLiteral("Obsidian · Change Design");
	if (action == QStringLiteral("undo_design")) return QStringLiteral("Obsidian · Undo Design");
	return QStringLiteral("Telegram · %1").arg(action);
}

QString BuildApprovalPreview(const QString &action, const QJsonObject &payload) {
	if (action == QStringLiteral("send_message")
		|| action == QStringLiteral("create_draft")
		|| action == QStringLiteral("stage_reply_draft")
		|| action == QStringLiteral("edit_message")) {
		const auto text = payload.value(QStringLiteral("text")).toString();
		if (!text.isEmpty()) {
			return TruncatePreview(text);
		}
		return QStringLiteral("Empty message payload");
	}
	if (action == QStringLiteral("delete_message")) {
		const auto msgId = payload.value(QStringLiteral("messageId")).toVariant().toString();
		return QStringLiteral("Delete message #%1").arg(msgId.isEmpty() ? QStringLiteral("?") : msgId);
	}
	if (action == QStringLiteral("pin_message")) {
		const auto msgId = payload.value(QStringLiteral("messageId")).toVariant().toString();
		const auto silent = payload.value(QStringLiteral("silent")).toBool(true);
		return QStringLiteral("Pin message #%1%2")
			.arg(msgId.isEmpty() ? QStringLiteral("?") : msgId)
			.arg(silent ? QStringLiteral(" (silent)") : QString());
	}
	if (action == QStringLiteral("mute_chat")) {
		const auto mute = payload.value(QStringLiteral("mute")).toBool(true);
		const auto duration = payload.value(QStringLiteral("durationSecs")).toInt(0);
		if (!mute) {
			return QStringLiteral("Unmute chat notifications");
		}
		return duration > 0
			? QStringLiteral("Mute chat for %1s").arg(duration)
			: QStringLiteral("Mute chat indefinitely");
	}
	if (action == QStringLiteral("change_design")) {
		const auto patch = payload.contains(QStringLiteral("patch"))
			? payload.value(QStringLiteral("patch")).toObject()
			: payload;
		QStringList keys = patch.keys();
		keys.removeAll(QStringLiteral("reason"));
		const auto reason = payload.value(QStringLiteral("reason")).toString();
		const auto summary = QStringLiteral("Patch design.json (%1)").arg(
			keys.isEmpty() ? QStringLiteral("tokens") : keys.join(QStringLiteral(", ")));
		return reason.isEmpty() ? summary : TruncatePreview(summary + QStringLiteral(" — ") + reason);
	}
	if (action == QStringLiteral("undo_design")) {
		return QStringLiteral("Revert last design.json change");
	}
	if (action == QStringLiteral("download_media")) {
		const auto msgId = payload.value(QStringLiteral("messageId")).toVariant().toString();
		const auto savePath = payload.value(QStringLiteral("savePath")).toString();
		return savePath.isEmpty()
			? QStringLiteral("Download media from message #%1").arg(msgId.isEmpty() ? QStringLiteral("?") : msgId)
			: TruncatePreview(QStringLiteral("Save media from #%1 -> %2").arg(msgId, savePath));
	}
	return TruncatePreview(QString::fromUtf8(
		QJsonDocument(payload).toJson(QJsonDocument::Compact)));
}

QJsonArray McpToolDefinitions() {
	QJsonArray tools;
	tools.push_back(MakeToolDef(
		QStringLiteral("list_chats"),
		QStringLiteral("List recent Telegram chats (Secret Chats and 777000 are excluded)."),
		{ { QStringLiteral("limit"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") }, { QStringLiteral("default"), 30 } } } }));
	tools.push_back(MakeToolDef(
		QStringLiteral("list_unread"),
		QStringLiteral("List unread Telegram chat threads (Secret Chats and 777000 are excluded)."),
		{ { QStringLiteral("limit"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") }, { QStringLiteral("default"), 20 } } } }));
	tools.push_back(MakeToolDef(
		QStringLiteral("search_chats"),
		QStringLiteral("Search Telegram chats by title or username."),
		{
			{ QStringLiteral("query"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("limit"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") }, { QStringLiteral("default"), 20 } } },
		},
		{ QStringLiteral("query") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("read_messages"),
		QStringLiteral("Read messages from a chat (includes forwardedFromName, replyToMessageId, topicRootId, tgLink). Reading peer messages activates scoped Injection Guard taint."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("limit"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") }, { QStringLiteral("default"), 20 } } },
		},
		{ QStringLiteral("chatId") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("get_selected_messages"),
		QStringLiteral("Return currently selected messages in the active AyuGram chat with full speaker/forward/reply metadata, cached mediaPath, and tgLink (Secret Chats and 777000 are forbidden)."),
		{}));
	tools.push_back(MakeToolDef(
		QStringLiteral("get_chat_info"),
		QStringLiteral("Get metadata for a Telegram chat (Secret Chats and 777000 are forbidden)."),
		{ { QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } } },
		{ QStringLiteral("chatId") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("download_media"),
		QStringLiteral("Download/export a photo or file attachment from a Telegram message, awaiting completion up to 45s when uncached (Secret Chats and 777000 are forbidden). Optional savePath must be inside $HOME and outside sensitive directories."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("messageId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
			{ QStringLiteral("savePath"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
		},
		{ QStringLiteral("chatId"), QStringLiteral("messageId") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("stage_reply_draft"),
		QStringLiteral("Stage a strictly local unsent reply draft in a chat composer with zero Telegram cloud sync and optional local image attachment preview. Refuses to clobber non-empty existing drafts unless force=true."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("text"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("replyToMessageId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
			{ QStringLiteral("topicRootId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
			{ QStringLiteral("attachmentPath"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("force"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("boolean") }, { QStringLiteral("default"), false } } },
		},
		{ QStringLiteral("chatId"), QStringLiteral("text") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("create_draft"),
		QStringLiteral("Create a cloud-synced draft in a Telegram chat (escalates to ASK when Injection Guard is tainted)."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("text"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("replyToMessageId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
		},
		{ QStringLiteral("chatId"), QStringLiteral("text") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("send_message"),
		QStringLiteral("Request approval (ASK) to send a message to a Telegram chat."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("text"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("replyToMessageId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
		},
		{ QStringLiteral("chatId"), QStringLiteral("text") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("edit_message"),
		QStringLiteral("Request approval (ASK) to edit an existing message."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("messageId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
			{ QStringLiteral("text"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
		},
		{ QStringLiteral("chatId"), QStringLiteral("messageId"), QStringLiteral("text") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("delete_message"),
		QStringLiteral("Request approval (ASK) to delete a message."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("messageId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
			{ QStringLiteral("revoke"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("boolean") }, { QStringLiteral("default"), false } } },
		},
		{ QStringLiteral("chatId"), QStringLiteral("messageId") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("pin_message"),
		QStringLiteral("Request approval (ASK) to pin a message in a chat."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("messageId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") } } },
			{ QStringLiteral("silent"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("boolean") }, { QStringLiteral("default"), true } } },
		},
		{ QStringLiteral("chatId"), QStringLiteral("messageId") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("mute_chat"),
		QStringLiteral("Request approval (ASK) to mute or unmute a chat."),
		{
			{ QStringLiteral("chatId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
			{ QStringLiteral("mute"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("boolean") }, { QStringLiteral("default"), true } } },
			{ QStringLiteral("durationSecs"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("integer") }, { QStringLiteral("default"), 0 } } },
		},
		{ QStringLiteral("chatId") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("change_design"),
		QStringLiteral("Request approval (ASK) to hot-reload Obsidian Stealth design.json tokens."),
		{
			{ QStringLiteral("patch"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("object") } } },
			{ QStringLiteral("reason"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } },
		},
		{ QStringLiteral("patch") }));
	tools.push_back(MakeToolDef(
		QStringLiteral("undo_design"),
		QStringLiteral("Request approval (ASK) to revert the last design.json change."),
		{}));
	tools.push_back(MakeToolDef(
		QStringLiteral("get_policy"),
		QStringLiteral("Inspect current Telegram MCP Allow/Ask/Never policy and Injection Guard status."),
		{}));
	tools.push_back(MakeToolDef(
		QStringLiteral("get_approval_status"),
		QStringLiteral("Check the status of a previously created pending approval ticket."),
		{ { QStringLiteral("approvalId"), QJsonObject{ { QStringLiteral("type"), QStringLiteral("string") } } } },
		{ QStringLiteral("approvalId") }));
	return tools;
}

std::vector<QJsonObject> FrameDecoder::append(const QByteArray &bytes) {
	std::vector<QJsonObject> result;
	if (_failed) {
		return result;
	}
	_pending.append(bytes);
	while (true) {
		const auto end = _pending.indexOf('\n');
		if (end < 0) {
			break;
		}
		if (end > kMaxRpcFrameBytes) {
			_failed = true;
			_pending.clear();
			return {};
		}
		const auto line = _pending.left(end);
		_pending.remove(0, end + 1);
		if (line.trimmed().isEmpty()) {
			continue;
		}
		QJsonParseError err;
		const auto doc = QJsonDocument::fromJson(line, &err);
		if (err.error != QJsonParseError::NoError || !doc.isObject()) {
			_failed = true;
			_pending.clear();
			return {};
		}
		result.push_back(doc.object());
	}
	if (_pending.size() > kMaxRpcFrameBytes) {
		_failed = true;
		_pending.clear();
		return {};
	}
	return result;
}

bool FrameDecoder::failed() const {
	return _failed;
}

void FrameDecoder::reset() {
	_pending.clear();
	_failed = false;
}

} // namespace Ayu::Mcp
