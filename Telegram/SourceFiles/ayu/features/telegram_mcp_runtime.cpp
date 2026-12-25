#include "ayu/features/telegram_mcp_runtime.h"

#include "ayu/features/omp_protocol.h"
#include "ayu/features/telegram_mcp_design_adapter.h"
#include "ayu/features/tern_handoff_core.h"
#include "ayu/ui/obsidian_design.h"

#include "api/api_common.h"
#include "api/api_editing.h"
#include "apiwrap.h"
#include "data/data_changes.h"
#include "data/data_chat_participant_status.h"
#include "data/data_document.h"
#include "data/data_drafts.h"
#include "data/data_file_origin.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "data/data_types.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "data/notify/data_notify_settings.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/view/history_view_element.h"
#include "main/main_session.h"
#include "settings.h"
#include "ui/image/image.h"
#include "ui/widgets/fields/input_field.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QEventLoop>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonParseError>
#include <QtCore/QProcess>
#include <QtCore/QProcessEnvironment>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtCore/QTimer>
#include <QtCore/QUuid>
#include <QtGui/QImage>

#include <algorithm>
#include <memory>

namespace Ayu::Mcp {
namespace {

constexpr size_t kMaxAssistantHistory = 100;

[[nodiscard]] bool IsNeverPeer(const PeerData *peer) {
	if (!peer) {
		return true;
	}
	if (peer->isNotificationsUser()
		|| peer->id == PeerData::kServiceNotificationsId) {
		return true;
	}
	if (peer->isUser() && peerToUser(peer->id) == UserId(kTelegramServiceUserId)) {
		return true;
	}
	return false;
}

[[nodiscard]] QString ChatTypeForPeer(not_null<const PeerData*> peer) {
	if (peer->isSelf()) {
		return QStringLiteral("saved");
	}
	if (peer->isUser()) {
		return QStringLiteral("private");
	}
	if (peer->isChat()) {
		return QStringLiteral("group");
	}
	if (peer->isMegagroup()) {
		return QStringLiteral("supergroup");
	}
	if (peer->isChannel()) {
		return QStringLiteral("channel");
	}
	return QStringLiteral("unknown");
}

[[nodiscard]] QJsonObject SerializeChatRow(
		not_null<Main::Session*> session,
		not_null<History*> history) {
	const auto peer = history->peer;
	return {
		{ QStringLiteral("chatId"), QString::number(peer->id.value) },
		{ QStringLiteral("peerId"), static_cast<qint64>(peer->id.value) },
		{ QStringLiteral("userId"), peer->isUser()
			? static_cast<qint64>(peerToUser(peer->id).bare)
			: 0 },
		{ QStringLiteral("title"), peer->name() },
		{ QStringLiteral("username"), peer->username() },
		{ QStringLiteral("chatType"), ChatTypeForPeer(peer) },
		{ QStringLiteral("unreadCount"), history->unreadCount() },
		{ QStringLiteral("muted"), session->data().notifySettings().isMuted(peer) },
	};
}

[[nodiscard]] PeerData *ResolvePeer(
		not_null<Main::Session*> session,
		const QString &rawChatId) {
	const auto trimmed = rawChatId.trimmed();
	if (trimmed.isEmpty()) {
		return nullptr;
	}
	if (IsHardcodedNeverTarget(TargetContext{ .chatId = trimmed })) {
		return nullptr;
	}

	auto clean = trimmed;
	if (clean.startsWith(QLatin1Char('@'))) {
		const auto byName = session->data().peerByUsername(clean.mid(1));
		return (byName && !IsNeverPeer(byName)) ? byName : nullptr;
	}

	bool ok = false;
	const auto numeric = clean.toULongLong(&ok);
	if (ok) {
		if (numeric == static_cast<quint64>(kTelegramServiceUserId)) {
			return nullptr;
		}
		if (const auto direct = session->data().peerLoaded(PeerId(numeric))) {
			return IsNeverPeer(direct) ? nullptr : direct;
		}
		if (const auto asUser = session->data().peerLoaded(peerFromUser(numeric))) {
			return IsNeverPeer(asUser) ? nullptr : asUser;
		}
	}

	if (const auto byName = session->data().peerByUsername(clean)) {
		return IsNeverPeer(byName) ? nullptr : byName;
	}

	// Fallback: case-insensitive exact title match over loaded chats.
	for (const auto &row : session->data().chatsList()->indexed()->all()) {
		const auto history = row->history();
		if (!history || IsNeverPeer(history->peer)) {
			continue;
		}
		if (history->peer->name().compare(clean, Qt::CaseInsensitive) == 0) {
			return history->peer;
		}
	}
	return nullptr;
}

[[nodiscard]] qint64 ParseMsgIdParam(const QJsonObject &params) {
	for (const auto &key : { QStringLiteral("messageId"), QStringLiteral("message_id") }) {
		const auto val = params.value(key);
		if (val.isDouble()) {
			return static_cast<qint64>(val.toDouble());
		}
		if (val.isString()) {
			bool ok = false;
			const auto parsed = val.toString().trimmed().toLongLong(&ok);
			if (ok) {
				return parsed;
			}
		}
	}
	return 0;
}

[[nodiscard]] qint64 ParseReplyMsgIdParam(const QJsonObject &params) {
	for (const auto &key : {
			QStringLiteral("replyToMessageId"),
			QStringLiteral("replyToMsgId"),
			QStringLiteral("reply_to_msg_id"),
			QStringLiteral("reply_to_message_id"),
		}) {
		const auto val = params.value(key);
		if (val.isDouble()) {
			return static_cast<qint64>(val.toDouble());
		}
		if (val.isString()) {
			bool ok = false;
			const auto parsed = val.toString().trimmed().toLongLong(&ok);
			if (ok) {
				return parsed;
			}
		}
	}
	return 0;
}

[[nodiscard]] qint64 ParseTopicRootIdParam(const QJsonObject &params) {
	for (const auto &key : { QStringLiteral("topicRootId"), QStringLiteral("topic_root_id") }) {
		const auto val = params.value(key);
		if (val.isDouble()) {
			return static_cast<qint64>(val.toDouble());
		}
		if (val.isString()) {
			bool ok = false;
			const auto parsed = val.toString().trimmed().toLongLong(&ok);
			if (ok) {
				return parsed;
			}
		}
	}
	return 0;
}

[[nodiscard]] QString ResolveForwardedFromName(not_null<HistoryItem*> item) {
	const auto forwarded = item->Get<HistoryMessageForwarded>();
	if (!forwarded) {
		return {};
	}
	if (forwarded->originalSender) {
		auto name = forwarded->originalSender->name();
		if (!forwarded->originalPostAuthor.isEmpty()
			&& forwarded->originalPostAuthor != name) {
			name += QStringLiteral(" (%1)").arg(forwarded->originalPostAuthor);
		}
		return name;
	}
	if (forwarded->originalHiddenSenderInfo
		&& !forwarded->originalHiddenSenderInfo->name.isEmpty()) {
		return forwarded->originalHiddenSenderInfo->name;
	}
	if (!forwarded->originalPostAuthor.isEmpty()) {
		return forwarded->originalPostAuthor;
	}
	return {};
}

[[nodiscard]] QString BuildMessageTgLink(
		not_null<PeerData*> peer,
		qint64 msgId,
		qint64 topicRootId) {
	const bool isChannel = peer->isChannel();
	const bool isUser = peer->isUser();
	return Ayu::TernHandoff::BuildTgDeepLink(
		isChannel,
		isChannel ? peerToChannel(peer->id).bare : 0,
		isUser,
		isUser ? peerToUser(peer->id).bare : 0,
		peer->isChat() ? peerToChat(peer->id).bare : 0,
		peer->username(),
		msgId,
		topicRootId);
}

[[nodiscard]] QString ResolveCachedMediaPathForSelected(
		not_null<PeerData*> peer,
		not_null<HistoryItem*> item) {
	if (!item->allowsForward()) {
		return {};
	}
	const auto media = item->media();
	if (!media) {
		return {};
	}
	if (const auto photo = media->photo()) {
		const auto view = photo->createMediaView();
		QByteArray rawBytes = view->imageBytes(Data::PhotoSize::Large);
		QImage image;
		if (!rawBytes.isEmpty()) {
			image = QImage::fromData(rawBytes);
		} else if (const auto *largeImg = view->image(Data::PhotoSize::Large)) {
			image = largeImg->original();
		}
		if (image.isNull()) {
			return {};
		}
		const auto mediaDir = DefaultMediaExportDir();
		QDir().mkpath(mediaDir);
		QFile::setPermissions(
			mediaDir,
			QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
		const bool isPng = rawBytes.startsWith(QByteArray("\x89PNG", 4));
		const auto destPath = QDir(mediaDir).filePath(
			QStringLiteral("telegram_%1_%2.%3")
				.arg(peer->id.value)
				.arg(item->id.bare)
				.arg(isPng ? QStringLiteral("png") : QStringLiteral("jpg")));
		if (QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0) {
			return destPath;
		}
		QSaveFile out(destPath);
		if (!out.open(QIODevice::WriteOnly)) {
			return {};
		}
		bool saved = false;
		if (!rawBytes.isEmpty()
			&& (rawBytes.startsWith(QByteArray("\xFF\xD8\xFF", 3)) || isPng)) {
			saved = (out.write(rawBytes) == rawBytes.size());
		} else {
			saved = image.save(&out, "JPEG", 92);
		}
		if (!saved || !out.commit()) {
			out.cancelWriting();
			return {};
		}
		return destPath;
	}
	if (const auto doc = media->document()) {
		if (doc->forbidsFileSave()) {
			return {};
		}
		const auto cachedPath = doc->filepath(true);
		if (!cachedPath.isEmpty() && QFileInfo::exists(cachedPath)) {
			return cachedPath;
		}
	}
	return {};
}

struct LiveRuntimeHooks {
	std::function<SelectedMessagesSnapshot()> getSelected;
	std::function<QString(quint64 peerId, qint64 topicRootId)> getActiveComposerText;
	std::function<void(quint64 peerId, qint64 topicRootId, std::optional<StagedDraftAttachment> attachment)> onDraftStaged;
};

[[nodiscard]] QString ResolveOmpBridgeScript() {
	const auto candidates = QStringList{
		QCoreApplication::applicationDirPath() + QStringLiteral("/omp-bridge/bridge.py"),
		QDir::homePath() + QStringLiteral("/.local/opt/ayugram-obsidian-stealth-7.2.9/omp-bridge/bridge.py"),
		QDir::homePath() + QStringLiteral("/.local/opt/ayugram-frame02-b2-fx-vim-7.2.9/omp-bridge/bridge.py"),
	};
	for (const auto &candidate : candidates) {
		if (QFileInfo::exists(candidate)) {
			return candidate;
		}
	}
	return {};
}

class LiveSessionBackend final : public TelegramMcpBackend {
public:
	explicit LiveSessionBackend(Main::Session *session, LiveRuntimeHooks hooks = {})
	: _session(session)
	, _hooks(std::move(hooks)) {
	}

	void detach() {
		*_alive = false;
		_session = nullptr;
	}

	qint64 selfUserId() const override {
		if (!_session) {
			return 0;
		}
		return static_cast<qint64>(_session->userPeerId().value);
	}

	QString chatTitle(const QString &chatId) const override {
		if (!_session) {
			return {};
		}
		if (const auto peer = ResolvePeer(_session, chatId)) {
			return peer->name();
		}
		return {};
	}

	BackendCallResult listChats(int limit) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		QJsonArray chats;
		for (const auto &row : _session->data().chatsList()->indexed()->all()) {
			if (chats.size() >= limit) {
				break;
			}
			const auto history = row->history();
			if (!history || IsNeverPeer(history->peer)) {
				continue;
			}
			chats.push_back(SerializeChatRow(_session, history));
		}
		return BackendCallResult::Ok({
			{ QStringLiteral("chats"), chats },
		});
	}

	BackendCallResult listUnread(int limit) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		QJsonArray chats;
		for (const auto &row : _session->data().chatsList()->indexed()->all()) {
			if (chats.size() >= limit) {
				break;
			}
			const auto history = row->history();
			if (!history || IsNeverPeer(history->peer) || history->unreadCount() <= 0) {
				continue;
			}
			chats.push_back(SerializeChatRow(_session, history));
		}
		return BackendCallResult::Ok({
			{ QStringLiteral("chats"), chats },
		});
	}

	BackendCallResult searchChats(const QString &query, int limit) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto needle = query.trimmed();
		QJsonArray chats;
		for (const auto &row : _session->data().chatsList()->indexed()->all()) {
			if (chats.size() >= limit) {
				break;
			}
			const auto history = row->history();
			if (!history || IsNeverPeer(history->peer)) {
				continue;
			}
			const auto peer = history->peer;
			if (!needle.isEmpty()
				&& !peer->name().contains(needle, Qt::CaseInsensitive)
				&& !peer->username().contains(needle, Qt::CaseInsensitive)) {
				continue;
			}
			chats.push_back(SerializeChatRow(_session, history));
		}
		return BackendCallResult::Ok({
			{ QStringLiteral("chats"), chats },
		});
	}

	BackendCallResult readMessages(const QString &chatId, int limit) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		if (IsHardcodedNeverTarget(TargetContext{ .chatId = chatId })) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found or inaccessible: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (777000)"));
		}

		const auto history = _session->data().historyLoaded(peer);
		QJsonArray messages;
		if (history) {
			for (auto bIt = history->blocks.rbegin();
				bIt != history->blocks.rend() && messages.size() < limit;
				++bIt) {
				const auto &block = *bIt;
				for (auto mIt = block->messages.rbegin();
					mIt != block->messages.rend() && messages.size() < limit;
					++mIt) {
					const auto item = (*mIt)->data();
					const auto from = item->from();
					if (IsNeverPeer(from)) {
						continue;
					}
					const auto origSender = item->originalSender();
					if (origSender && IsNeverPeer(origSender)) {
						continue;
					}
					const auto forwardedFromName = ResolveForwardedFromName(item);
					const bool isForwarded = (item->Get<HistoryMessageForwarded>() != nullptr);
					const auto topicRootId = static_cast<qint64>(item->topicRootId().bare);
					const auto rawReplyId = item->replyToId();
					const auto replyToMessageId = (rawReplyId && rawReplyId != item->topicRootId())
						? static_cast<qint64>(rawReplyId.bare)
						: 0;
					const auto msgIdVal = static_cast<qint64>(item->id.bare);
					QString mediaType = QStringLiteral("none");
					QString fileName;
					bool hasMedia = false;
					if (const auto media = item->media()) {
						if (media->photo()) {
							hasMedia = true;
							mediaType = QStringLiteral("photo");
						} else if (const auto doc = media->document()) {
							hasMedia = true;
							fileName = doc->filename();
							if (doc->sticker()) {
								mediaType = QStringLiteral("sticker");
							} else if (doc->isVideoFile() || doc->isAnimation()) {
								mediaType = QStringLiteral("video");
							} else {
								mediaType = QStringLiteral("document");
							}
						}
					}
					QJsonObject row{
						{ QStringLiteral("id"), msgIdVal },
						{ QStringLiteral("messageId"), msgIdVal },
						{ QStringLiteral("authorId"), static_cast<qint64>(from->id.value) },
						{ QStringLiteral("author"), from->name() },
						{ QStringLiteral("senderName"), from->name() },
						{ QStringLiteral("fromSelf"), item->out() },
						{ QStringLiteral("text"), item->originalText().text },
						{ QStringLiteral("date"), static_cast<qint64>(item->date()) },
						{ QStringLiteral("hasMedia"), hasMedia },
						{ QStringLiteral("mediaType"), mediaType },
						{ QStringLiteral("forwarded"), isForwarded },
						{ QStringLiteral("forwardedFromId"), origSender
							? static_cast<qint64>(origSender->id.value)
							: 0 },
						{ QStringLiteral("forwardedFromName"), forwardedFromName },
						{ QStringLiteral("replyToMessageId"), replyToMessageId },
						{ QStringLiteral("topicRootId"), topicRootId },
						{ QStringLiteral("tgLink"), BuildMessageTgLink(peer, msgIdVal, topicRootId) },
					};
					if (!fileName.isEmpty()) {
						row.insert(QStringLiteral("fileName"), fileName);
					}
					messages.push_back(row);
				}
			}
		}

		return BackendCallResult::Ok({
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("peerId"), static_cast<qint64>(peer->id.value) },
			{ QStringLiteral("title"), peer->name() },
			{ QStringLiteral("chatType"), ChatTypeForPeer(peer) },
			{ QStringLiteral("messages"), messages },
		});
	}

	BackendCallResult getSelectedMessages() override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		if (!_hooks.getSelected) {
			return BackendCallResult::Ok({
				{ QStringLiteral("chatId"), QString() },
				{ QStringLiteral("peerTitle"), QString() },
				{ QStringLiteral("messages"), QJsonArray() },
			});
		}
		const auto snap = _hooks.getSelected();
		if (snap.peerId == 0) {
			return BackendCallResult::Ok({
				{ QStringLiteral("chatId"), QString() },
				{ QStringLiteral("peerTitle"), QString() },
				{ QStringLiteral("messages"), QJsonArray() },
			});
		}
		const auto peer = _session->data().peerLoaded(PeerId(snap.peerId));
		if (!peer) {
			return BackendCallResult::Ok({
				{ QStringLiteral("chatId"), QString() },
				{ QStringLiteral("peerTitle"), QString() },
				{ QStringLiteral("messages"), QJsonArray() },
			});
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (777000)"));
		}

		std::vector<not_null<HistoryItem*>> items;
		items.reserve(snap.msgIds.size());
		for (const auto rawMsgId : snap.msgIds) {
			if (const auto item = _session->data().message(FullMsgId(peer->id, MsgId(rawMsgId)))) {
				items.push_back(item);
			}
		}
		std::sort(items.begin(), items.end(), [](not_null<HistoryItem*> a, not_null<HistoryItem*> b) {
			return a->id < b->id;
		});

		QJsonArray messages;
		for (const auto item : items) {
			const auto from = item->from();
			if (IsNeverPeer(from)) {
				continue;
			}
			const auto origSender = item->originalSender();
			if (origSender && IsNeverPeer(origSender)) {
				continue;
			}
			const auto msgIdVal = static_cast<qint64>(item->id.bare);
			const auto topicRootId = static_cast<qint64>(item->topicRootId().bare);
			const auto rawReplyId = item->replyToId();
			const auto replyToMessageId = (rawReplyId && rawReplyId != item->topicRootId())
				? static_cast<qint64>(rawReplyId.bare)
				: 0;
			const auto forwardedFromName = ResolveForwardedFromName(item);
			const bool isForwarded = (item->Get<HistoryMessageForwarded>() != nullptr);
			const auto tgLink = BuildMessageTgLink(peer, msgIdVal, topicRootId);

			QString mediaType = QStringLiteral("none");
			QString fileName;
			bool hasMedia = false;
			if (const auto media = item->media()) {
				if (media->photo()) {
					hasMedia = true;
					mediaType = QStringLiteral("photo");
				} else if (const auto doc = media->document()) {
					hasMedia = true;
					fileName = doc->filename();
					if (doc->sticker()) {
						mediaType = QStringLiteral("sticker");
					} else if (doc->isVideoFile() || doc->isAnimation()) {
						mediaType = QStringLiteral("video");
					} else {
						mediaType = QStringLiteral("document");
					}
				}
			}
			const auto mediaPath = hasMedia
				? ResolveCachedMediaPathForSelected(peer, item)
				: QString();

			QJsonObject row{
				{ QStringLiteral("id"), msgIdVal },
				{ QStringLiteral("msgId"), msgIdVal },
				{ QStringLiteral("messageId"), msgIdVal },
				{ QStringLiteral("chatId"), QString::number(peer->id.value) },
				{ QStringLiteral("peerTitle"), peer->name() },
				{ QStringLiteral("authorId"), static_cast<qint64>(from->id.value) },
				{ QStringLiteral("author"), from->name() },
				{ QStringLiteral("senderName"), from->name() },
				{ QStringLiteral("fromSelf"), item->out() },
				{ QStringLiteral("forwarded"), isForwarded },
				{ QStringLiteral("forwardedFromId"), origSender
					? static_cast<qint64>(origSender->id.value)
					: 0 },
				{ QStringLiteral("forwardedFromName"), forwardedFromName },
				{ QStringLiteral("replyToMessageId"), replyToMessageId },
				{ QStringLiteral("topicRootId"), topicRootId },
				{ QStringLiteral("text"), item->originalText().text },
				{ QStringLiteral("date"), static_cast<qint64>(item->date()) },
				{ QStringLiteral("hasMedia"), hasMedia },
				{ QStringLiteral("mediaType"), mediaType },
				{ QStringLiteral("mediaPath"), mediaPath },
				{ QStringLiteral("tgLink"), tgLink },
			};
			if (!fileName.isEmpty()) {
				row.insert(QStringLiteral("fileName"), fileName);
			}
			messages.push_back(row);
		}

		return BackendCallResult::Ok({
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("peerId"), static_cast<qint64>(peer->id.value) },
			{ QStringLiteral("peerTitle"), peer->name() },
			{ QStringLiteral("title"), peer->name() },
			{ QStringLiteral("chatType"), ChatTypeForPeer(peer) },
			{ QStringLiteral("topicRootId"), snap.topicRootId },
			{ QStringLiteral("count"), static_cast<int>(messages.size()) },
			{ QStringLiteral("messages"), messages },
		});
	}

	BackendCallResult getChatInfo(const QString &chatId) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		if (IsHardcodedNeverTarget(TargetContext{ .chatId = chatId })) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (777000)"));
		}
		const auto history = _session->data().history(peer);
		return BackendCallResult::Ok(SerializeChatRow(_session, history));
	}

	BackendCallResult downloadMedia(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto msgId = ParseMsgIdParam(params);
		if (msgId <= 0) {
			return BackendCallResult::Fail(QStringLiteral("messageId is required"));
		}
		if (IsHardcodedNeverTarget(TargetContext{ .chatId = chatId })) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (777000)"));
		}
		const auto item = _session->data().message(FullMsgId(peer->id, MsgId(msgId)));
		if (!item) {
			return BackendCallResult::Fail(QStringLiteral("Message #%1 not loaded in session").arg(msgId));
		}
		if (IsNeverPeer(item->from())
			|| (item->originalSender() && IsNeverPeer(item->originalSender()))) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (777000)"));
		}
		if (!item->allowsForward()) {
			return BackendCallResult::Fail(QStringLiteral("Message media is protected from export"));
		}
		const auto media = item->media();
		if (!media) {
			return BackendCallResult::Fail(QStringLiteral("Message #%1 has no media attachment").arg(msgId));
		}

		const auto buildDestPath = [&](const QString &defaultFileName) -> std::pair<QString, QString> {
			auto rawDest = params.value(QStringLiteral("savePath")).toString().trimmed();
			QString targetPath;
			if (rawDest.isEmpty()) {
				const auto mediaDir = DefaultMediaExportDir();
				QDir().mkpath(mediaDir);
				QFile::setPermissions(
					mediaDir,
					QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
				targetPath = QDir(mediaDir).filePath(defaultFileName);
			} else {
				const auto info = QFileInfo(rawDest);
				if ((info.exists() && info.isDir()) || rawDest.endsWith(QLatin1Char('/'))) {
					targetPath = QDir(rawDest).filePath(defaultFileName);
				} else {
					targetPath = rawDest;
				}
			}
			QString validated;
			QString err;
			if (!ValidateSafeMediaSavePath(targetPath, &validated, &err)) {
				return { QString(), err };
			}
			const auto parentDir = QFileInfo(validated).absolutePath();
			if (!QDir().mkpath(parentDir)) {
				return { QString(), QStringLiteral("Failed to create target directory: %1").arg(parentDir) };
			}
			return { validated, QString() };
		};

		const int waitTimeoutMs = std::clamp(
			params.value(QStringLiteral("timeoutMs")).toInt(45000),
			1000,
			45000);
		const auto fullId = item->fullId();
		const auto peerIdVal = peer->id.value;
		const auto alive = _alive;

		if (const auto photo = media->photo()) {
			const auto view = photo->createMediaView();
			auto hasFullPhoto = [&] {
				return !view->imageBytes(Data::PhotoSize::Large).isEmpty()
					|| view->image(Data::PhotoSize::Large) != nullptr;
			};
			if (!hasFullPhoto() && !photo->failed(Data::PhotoSize::Large)) {
				view->wanted(Data::PhotoSize::Large, Data::FileOrigin(fullId));
				QEventLoop loop;
				QTimer timeoutTimer;
				timeoutTimer.setSingleShot(true);
				QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);

				QTimer pollTimer;
				pollTimer.setInterval(250);
				const auto checkDone = [&] {
					if (!*alive || !_session || hasFullPhoto() || view->owner()->failed(Data::PhotoSize::Large)) {
						loop.quit();
					}
				};
				QObject::connect(&pollTimer, &QTimer::timeout, &loop, checkDone);

				rpl::lifetime waitLifetime;
				_session->downloaderTaskFinished(
				) | rpl::on_next(checkDone, waitLifetime);

				timeoutTimer.start(waitTimeoutMs);
				pollTimer.start();
				if (!hasFullPhoto() && !view->owner()->failed(Data::PhotoSize::Large)) {
					loop.exec();
				}
				pollTimer.stop();
				timeoutTimer.stop();
				if (!*alive || !_session) {
					return BackendCallResult::Fail(QStringLiteral("Telegram session detached during download_media"));
				}
			}

			QByteArray rawBytes = view->imageBytes(Data::PhotoSize::Large);
			QImage image;
			if (!rawBytes.isEmpty()) {
				image = QImage::fromData(rawBytes);
			}
			if (image.isNull()) {
				for (const auto sz : { Data::PhotoSize::Large, Data::PhotoSize::Thumbnail, Data::PhotoSize::Small }) {
					if (const auto *img = view->image(sz)) {
						image = img->original();
						if (!image.isNull()) {
							break;
						}
					}
				}
			}
			if (image.isNull()) {
				return BackendCallResult::Fail(
					QStringLiteral("Timed out waiting %1ms for photo download in AyuGram").arg(waitTimeoutMs));
			}
			const auto defaultName = QStringLiteral("telegram_%1_%2.jpg")
				.arg(peerIdVal)
				.arg(msgId);
			const auto [destPath, pathErr] = buildDestPath(defaultName);
			if (!pathErr.isEmpty()) {
				return BackendCallResult::Fail(pathErr);
			}
			const auto ext = QFileInfo(destPath).suffix().toLower();
			const bool wantPng = (ext == QStringLiteral("png"));
			const bool wantWebp = (ext == QStringLiteral("webp"));
			QSaveFile out(destPath);
			if (!out.open(QIODevice::WriteOnly)) {
				return BackendCallResult::Fail(QStringLiteral("Failed to open destination for writing: %1").arg(destPath));
			}
			bool saved = false;
			if (!wantPng && !wantWebp && !rawBytes.isEmpty()
				&& rawBytes.startsWith(QByteArray("\xFF\xD8\xFF", 3))) {
				saved = (out.write(rawBytes) == rawBytes.size());
			} else {
				const char *fmt = wantPng ? "PNG" : (wantWebp ? "WEBP" : "JPEG");
				saved = image.save(&out, fmt, wantPng ? -1 : 92);
			}
			if (!saved || !out.commit()) {
				out.cancelWriting();
				return BackendCallResult::Fail(QStringLiteral("Failed to save photo to %1").arg(destPath));
			}
			const auto fileSize = QFileInfo(destPath).size();
			return BackendCallResult::Ok({
				{ QStringLiteral("ok"), true },
				{ QStringLiteral("chatId"), QString::number(peerIdVal) },
				{ QStringLiteral("messageId"), msgId },
				{ QStringLiteral("path"), destPath },
				{ QStringLiteral("mediaType"), QStringLiteral("photo") },
				{ QStringLiteral("width"), image.width() },
				{ QStringLiteral("height"), image.height() },
				{ QStringLiteral("bytes"), static_cast<qint64>(fileSize) },
			});
		}

		if (const auto doc = media->document()) {
			if (doc->forbidsFileSave()) {
				return BackendCallResult::Fail(QStringLiteral("Document forbids saving"));
			}
			const auto mType = doc->sticker()
				? QStringLiteral("sticker")
				: ((doc->isVideoFile() || doc->isAnimation())
					? QStringLiteral("video")
					: QStringLiteral("document"));
			auto baseName = QFileInfo(doc->filename()).fileName().trimmed();
			if (baseName.isEmpty()) {
				baseName = QStringLiteral("telegram_%1_%2.bin").arg(peerIdVal).arg(msgId);
			}
			const auto expectedSize = doc->size;
			const auto [destPath, pathErr] = buildDestPath(baseName);
			if (!pathErr.isEmpty()) {
				return BackendCallResult::Fail(pathErr);
			}
			const auto cachedPath = doc->filepath(true);
			if (!cachedPath.isEmpty() && QFileInfo::exists(cachedPath)) {
				if (QFileInfo(cachedPath).canonicalFilePath() != QFileInfo(destPath).canonicalFilePath()) {
					if (QFile::exists(destPath)) {
						QFile::remove(destPath);
					}
					if (!QFile::copy(cachedPath, destPath)) {
						return BackendCallResult::Fail(QStringLiteral("Failed to copy cached document to %1").arg(destPath));
					}
				}
				return BackendCallResult::Ok({
					{ QStringLiteral("ok"), true },
					{ QStringLiteral("chatId"), QString::number(peerIdVal) },
					{ QStringLiteral("messageId"), msgId },
					{ QStringLiteral("path"), destPath },
					{ QStringLiteral("mediaType"), mType },
					{ QStringLiteral("fileName"), baseName },
					{ QStringLiteral("bytes"), static_cast<qint64>(QFileInfo(destPath).size()) },
				});
			}

			doc->save(Data::FileOrigin(fullId), destPath);
			auto docReady = [&] {
				const QFileInfo fi(destPath);
				if (!fi.exists()) {
					return false;
				}
				if (expectedSize > 0 && fi.size() < expectedSize) {
					return false;
				}
				if (_session) {
					if (const auto curItem = _session->data().message(fullId)) {
						if (const auto curMedia = curItem->media()) {
							if (const auto curDoc = curMedia->document(); curDoc && curDoc->loading()) {
								return false;
							}
						}
					}
				}
				return true;
			};
			auto docAborted = [&] {
				if (!*alive || !_session) return true;
				if (const auto curItem = _session->data().message(fullId)) {
					if (const auto curMedia = curItem->media()) {
						if (const auto curDoc = curMedia->document()) {
							return curDoc->cancelled();
						}
					}
				}
				return false;
			};

			if (!docReady() && !docAborted()) {
				QEventLoop loop;
				QTimer timeoutTimer;
				timeoutTimer.setSingleShot(true);
				QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);

				QTimer pollTimer;
				pollTimer.setInterval(250);
				const auto checkDone = [&] {
					if (docReady() || docAborted()) {
						loop.quit();
					}
				};
				QObject::connect(&pollTimer, &QTimer::timeout, &loop, checkDone);

				rpl::lifetime waitLifetime;
				_session->downloaderTaskFinished(
				) | rpl::on_next(checkDone, waitLifetime);

				timeoutTimer.start(waitTimeoutMs);
				pollTimer.start();
				if (!docReady() && !docAborted()) {
					loop.exec();
				}
				pollTimer.stop();
				timeoutTimer.stop();
				if (!*alive || !_session) {
					return BackendCallResult::Fail(QStringLiteral("Telegram session detached during download_media"));
				}
			}

			if (docReady()) {
				return BackendCallResult::Ok({
					{ QStringLiteral("ok"), true },
					{ QStringLiteral("chatId"), QString::number(peerIdVal) },
					{ QStringLiteral("messageId"), msgId },
					{ QStringLiteral("path"), destPath },
					{ QStringLiteral("mediaType"), mType },
					{ QStringLiteral("fileName"), baseName },
					{ QStringLiteral("bytes"), static_cast<qint64>(QFileInfo(destPath).size()) },
				});
			}
			return BackendCallResult::Fail(
				QStringLiteral("Timed out waiting %1ms for document download to %2").arg(waitTimeoutMs).arg(destPath));
		}

		return BackendCallResult::Fail(QStringLiteral("Message #%1 has unsupported media type").arg(msgId));
	}

	BackendCallResult stageReplyDraft(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto text = params.value(QStringLiteral("text")).toString();
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto topicRootIdVal = ParseTopicRootIdParam(params);
		const auto topicRootId = topicRootIdVal > 0 ? MsgId(topicRootIdVal) : MsgId();
		const auto replyMsgId = ParseReplyMsgIdParam(params);
		const bool force = params.value(QStringLiteral("force")).toBool(false);
		const auto attachmentPath = params.value(QStringLiteral("attachmentPath")).toString().trimmed();

		const auto history = _session->data().history(peer);

		// Non-clobber guard: refuse to overwrite an existing non-empty user draft
		// (checking both persisted localDraft and live active composer field)
		// unless force: true is explicitly passed.
		if (!force) {
			const auto *existingDraft = history->localDraft(topicRootId, PeerId());
			if (existingDraft && !existingDraft->textWithTags.text.trimmed().isEmpty()) {
				return BackendCallResult::Fail(QStringLiteral("existing_draft_present"));
			}
			if (_hooks.getActiveComposerText) {
				const auto liveText = _hooks.getActiveComposerText(peer->id.value, topicRootId.bare);
				if (!liveText.trimmed().isEmpty()) {
					return BackendCallResult::Fail(QStringLiteral("existing_draft_present"));
				}
			}
		}

		std::optional<StagedDraftAttachment> stagedAttachment;
		if (!attachmentPath.isEmpty()) {
			QString resolvedPath;
			QString pathErr;
			if (!ValidateSafeStagingAttachmentPath(attachmentPath, &resolvedPath, &pathErr)) {
				return BackendCallResult::Fail(pathErr);
			}
			const QFileInfo fi(resolvedPath);
			stagedAttachment = StagedDraftAttachment{
				.peerId = peer->id.value,
				.topicRootId = topicRootId.bare,
				.filePath = resolvedPath,
				.fileName = fi.fileName(),
				.bytes = fi.size(),
			};
		}

		auto reply = FullReplyTo{
			.topicRootId = topicRootId,
		};
		if (replyMsgId > 0) {
			reply.messageId = FullMsgId(peer->id, MsgId(replyMsgId));
		}
		const auto cursor = MessageCursor(
			int(text.size()),
			int(text.size()),
			Ui::kQFixedMax);

		// Strictly local unsent draft ONLY — NEVER calls saveDraftToCloudDelayed!
		history->setLocalDraft(std::make_unique<Data::Draft>(
			TextWithTags{ text, {} },
			reply,
			SuggestOptions(),
			cursor,
			Data::WebPageDraft()));
		history->clearLocalEditDraft(topicRootId, PeerId());

		if (_hooks.onDraftStaged) {
			_hooks.onDraftStaged(peer->id.value, topicRootId.bare, stagedAttachment);
		}

		QJsonObject result{
			{ QStringLiteral("staged"), true },
			{ QStringLiteral("localOnly"), true },
			{ QStringLiteral("cloudSynced"), false },
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("chatTitle"), peer->name() },
			{ QStringLiteral("replyToMessageId"), replyMsgId },
			{ QStringLiteral("topicRootId"), topicRootIdVal },
			{ QStringLiteral("attachmentStaged"), stagedAttachment.has_value() },
		};
		if (stagedAttachment.has_value()) {
			result.insert(QStringLiteral("attachmentPath"), stagedAttachment->filePath);
			result.insert(QStringLiteral("attachmentName"), stagedAttachment->fileName);
		}
		return BackendCallResult::Ok(std::move(result));
	}

	BackendCallResult createDraft(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto text = params.value(QStringLiteral("text")).toString();
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto history = _session->data().history(peer);
		auto reply = FullReplyTo();
		const auto replyMsgId = params.value(QStringLiteral("replyToMessageId")).toInteger(0);
		if (replyMsgId > 0) {
			reply.messageId = FullMsgId(peer->id, MsgId(replyMsgId));
		}
		const auto cursor = MessageCursor(
			int(text.size()),
			int(text.size()),
			Ui::kQFixedMax);
		history->setLocalDraft(std::make_unique<Data::Draft>(
			TextWithTags{ text, {} },
			reply,
			SuggestOptions(),
			cursor,
			Data::WebPageDraft()));
		history->clearLocalEditDraft(MsgId(), PeerId());
		_session->changes().entryUpdated(
			history,
			Data::EntryUpdate::Flag::LocalDraftSet);
		_session->api().saveDraftToCloudDelayed(history);
		return BackendCallResult::Ok({
			{ QStringLiteral("draftSaved"), true },
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("chatTitle"), peer->name() },
		});
	}

	BackendCallResult sendMessage(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto text = params.value(QStringLiteral("text")).toString();
		if (text.trimmed().isEmpty()) {
			return BackendCallResult::Fail(QStringLiteral("Message text cannot be empty"));
		}
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		if (!Data::CanSendTexts(peer)) {
			return BackendCallResult::Fail(QStringLiteral("Cannot send text messages to this chat"));
		}
		const auto history = _session->data().history(peer);
		auto action = Api::SendAction(history);
		action.clearDraft = false;
		const auto replyMsgId = params.value(QStringLiteral("replyToMessageId")).toInteger(0);
		if (replyMsgId > 0) {
			action.replyTo.messageId = FullMsgId(peer->id, MsgId(replyMsgId));
		}
		auto message = Api::MessageToSend(action);
		message.textWithTags.text = text;
		const auto localId = _session->data().nextLocalMessageId();
		_session->api().sendMessage(std::move(message), localId);
		return BackendCallResult::Ok({
			{ QStringLiteral("sent"), true },
			{ QStringLiteral("localMessageId"), static_cast<qint64>(localId.bare) },
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("chatTitle"), peer->name() },
		});
	}

	BackendCallResult editMessage(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto msgId = ParseMsgIdParam(params);
		const auto text = params.value(QStringLiteral("text")).toString();
		if (msgId <= 0 || text.trimmed().isEmpty()) {
			return BackendCallResult::Fail(QStringLiteral("messageId and non-empty text are required"));
		}
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto item = _session->data().message(FullMsgId(peer->id, MsgId(msgId)));
		if (!item) {
			return BackendCallResult::Fail(QStringLiteral("Message #%1 not loaded in session").arg(msgId));
		}
		Api::EditTextMessage(
			item,
			TextWithEntities{ text },
			Data::WebPageDraft{ .removed = true },
			{},
			[](mtpRequestId) {},
			[](const QString &, mtpRequestId) {},
			false);
		return BackendCallResult::Ok({
			{ QStringLiteral("edited"), true },
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("messageId"), msgId },
		});
	}

	BackendCallResult deleteMessage(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto msgId = ParseMsgIdParam(params);
		if (msgId <= 0) {
			return BackendCallResult::Fail(QStringLiteral("messageId is required"));
		}
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto revoke = params.value(QStringLiteral("revoke")).toBool(false);
		_session->data().histories().deleteMessages(
			MessageIdsList{ FullMsgId(peer->id, MsgId(msgId)) },
			revoke);
		return BackendCallResult::Ok({
			{ QStringLiteral("deleted"), true },
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("messageId"), msgId },
			{ QStringLiteral("revoke"), revoke },
		});
	}

	BackendCallResult pinMessage(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto msgId = ParseMsgIdParam(params);
		if (msgId <= 0) {
			return BackendCallResult::Fail(QStringLiteral("messageId is required"));
		}
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		auto flags = MTPmessages_UpdatePinnedMessage::Flags(0);
		if (params.value(QStringLiteral("silent")).toBool(true)) {
			flags |= MTPmessages_UpdatePinnedMessage::Flag::f_silent;
		}
		const auto session = _session;
		session->api().request(MTPmessages_UpdatePinnedMessage(
			MTP_flags(flags),
			peer->input(),
			MTP_int(msgId)
		)).done([session](const MTPUpdates &result) {
			session->api().applyUpdates(result);
		}).send();
		return BackendCallResult::Ok({
			{ QStringLiteral("pinned"), true },
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("messageId"), msgId },
		});
	}

	BackendCallResult muteChat(const QJsonObject &params) override {
		if (!_session) {
			return BackendCallResult::Fail(QStringLiteral("No active Telegram session"));
		}
		const auto chatId = ExtractTargetContext(params).chatId;
		const auto peer = ResolvePeer(_session, chatId);
		if (!peer) {
			return BackendCallResult::Fail(QStringLiteral("Chat not found: %1").arg(chatId));
		}
		if (IsNeverPeer(peer)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy"));
		}
		const auto mute = params.value(QStringLiteral("mute")).toBool(true);
		const auto duration = params.value(QStringLiteral("durationSecs")).toInt(0);
		Data::MuteValue val;
		if (!mute) {
			val.unmute = true;
		} else if (duration > 0) {
			val.period = duration;
		} else {
			val.forever = true;
		}
		_session->data().notifySettings().update(peer, val);
		return BackendCallResult::Ok({
			{ QStringLiteral("muted"), mute },
			{ QStringLiteral("chatId"), QString::number(peer->id.value) },
			{ QStringLiteral("durationSecs"), duration },
		});
	}

private:
	Main::Session *_session = nullptr;
	LiveRuntimeHooks _hooks;
	std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
};

} // namespace

namespace {

[[nodiscard]] QString FormatTokensCompact(qint64 tokens) {
	if (tokens >= 1000000) {
		return QStringLiteral("%1M").arg(QString::number(double(tokens) / 1000000.0, 'f', 1));
	}
	if (tokens >= 1000) {
		return QStringLiteral("%1K").arg(qRound64(double(tokens) / 1000.0));
	}
	return QString::number(tokens);
}

[[nodiscard]] QString AutoTitleFromPrompt(const QString &prompt) {
	auto compact = prompt.simplified();
	if (compact.size() > 36) {
		compact = compact.left(35) + QChar(0x2026);
	}
	return compact.isEmpty() ? QStringLiteral("New Thread") : compact;
}

[[nodiscard]] std::vector<ModelOption> CuratedModels() {
	return {
		{
			.provider = QStringLiteral("deepseek"),
			.modelId = QStringLiteral("deepseek-flash"),
			.displayName = QStringLiteral("DeepSeek-V4.1-Flash"),
			.thinkingLevels = { QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("max") },
			.defaultThinking = QStringLiteral("low"),
			.contextWindow = 1000000,
		},
		{
			.provider = QStringLiteral("deepseek"),
			.modelId = QStringLiteral("deepseek-v4-pro"),
			.displayName = QStringLiteral("DeepSeek-V4-Pro"),
			.thinkingLevels = { QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("max") },
			.defaultThinking = QStringLiteral("low"),
			.contextWindow = 1048576,
		},
		{
			.provider = QStringLiteral("openai-codex"),
			.modelId = QStringLiteral("gpt-6-luna"),
			.displayName = QStringLiteral("GPT-6 Luna"),
			.thinkingLevels = { QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high") },
			.defaultThinking = QStringLiteral("medium"),
			.contextWindow = 272000,
		},
		{
			.provider = QStringLiteral("antigravity-cli"),
			.modelId = QStringLiteral("claude-sonnet-5-5"),
			.displayName = QStringLiteral("Claude Sonnet 5.5"),
			.thinkingLevels = { QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high") },
			.defaultThinking = QStringLiteral("medium"),
			.contextWindow = 1000000,
		},
		{
			.provider = QStringLiteral("antigravity-cli"),
			.modelId = QStringLiteral("gemini-4-neon"),
			.displayName = QStringLiteral("Gemini 4 Neon"),
			.thinkingLevels = { QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high") },
			.defaultThinking = QStringLiteral("medium"),
			.contextWindow = 1048576,
		},
	};
}

[[nodiscard]] QString DisplayNameForModel(const QString &provider, const QString &modelId) {
	for (const auto &opt : CuratedModels()) {
		if (opt.provider == provider && opt.modelId == modelId) {
			return opt.displayName;
		}
	}
	return modelId.isEmpty() ? QStringLiteral("DeepSeek-V4.1-Flash") : modelId;
}

[[nodiscard]] qint64 ContextWindowForModel(const QString &provider, const QString &modelId) {
	for (const auto &opt : CuratedModels()) {
		if (opt.provider == provider && opt.modelId == modelId) {
			return opt.contextWindow;
		}
	}
	return 1000000;
}

[[nodiscard]] QJsonObject SerializeMessage(const AssistantMessage &msg) {
	QJsonArray traces;
	for (const auto &t : msg.toolTraces) {
		traces.push_back(QJsonObject{
			{ QStringLiteral("name"), t.name },
			{ QStringLiteral("label"), t.label },
			{ QStringLiteral("ok"), t.ok },
			{ QStringLiteral("durationMs"), t.durationMs },
			{ QStringLiteral("detail"), t.detail },
			{ QStringLiteral("artifactPath"), t.artifactPath },
		});
	}
	return {
		{ QStringLiteral("id"), msg.id },
		{ QStringLiteral("role"), msg.role },
		{ QStringLiteral("text"), msg.text },
		{ QStringLiteral("status"), msg.status },
		{ QStringLiteral("timestampMs"), msg.timestampMs },
		{ QStringLiteral("toolTraces"), traces },
	};
}

[[nodiscard]] AssistantMessage DeserializeMessage(const QJsonObject &obj) {
	AssistantMessage msg;
	msg.id = obj.value(QStringLiteral("id")).toString();
	if (msg.id.isEmpty()) {
		msg.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
	}
	msg.role = obj.value(QStringLiteral("role")).toString(QStringLiteral("assistant"));
	msg.text = obj.value(QStringLiteral("text")).toString();
	msg.status = obj.value(QStringLiteral("status")).toString(QStringLiteral("done"));
	if (msg.status == QStringLiteral("running") || msg.status == QStringLiteral("streaming")) {
		msg.status = QStringLiteral("done");
	}
	msg.timestampMs = static_cast<qint64>(obj.value(QStringLiteral("timestampMs")).toDouble());
	for (const auto &tVal : obj.value(QStringLiteral("toolTraces")).toArray()) {
		const auto tObj = tVal.toObject();
		msg.toolTraces.push_back(AssistantToolTrace{
			.name = tObj.value(QStringLiteral("name")).toString(),
			.label = tObj.value(QStringLiteral("label")).toString(),
			.ok = tObj.value(QStringLiteral("ok")).toBool(true),
			.durationMs = static_cast<qint64>(tObj.value(QStringLiteral("durationMs")).toDouble()),
			.detail = tObj.value(QStringLiteral("detail")).toString(),
			.artifactPath = tObj.value(QStringLiteral("artifactPath")).toString(),
		});
	}
	return msg;
}

} // namespace

struct Runtime::Impl {
	Main::Session *session = nullptr;
	std::shared_ptr<LiveSessionBackend> backend;
	std::unique_ptr<TelegramMcpServer> server;
	rpl::lifetime sessionLifetime;
	uint64_t designListenerToken = 0;

	QString lastSocketError;
	QJsonObject lastDesignDiff;
	int lastDesignRevision = 0;

	// UI hooks & local-only staged draft state (zero Telegram cloud sync)
	std::function<SelectedMessagesSnapshot()> selectedMessagesProvider;
	std::function<QString(quint64, qint64)> activeComposerTextProvider;
	std::map<std::pair<quint64, qint64>, StagedDraftAttachment> stagedAttachments;
	std::set<std::pair<quint64, qint64>> localOnlyStagedDrafts;

	// Local AI Assistant v2 multi-thread state (<workdir>/ai-assistant/, never synced to Telegram)
	QString assistantRoot;
	std::vector<AssistantThread> threads;
	QString activeThreadId;
	QString activeRequestId;
	QString activeRequestThreadId;
	QString activeAssistantMsgId;
	bool activeStreamReceivedDelta = false;
	bool compacting = false;
	QString statusText = QStringLiteral("ready");
	bool busy = false;
	AskRequest lastAskRequest;
	bool hasLastAskRequest = false;

	std::vector<LoopSchedule> loops;
	QTimer loopTimer;

	QProcess process;
	Ayu::Omp::Frames frames;
	std::vector<QJsonObject> pendingFrames;

	void ensureStorageDir() {
		if (assistantRoot.isEmpty()) {
			const auto base = cWorkingDir().isEmpty()
				? QDir::homePath() + QStringLiteral("/.local/share/AyuGramDesktop-PaperVim")
				: cWorkingDir();
			assistantRoot = QDir(base).filePath(QStringLiteral("ai-assistant"));
		}
		QDir().mkpath(assistantRoot);
		QFile::setPermissions(
			assistantRoot,
			QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
		const auto stateDir = QDir(assistantRoot).filePath(QStringLiteral("omp-state"));
		QDir().mkpath(stateDir);
		QFile::setPermissions(
			stateDir,
			QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
	}

	QString threadsFilePath() const {
		return QDir(assistantRoot).filePath(QStringLiteral("threads.json"));
	}

	QString legacyHistoryFilePath() const {
		return QDir(assistantRoot).filePath(QStringLiteral("history.json"));
	}

	QString loopsFilePath() const {
		return QDir(assistantRoot).filePath(QStringLiteral("loops.json"));
	}

	AssistantThread makeDefaultThread(const QString &title = QStringLiteral("General")) const {
		const auto now = QDateTime::currentMSecsSinceEpoch();
		return AssistantThread{
			.threadId = QUuid::createUuid().toString(QUuid::WithoutBraces),
			.title = title.trimmed().isEmpty() ? QStringLiteral("General") : title.trimmed(),
			.pinned = false,
			.createdAtMs = now,
			.updatedAtMs = now,
			.contextTokens = 0,
			.contextWindow = 1000000,
			.modelProvider = QStringLiteral("deepseek"),
			.modelId = QStringLiteral("deepseek-flash"),
			.modelName = QStringLiteral("DeepSeek-V4.1-Flash"),
			.thinkingLevel = QStringLiteral("low"),
			.lastCompactSummary = {},
			.messages = {},
		};
	}

	void ensureAtLeastOneThread() {
		if (threads.empty()) {
			auto def = makeDefaultThread(QStringLiteral("General"));
			activeThreadId = def.threadId;
			threads.push_back(std::move(def));
			return;
		}
		if (!findThread(activeThreadId)) {
			activeThreadId = threads.front().threadId;
		}
	}

	AssistantThread *findThread(const QString &id) {
		const auto it = std::find_if(threads.begin(), threads.end(), [&](const AssistantThread &t) {
			return t.threadId == id;
		});
		return (it != threads.end()) ? &(*it) : nullptr;
	}

	const AssistantThread *findThread(const QString &id) const {
		const auto it = std::find_if(threads.begin(), threads.end(), [&](const AssistantThread &t) {
			return t.threadId == id;
		});
		return (it != threads.end()) ? &(*it) : nullptr;
	}

	AssistantThread &activeThreadRef() {
		ensureAtLeastOneThread();
		return *findThread(activeThreadId);
	}

	AssistantMessage *findMessage(AssistantThread *thread, const QString &msgId) {
		if (!thread || msgId.isEmpty()) {
			return nullptr;
		}
		const auto it = std::find_if(
			thread->messages.begin(),
			thread->messages.end(),
			[&](const AssistantMessage &m) { return m.id == msgId; });
		return (it != thread->messages.end()) ? &(*it) : nullptr;
	}

	void loadThreads() {
		ensureStorageDir();
		threads.clear();
		activeThreadId.clear();

		QFile file(threadsFilePath());
		if (file.open(QIODevice::ReadOnly)) {
			const auto doc = QJsonDocument::fromJson(file.readAll());
			if (doc.isObject()) {
				const auto root = doc.object();
				activeThreadId = root.value(QStringLiteral("activeThreadId")).toString();
				for (const auto &tVal : root.value(QStringLiteral("threads")).toArray()) {
					const auto obj = tVal.toObject();
					AssistantThread t = makeDefaultThread(obj.value(QStringLiteral("title")).toString());
					const auto tid = obj.value(QStringLiteral("threadId")).toString();
					if (!tid.isEmpty()) t.threadId = tid;
					t.pinned = obj.value(QStringLiteral("pinned")).toBool(false);
					t.createdAtMs = static_cast<qint64>(obj.value(QStringLiteral("createdAtMs")).toDouble());
					t.updatedAtMs = static_cast<qint64>(obj.value(QStringLiteral("updatedAtMs")).toDouble());
					t.contextTokens = static_cast<qint64>(obj.value(QStringLiteral("contextTokens")).toDouble());
					t.contextWindow = static_cast<qint64>(obj.value(QStringLiteral("contextWindow")).toDouble(1000000));
					if (t.contextWindow <= 0) t.contextWindow = 1000000;
					t.sessionEpoch = std::max(0, obj.value(QStringLiteral("sessionEpoch")).toInt(0));
					const auto prov = obj.value(QStringLiteral("modelProvider")).toString();
					const auto mid = obj.value(QStringLiteral("modelId")).toString();
					if (!prov.isEmpty()) t.modelProvider = prov;
					if (!mid.isEmpty()) t.modelId = mid;
					t.modelName = obj.value(QStringLiteral("modelName")).toString();
					if (t.modelName.isEmpty()) t.modelName = DisplayNameForModel(t.modelProvider, t.modelId);
					const auto think = obj.value(QStringLiteral("thinkingLevel")).toString();
					if (!think.isEmpty()) t.thinkingLevel = think;
					t.lastCompactSummary = obj.value(QStringLiteral("lastCompactSummary")).toString();
					for (const auto &mVal : obj.value(QStringLiteral("messages")).toArray()) {
						t.messages.push_back(DeserializeMessage(mVal.toObject()));
					}
					if (t.messages.size() > kMaxAssistantHistory) {
						t.messages.erase(
							t.messages.begin(),
							t.messages.begin() + (t.messages.size() - kMaxAssistantHistory));
					}
					threads.push_back(std::move(t));
				}
			}
		} else {
			// Seamless migration from legacy v1 history.json -> default "General" thread.
			QFile legacy(legacyHistoryFilePath());
			if (legacy.open(QIODevice::ReadOnly)) {
				const auto doc = QJsonDocument::fromJson(legacy.readAll());
				if (doc.isObject()) {
					const auto root = doc.object();
					auto migrated = makeDefaultThread(QStringLiteral("General"));
					const auto conv = root.value(QStringLiteral("conversationKey")).toString();
					if (!conv.isEmpty()) {
						migrated.threadId = conv;
					}
					for (const auto &mVal : root.value(QStringLiteral("messages")).toArray()) {
						migrated.messages.push_back(DeserializeMessage(mVal.toObject()));
					}
					if (!migrated.messages.empty()) {
						migrated.updatedAtMs = migrated.messages.back().timestampMs;
					}
					activeThreadId = migrated.threadId;
					threads.push_back(std::move(migrated));
					saveThreads();
				}
			}
		}

		ensureAtLeastOneThread();
	}

	void saveThreads() {
		ensureStorageDir();
		ensureAtLeastOneThread();
		QJsonArray arr;
		for (auto &t : threads) {
			if (t.messages.size() > kMaxAssistantHistory) {
				t.messages.erase(
					t.messages.begin(),
					t.messages.begin() + (t.messages.size() - kMaxAssistantHistory));
			}
			QJsonArray msgs;
			for (const auto &m : t.messages) {
				msgs.push_back(SerializeMessage(m));
			}
			arr.push_back(QJsonObject{
				{ QStringLiteral("threadId"), t.threadId },
				{ QStringLiteral("title"), t.title },
				{ QStringLiteral("pinned"), t.pinned },
				{ QStringLiteral("createdAtMs"), t.createdAtMs },
				{ QStringLiteral("updatedAtMs"), t.updatedAtMs },
				{ QStringLiteral("contextTokens"), t.contextTokens },
				{ QStringLiteral("contextWindow"), t.contextWindow },
				{ QStringLiteral("sessionEpoch"), t.sessionEpoch },
				{ QStringLiteral("modelProvider"), t.modelProvider },
				{ QStringLiteral("modelId"), t.modelId },
				{ QStringLiteral("modelName"), t.modelName },
				{ QStringLiteral("thinkingLevel"), t.thinkingLevel },
				{ QStringLiteral("lastCompactSummary"), t.lastCompactSummary },
				{ QStringLiteral("messages"), msgs },
			});
		}
		const QJsonObject root{
			{ QStringLiteral("schema"), QStringLiteral("obsidian-assistant-threads/v2") },
			{ QStringLiteral("activeThreadId"), activeThreadId },
			{ QStringLiteral("threads"), arr },
		};
		QSaveFile file(threadsFilePath());
		if (file.open(QIODevice::WriteOnly)) {
			file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
			file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
			file.commit();
		}
	}

	void loadLoops() {
		ensureStorageDir();
		loops.clear();
		QFile file(loopsFilePath());
		if (file.open(QIODevice::ReadOnly)) {
			const auto doc = QJsonDocument::fromJson(file.readAll());
			if (doc.isObject()) {
				const auto now = QDateTime::currentMSecsSinceEpoch();
				for (const auto &val : doc.object().value(QStringLiteral("loops")).toArray()) {
					const auto obj = val.toObject();
					LoopSchedule s;
					s.id = obj.value(QStringLiteral("id")).toString();
					s.threadId = obj.value(QStringLiteral("threadId")).toString();
					s.prompt = obj.value(QStringLiteral("prompt")).toString();
					s.pinnedChatId = obj.value(QStringLiteral("pinnedChatId")).toString();
					s.pinnedChatTitle = obj.value(QStringLiteral("pinnedChatTitle")).toString();
					s.intervalSecs = std::max(60, obj.value(QStringLiteral("intervalSecs")).toInt(300));
					s.createdAtMs = static_cast<qint64>(obj.value(QStringLiteral("createdAtMs")).toDouble());
					s.lastRunAtMs = static_cast<qint64>(obj.value(QStringLiteral("lastRunAtMs")).toDouble());
					s.nextRunAtMs = static_cast<qint64>(obj.value(QStringLiteral("nextRunAtMs")).toDouble());
					if (s.nextRunAtMs <= 0) {
						s.nextRunAtMs = now + qint64(s.intervalSecs) * 1000;
					}
					s.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
					if (!s.id.isEmpty() && !s.prompt.trimmed().isEmpty()) {
						loops.push_back(std::move(s));
					}
				}
			}
		}
		syncLoopTimer();
	}

	void saveLoops() {
		ensureStorageDir();
		QJsonArray arr;
		for (const auto &s : loops) {
			arr.push_back(QJsonObject{
				{ QStringLiteral("id"), s.id },
				{ QStringLiteral("threadId"), s.threadId },
				{ QStringLiteral("prompt"), s.prompt },
				{ QStringLiteral("pinnedChatId"), s.pinnedChatId },
				{ QStringLiteral("pinnedChatTitle"), s.pinnedChatTitle },
				{ QStringLiteral("intervalSecs"), s.intervalSecs },
				{ QStringLiteral("createdAtMs"), s.createdAtMs },
				{ QStringLiteral("lastRunAtMs"), s.lastRunAtMs },
				{ QStringLiteral("nextRunAtMs"), s.nextRunAtMs },
				{ QStringLiteral("enabled"), s.enabled },
			});
		}
		const QJsonObject root{
			{ QStringLiteral("schema"), QStringLiteral("obsidian-assistant-loops/v1") },
			{ QStringLiteral("loops"), arr },
		};
		QSaveFile file(loopsFilePath());
		if (file.open(QIODevice::WriteOnly)) {
			file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
			file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
			file.commit();
		}
		syncLoopTimer();
	}

	void syncLoopTimer() {
		// Strictly 0% idle timer when no active loops are scheduled!
		const bool anyEnabled = std::any_of(loops.begin(), loops.end(), [](const LoopSchedule &s) {
			return s.enabled;
		});
		if (anyEnabled) {
			if (!loopTimer.isActive()) {
				loopTimer.start(15000);
			}
		} else {
			if (loopTimer.isActive()) {
				loopTimer.stop();
			}
		}
	}

	QString threadSessionKey(const AssistantThread &t) const {
		return (t.sessionEpoch > 0)
			? QStringLiteral("%1:e%2").arg(t.threadId).arg(t.sessionEpoch)
			: t.threadId;
	}

	AssistantMessage &appendMessage(
			AssistantThread &thread,
			const QString &role,
			const QString &text,
			const QString &status = QStringLiteral("done"),
			std::vector<AssistantToolTrace> traces = {}) {
		const auto now = QDateTime::currentMSecsSinceEpoch();
		thread.messages.push_back(AssistantMessage{
			.id = QUuid::createUuid().toString(QUuid::WithoutBraces),
			.role = role,
			.text = text,
			.status = status,
			.timestampMs = now,
			.toolTraces = std::move(traces),
		});
		thread.updatedAtMs = now;
		saveThreads();
		return thread.messages.back();
	}

	void sendOmpFrame(const QJsonObject &frame, Runtime *owner) {
		if (process.state() == QProcess::Running) {
			process.write(QJsonDocument(frame).toJson(QJsonDocument::Compact) + '\n');
			return;
		}
		pendingFrames.push_back(frame);
		if (process.state() == QProcess::Starting) {
			return;
		}
		const auto script = ResolveOmpBridgeScript();
		if (script.isEmpty()) {
			pendingFrames.clear();
			finishActiveWithError(
				QStringLiteral("Local OMP bridge script (omp-bridge/bridge.py) not found. Slash commands (/design, /undo, /permissions, /new, /loops) still work locally."),
				owner);
			return;
		}
		ensureStorageDir();
		auto env = QProcessEnvironment::systemEnvironment();
		const auto bunBin = QDir::homePath() + QStringLiteral("/.cache/.bun/bin");
		if (QFileInfo::exists(bunBin + QStringLiteral("/omp"))) {
			const auto sep = QDir::listSeparator();
			const auto path = env.value(QStringLiteral("PATH"));
			if (!path.split(sep).contains(bunBin)) {
				env.insert(QStringLiteral("PATH"), path.isEmpty() ? bunBin : path + sep + bunBin);
			}
		}
		process.setProcessEnvironment(env);
		process.setWorkingDirectory(QDir::homePath());
		process.setProcessChannelMode(QProcess::SeparateChannels);
		process.setStandardErrorFile(QProcess::nullDevice());
		const auto stateDir = QDir(assistantRoot).filePath(QStringLiteral("omp-state"));
		process.start(QStringLiteral("python3"), { QStringLiteral("-u"), script, QStringLiteral("--state-dir"), stateDir });
	}

	void finishActiveWithError(const QString &errText, Runtime *owner) {
		busy = false;
		compacting = false;
		statusText = QStringLiteral("error");
		auto *thread = findThread(activeRequestThreadId);
		if (!thread) {
			thread = &activeThreadRef();
		}
		if (auto *msg = findMessage(thread, activeAssistantMsgId)) {
			msg->status = QStringLiteral("error");
			msg->text = errText;
			msg->toolTraces.push_back(AssistantToolTrace{
				.name = QStringLiteral("omp"),
				.label = QStringLiteral("OMP local runner"),
				.ok = false,
				.durationMs = 0,
				.detail = errText,
			});
		} else {
			appendMessage(*thread, QStringLiteral("assistant"), errText, QStringLiteral("error"));
		}
		activeRequestId.clear();
		activeRequestThreadId.clear();
		activeAssistantMsgId.clear();
		activeStreamReceivedDelta = false;
		saveThreads();
		Q_EMIT owner->assistantUpdated();
		Q_EMIT owner->threadsChanged();
	}
};

Runtime &Runtime::Instance() {
	static Runtime instance;
	return instance;
}

Runtime::Runtime(QObject *parent)
: QObject(parent)
, _impl(std::make_unique<Impl>()) {
	_impl->ensureAtLeastOneThread();
	_impl->server = std::make_unique<TelegramMcpServer>(nullptr, MakeObsidianDesignBridge(), this);
	_impl->server->setOnApprovalsChanged([this] {
		Q_EMIT approvalsChanged();
	});
	_impl->server->setOnPolicyChanged([this] {
		Q_EMIT policyChanged();
	});
	_impl->server->setOnDesignChanged([this](const DesignOperationResult &res) {
		_impl->lastDesignDiff = res.appliedDiff;
		_impl->lastDesignRevision = res.revision;
		Q_EMIT designChanged();
	});

	_impl->designListenerToken = Ayu::Obsidian::AddDesignChangeListener(
		[this](const Ayu::Obsidian::DesignTokens &) {
			Q_EMIT designChanged();
		});

	QObject::connect(&_impl->loopTimer, &QTimer::timeout, this, [this] {
		if (_impl->busy || _impl->compacting) {
			return;
		}
		const auto now = QDateTime::currentMSecsSinceEpoch();
		for (auto &loop : _impl->loops) {
			if (!loop.enabled || now < loop.nextRunAtMs) {
				continue;
			}
			loop.lastRunAtMs = now;
			loop.nextRunAtMs = now + qint64(loop.intervalSecs) * 1000;
			const auto targetThread = loop.threadId;
			const auto prompt = loop.prompt;
			const auto chatId = loop.pinnedChatId;
			const auto chatTitle = loop.pinnedChatTitle;
			_impl->saveLoops();
			Q_EMIT loopsChanged();
			if (!targetThread.isEmpty() && _impl->findThread(targetThread)) {
				selectThread(targetThread);
			}
			askAssistant(AskRequest{
				.prompt = prompt,
				.pinnedChatId = chatId,
				.pinnedChatTitle = chatTitle,
			});
			break;
		}
	});

	QObject::connect(&_impl->process, &QProcess::started, this, [this] {
		for (const auto &frame : _impl->pendingFrames) {
			_impl->process.write(QJsonDocument(frame).toJson(QJsonDocument::Compact) + '\n');
		}
		_impl->pendingFrames.clear();
	});

	QObject::connect(&_impl->process, &QProcess::readyReadStandardOutput, this, [this] {
		const auto decoded = _impl->frames.append(_impl->process.readAllStandardOutput());
		if (_impl->frames.failed()) {
			_impl->frames = Ayu::Omp::Frames();
			_impl->process.closeWriteChannel();
			_impl->finishActiveWithError(QStringLiteral("Malformed IPC frame from local OMP runner."), this);
			return;
		}
		for (const auto &frame : decoded) {
			const auto id = frame.value(QStringLiteral("id")).toString();
			const auto type = frame.value(QStringLiteral("type")).toString();
			const auto frameThreadId = frame.value(QStringLiteral("threadId")).toString();

			if (type == QStringLiteral("context")) {
				auto *thread = _impl->findThread(frameThreadId.isEmpty() ? _impl->activeRequestThreadId : frameThreadId);
				if (!thread) thread = &_impl->activeThreadRef();
				const auto tokens = static_cast<qint64>(frame.value(QStringLiteral("contextTokens")).toDouble());
				const auto window = static_cast<qint64>(frame.value(QStringLiteral("contextWindow")).toDouble());
				if (tokens >= 0) thread->contextTokens = tokens;
				if (window > 0) thread->contextWindow = window;
				const auto prov = frame.value(QStringLiteral("provider")).toString();
				const auto mid = frame.value(QStringLiteral("modelId")).toString();
				const auto mname = frame.value(QStringLiteral("modelName")).toString();
				const auto think = frame.value(QStringLiteral("thinkingLevel")).toString();
				if (!prov.isEmpty()) thread->modelProvider = prov;
				if (!mid.isEmpty()) thread->modelId = mid;
				if (!mname.isEmpty()) thread->modelName = mname;
				if (!think.isEmpty()) thread->thinkingLevel = think;
				_impl->saveThreads();
				Q_EMIT contextChanged();
				Q_EMIT threadsChanged();
				continue;
			}

			if (type == QStringLiteral("compacted")) {
				auto *thread = _impl->findThread(frameThreadId.isEmpty() ? _impl->activeRequestThreadId : frameThreadId);
				if (!thread) thread = &_impl->activeThreadRef();
				const auto beforeT = static_cast<qint64>(frame.value(QStringLiteral("beforeTokens")).toDouble());
				const auto afterT = static_cast<qint64>(frame.value(QStringLiteral("afterTokens")).toDouble());
				const auto summary = frame.value(QStringLiteral("summary")).toString();
				thread->contextTokens = afterT;
				if (!summary.isEmpty()) {
					thread->lastCompactSummary = summary;
				}
				const auto dividerText = QStringLiteral("Compacted %1 → %2")
					.arg(FormatTokensCompact(beforeT), FormatTokensCompact(afterT));
				_impl->appendMessage(*thread, QStringLiteral("system"), dividerText, QStringLiteral("compacted"));
				if (id == _impl->activeRequestId && _impl->compacting) {
					_impl->compacting = false;
					_impl->busy = false;
					_impl->statusText = QStringLiteral("ready");
					_impl->activeRequestId.clear();
					_impl->activeRequestThreadId.clear();
					_impl->activeAssistantMsgId.clear();
				}
				Q_EMIT contextChanged();
				Q_EMIT threadsChanged();
				Q_EMIT assistantUpdated();
				continue;
			}

			if (id.isEmpty() || id != _impl->activeRequestId) {
				continue;
			}

			auto *thread = _impl->findThread(_impl->activeRequestThreadId);
			if (!thread) thread = &_impl->activeThreadRef();
			auto *msg = _impl->findMessage(thread, _impl->activeAssistantMsgId);

			if (type == QStringLiteral("queued")) {
				_impl->statusText = QStringLiteral("queued");
				Q_EMIT assistantUpdated();
			} else if (type == QStringLiteral("status")) {
				const auto st = frame.value(QStringLiteral("text")).toString();
				_impl->statusText = st.isEmpty() ? QStringLiteral("running") : st;
				Q_EMIT assistantUpdated();
			} else if (type == QStringLiteral("delta")) {
				const auto chunk = frame.value(QStringLiteral("text")).toString();
				if (msg && !chunk.isEmpty()) {
					if (!_impl->activeStreamReceivedDelta) {
						msg->text = chunk;
						_impl->activeStreamReceivedDelta = true;
					} else {
						msg->text += chunk;
					}
					msg->status = QStringLiteral("streaming");
					Q_EMIT assistantDelta(thread->threadId, msg->id, msg->text);
				}
			} else if (type == QStringLiteral("tool")) {
				if (msg) {
					msg->toolTraces.push_back(AssistantToolTrace{
						.name = frame.value(QStringLiteral("name")).toString(),
						.label = frame.value(QStringLiteral("label")).toString(),
						.ok = frame.value(QStringLiteral("ok")).toBool(true),
						.durationMs = static_cast<qint64>(frame.value(QStringLiteral("durationMs")).toDouble()),
						.detail = frame.value(QStringLiteral("detail")).toString(),
						.artifactPath = frame.value(QStringLiteral("artifactPath")).toString(),
					});
					_impl->saveThreads();
					Q_EMIT assistantUpdated();
				}
			} else if (type == QStringLiteral("completed")) {
				_impl->busy = false;
				_impl->compacting = false;
				_impl->statusText = QStringLiteral("ready");
				const auto text = frame.value(QStringLiteral("text")).toString();
				if (msg) {
					msg->status = QStringLiteral("done");
					msg->text = text.isEmpty() ? QStringLiteral("(empty response)") : text;
					thread->updatedAtMs = QDateTime::currentMSecsSinceEpoch();
				}
				_impl->activeRequestId.clear();
				_impl->activeRequestThreadId.clear();
				_impl->activeAssistantMsgId.clear();
				_impl->activeStreamReceivedDelta = false;
				_impl->saveThreads();
				Q_EMIT assistantUpdated();
				Q_EMIT threadsChanged();
			} else if (type == QStringLiteral("cancelled")) {
				_impl->busy = false;
				_impl->compacting = false;
				_impl->statusText = QStringLiteral("stopped");
				if (msg) {
					msg->status = QStringLiteral("done");
					if (!_impl->activeStreamReceivedDelta) {
						msg->text = QStringLiteral("Stopped.");
					}
				}
				_impl->activeRequestId.clear();
				_impl->activeRequestThreadId.clear();
				_impl->activeAssistantMsgId.clear();
				_impl->activeStreamReceivedDelta = false;
				_impl->saveThreads();
				Q_EMIT assistantUpdated();
			} else if (type == QStringLiteral("error")) {
				_impl->finishActiveWithError(
					frame.value(QStringLiteral("text")).toString(QStringLiteral("Local OMP error")),
					this);
			}
		}
	});

	QObject::connect(&_impl->process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
		if (_impl->busy || _impl->compacting) {
			_impl->finishActiveWithError(
				QStringLiteral("Local OMP runner unavailable (verify python3 and omp-bridge)."),
				this);
		}
	});

	QObject::connect(
		&_impl->process,
		qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
		this,
		[this](int, QProcess::ExitStatus) {
			_impl->pendingFrames.clear();
			_impl->frames = Ayu::Omp::Frames();
			if (_impl->busy || _impl->compacting) {
				_impl->finishActiveWithError(
					QStringLiteral("Local OMP runner exited before completing."),
					this);
			}
		});
}

Runtime::~Runtime() {
	if (_impl->loopTimer.isActive()) {
		_impl->loopTimer.stop();
	}
	if (_impl->designListenerToken) {
		Ayu::Obsidian::RemoveDesignChangeListener(_impl->designListenerToken);
		_impl->designListenerToken = 0;
	}
	detachSession(nullptr);
	QObject::disconnect(&_impl->process, nullptr, this, nullptr);
	_impl->process.closeWriteChannel();
	if (_impl->process.state() != QProcess::NotRunning && !_impl->process.waitForFinished(2000)) {
		_impl->process.terminate();
		if (!_impl->process.waitForFinished(1000)) {
			_impl->process.kill();
		}
	}
}

void Runtime::attachSession(Main::Session *session) {
	if (!session) {
		return;
	}
	if (_impl->session == session && _impl->server && _impl->server->isListening()) {
		return;
	}
	detachSession(nullptr);

	_impl->session = session;
	LiveRuntimeHooks hooks{
		.getSelected = [this]() -> SelectedMessagesSnapshot {
			return _impl->selectedMessagesProvider
				? _impl->selectedMessagesProvider()
				: SelectedMessagesSnapshot{};
		},
		.getActiveComposerText = [this](quint64 peerId, qint64 topicRootId) -> QString {
			return _impl->activeComposerTextProvider
				? _impl->activeComposerTextProvider(peerId, topicRootId)
				: QString();
		},
		.onDraftStaged = [this](
				quint64 peerId,
				qint64 topicRootId,
				std::optional<StagedDraftAttachment> attachment) {
			const auto key = std::make_pair(peerId, topicRootId);
			_impl->localOnlyStagedDrafts.insert(key);
			if (attachment.has_value()) {
				_impl->stagedAttachments[key] = std::move(*attachment);
			} else {
				_impl->stagedAttachments.erase(key);
			}
			Q_EMIT stagedDraftChanged(peerId, topicRootId);
		},
	};
	_impl->backend = std::make_shared<LiveSessionBackend>(session, std::move(hooks));
	_impl->server->setBackend(_impl->backend);
	_impl->loadThreads();
	_impl->loadLoops();

	QString err;
	if (_impl->server->start(DefaultSocketPath(), &err)) {
		_impl->lastSocketError.clear();
	} else {
		_impl->lastSocketError = err;
	}

	session->lifetime().add([this, session] {
		detachSession(session);
	});

	Q_EMIT socketStateChanged();
	Q_EMIT policyChanged();
	Q_EMIT approvalsChanged();
	Q_EMIT threadsChanged();
	Q_EMIT contextChanged();
	Q_EMIT loopsChanged();
	Q_EMIT assistantUpdated();
}

void Runtime::detachSession(Main::Session *session) {
	if (session && _impl->session != session) {
		return;
	}
	_impl->sessionLifetime.destroy();
	if (_impl->backend) {
		_impl->backend->detach();
		_impl->backend.reset();
	}
	_impl->session = nullptr;
	if (_impl->server) {
		_impl->server->setBackend(nullptr);
		_impl->server->stop();
	}
	Q_EMIT socketStateChanged();
}

Main::Session *Runtime::attachedSession() const {
	return _impl->session;
}

QString Runtime::socketPath() const {
	if (_impl->server && _impl->server->isListening()) {
		return _impl->server->socketPath();
	}
	return DefaultSocketPath();
}

bool Runtime::isSocketListening() const {
	return _impl->server && _impl->server->isListening();
}

QString Runtime::lastSocketError() const {
	return _impl->lastSocketError;
}

TelegramMcpServer *Runtime::server() {
	return _impl->server.get();
}

void Runtime::setSelectedMessagesProvider(std::function<SelectedMessagesSnapshot()> provider) {
	_impl->selectedMessagesProvider = std::move(provider);
}

void Runtime::setActiveComposerTextProvider(
		std::function<QString(quint64 peerId, qint64 topicRootId)> provider) {
	_impl->activeComposerTextProvider = std::move(provider);
}

std::optional<StagedDraftAttachment> Runtime::stagedAttachment(
		quint64 peerId,
		qint64 topicRootId) const {
	const auto it = _impl->stagedAttachments.find(std::make_pair(peerId, topicRootId));
	if (it == _impl->stagedAttachments.end()) {
		return std::nullopt;
	}
	return it->second;
}

void Runtime::clearStagedAttachment(quint64 peerId, qint64 topicRootId) {
	if (_impl->stagedAttachments.erase(std::make_pair(peerId, topicRootId)) > 0) {
		Q_EMIT stagedDraftChanged(peerId, topicRootId);
	}
}

bool Runtime::isLocalOnlyStagedDraft(quint64 peerId, qint64 topicRootId) const {
	return _impl->localOnlyStagedDrafts.contains(std::make_pair(peerId, topicRootId));
}

void Runtime::clearLocalOnlyStagedDraft(quint64 peerId, qint64 topicRootId) {
	_impl->localOnlyStagedDrafts.erase(std::make_pair(peerId, topicRootId));
}

std::vector<AssistantThread> Runtime::threads() const {
	auto sorted = _impl->threads;
	std::stable_sort(sorted.begin(), sorted.end(), [](const AssistantThread &a, const AssistantThread &b) {
		if (a.pinned != b.pinned) {
			return a.pinned > b.pinned;
		}
		return a.updatedAtMs > b.updatedAtMs;
	});
	return sorted;
}

QString Runtime::activeThreadId() const {
	_impl->ensureAtLeastOneThread();
	return _impl->activeThreadId;
}

AssistantThread Runtime::activeThread() const {
	_impl->ensureAtLeastOneThread();
	if (const auto *t = _impl->findThread(_impl->activeThreadId)) {
		return *t;
	}
	return _impl->makeDefaultThread();
}

bool Runtime::selectThread(const QString &threadId) {
	if (!_impl->findThread(threadId)) {
		return false;
	}
	if (_impl->activeThreadId == threadId) {
		return true;
	}
	_impl->activeThreadId = threadId;
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	Q_EMIT contextChanged();
	Q_EMIT assistantUpdated();
	return true;
}

QString Runtime::createThread(const QString &title) {
	const auto label = title.trimmed().isEmpty() ? QStringLiteral("New Thread") : title.trimmed();
	auto created = _impl->makeDefaultThread(label);
	if (const auto *cur = _impl->findThread(_impl->activeThreadId)) {
		created.modelProvider = cur->modelProvider;
		created.modelId = cur->modelId;
		created.modelName = cur->modelName;
		created.thinkingLevel = cur->thinkingLevel;
		created.contextWindow = cur->contextWindow;
	}
	const auto id = created.threadId;
	_impl->threads.push_back(std::move(created));
	_impl->activeThreadId = id;
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	Q_EMIT contextChanged();
	Q_EMIT assistantUpdated();
	return id;
}

bool Runtime::renameThread(const QString &threadId, const QString &title) {
	const auto clean = title.trimmed();
	if (clean.isEmpty()) {
		return false;
	}
	auto *t = _impl->findThread(threadId);
	if (!t) {
		return false;
	}
	t->title = clean;
	t->updatedAtMs = QDateTime::currentMSecsSinceEpoch();
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	return true;
}

bool Runtime::deleteThread(const QString &threadId) {
	const auto it = std::find_if(
		_impl->threads.begin(),
		_impl->threads.end(),
		[&](const AssistantThread &t) { return t.threadId == threadId; });
	if (it == _impl->threads.end()) {
		return false;
	}
	if (_impl->activeRequestThreadId == threadId && _impl->busy) {
		stopAssistant();
	}
	_impl->threads.erase(it);
	_impl->ensureAtLeastOneThread();
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	Q_EMIT contextChanged();
	Q_EMIT assistantUpdated();
	return true;
}

bool Runtime::clearThread(const QString &threadId) {
	_impl->ensureAtLeastOneThread();
	const auto targetId = threadId.trimmed().isEmpty()
		? _impl->activeThreadId
		: threadId.trimmed();
	auto *t = _impl->findThread(targetId);
	if (!t) {
		return false;
	}
	if (_impl->activeRequestThreadId == targetId && (_impl->busy || _impl->compacting)) {
		stopAssistant();
		t = _impl->findThread(targetId);
		if (!t) {
			return false;
		}
	}
	t->messages.clear();
	t->contextTokens = 0;
	t->lastCompactSummary.clear();
	++t->sessionEpoch;
	t->updatedAtMs = QDateTime::currentMSecsSinceEpoch();
	if (targetId == _impl->activeThreadId) {
		_impl->statusText = QStringLiteral("ready");
		_impl->hasLastAskRequest = false;
	}
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	Q_EMIT contextChanged();
	Q_EMIT assistantUpdated();
	return true;
}

bool Runtime::togglePinThread(const QString &threadId) {
	auto *t = _impl->findThread(threadId);
	if (!t) {
		return false;
	}
	t->pinned = !t->pinned;
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	return true;
}

QString Runtime::forkThreadFromMessage(const QString &threadId, const QString &messageId) {
	const auto *src = _impl->findThread(threadId);
	if (!src) {
		return {};
	}
	auto forked = _impl->makeDefaultThread(QStringLiteral("Fork: %1").arg(src->title));
	forked.modelProvider = src->modelProvider;
	forked.modelId = src->modelId;
	forked.modelName = src->modelName;
	forked.thinkingLevel = src->thinkingLevel;
	forked.contextWindow = src->contextWindow;
	for (const auto &m : src->messages) {
		forked.messages.push_back(m);
		if (m.id == messageId) {
			break;
		}
	}
	const auto id = forked.threadId;
	_impl->threads.push_back(std::move(forked));
	_impl->activeThreadId = id;
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	Q_EMIT contextChanged();
	Q_EMIT assistantUpdated();
	return id;
}

void Runtime::askAssistant(const QString &prompt, const QString &activeChatContext) {
	askAssistant(AskRequest{
		.prompt = prompt,
		.pinnedChatTitle = activeChatContext,
	});
}

void Runtime::askAssistant(
		const QString &prompt,
		const QString &activeChatId,
		const QString &activeChatTitle) {
	askAssistant(AskRequest{
		.prompt = prompt,
		.pinnedChatId = activeChatId,
		.pinnedChatTitle = activeChatTitle,
	});
}

void Runtime::askAssistant(const AskRequest &req) {
	const auto trimmed = req.prompt.trimmed();
	if (trimmed.isEmpty()) {
		return;
	}

	auto safeReq = req;
	safeReq.prompt = trimmed;
	safeReq.pinnedChatId = req.pinnedChatId.trimmed();
	safeReq.pinnedChatTitle = req.pinnedChatTitle.trimmed();
	if (!safeReq.pinnedChatId.isEmpty()
		&& IsHardcodedNeverTarget(TargetContext{ .chatId = safeReq.pinnedChatId })) {
		safeReq.pinnedChatId.clear();
		safeReq.pinnedChatTitle.clear();
		safeReq.quotedMessageId = 0;
		safeReq.quotedMessageText.clear();
	}

	auto &thread = _impl->activeThreadRef();

	// Local slash commands
	if (trimmed == QStringLiteral("/new")) {
		newAssistantSession();
		return;
	}
	if (trimmed == QStringLiteral("/clear")) {
		(void)clearThread(activeThreadId());
		return;
	}
	if (trimmed == QStringLiteral("/stop")) {
		stopAssistant();
		return;
	}
	if (trimmed == QStringLiteral("/compact") || trimmed.startsWith(QStringLiteral("/compact "))) {
		compactActiveThread(trimmed.mid(8).trimmed());
		return;
	}
	if (trimmed == QStringLiteral("/loops")) {
		_impl->appendMessage(thread, QStringLiteral("user"), trimmed);
		if (_impl->loops.empty()) {
			_impl->appendMessage(
				thread,
				QStringLiteral("assistant"),
				QStringLiteral("No active /loop schedules. Usage: /loop every 15m check unread mentions"));
		} else {
			QStringList lines;
			for (const auto &l : _impl->loops) {
				lines.push_back(QStringLiteral("• %1 · every %2s · %3")
					.arg(l.id, QString::number(l.intervalSecs), l.prompt));
			}
			_impl->appendMessage(thread, QStringLiteral("assistant"), lines.join(QLatin1Char('\n')));
		}
		Q_EMIT assistantUpdated();
		return;
	}
	if (trimmed.startsWith(QStringLiteral("/loop stop "))) {
		_impl->appendMessage(thread, QStringLiteral("user"), trimmed);
		const auto loopId = trimmed.mid(11).trimmed();
		const auto removed = removeLoop(loopId);
		_impl->appendMessage(
			thread,
			QStringLiteral("assistant"),
			removed
				? QStringLiteral("Stopped loop %1.").arg(loopId)
				: QStringLiteral("Loop %1 not found.").arg(loopId));
		Q_EMIT assistantUpdated();
		return;
	}
	if (trimmed.startsWith(QStringLiteral("/loop "))) {
		_impl->appendMessage(thread, QStringLiteral("user"), trimmed);
		static const QRegularExpression kLoopRe(
			QStringLiteral("^/loop\\s+every\\s+(\\d+)([mh])\\s+(.+)$"),
			QRegularExpression::CaseInsensitiveOption);
		const auto match = kLoopRe.match(trimmed);
		if (!match.hasMatch()) {
			_impl->appendMessage(
				thread,
				QStringLiteral("assistant"),
				QStringLiteral("Usage: /loop every 15m <prompt> or /loop every 1h <prompt>\nList with /loops, stop with /loop stop <id>."));
			Q_EMIT assistantUpdated();
			return;
		}
		const auto qty = match.captured(1).toInt();
		const auto unit = match.captured(2).toLower();
		const auto secs = std::max(60, qty * (unit == QStringLiteral("h") ? 3600 : 60));
		const auto body = match.captured(3).trimmed();
		const auto loopId = addLoop(secs, body, safeReq.pinnedChatId, safeReq.pinnedChatTitle, thread.threadId);
		_impl->appendMessage(
			thread,
			QStringLiteral("assistant"),
			QStringLiteral("Scheduled loop %1 (every %2%3): %4").arg(loopId, QString::number(qty), unit, body));
		Q_EMIT assistantUpdated();
		return;
	}
	if (trimmed == QStringLiteral("/undo")) {
		_impl->appendMessage(thread, QStringLiteral("user"), trimmed);
		const auto res = undoLastDesign();
		const auto ok = res.value(QStringLiteral("ok")).toBool(false);
		const auto reply = ok
			? QStringLiteral("Reverted design.json to rev #%1 (undo depth: %2).")
				.arg(res.value(QStringLiteral("revision")).toInt())
				.arg(res.value(QStringLiteral("undoDepth")).toInt())
			: QStringLiteral("Undo failed: %1").arg(res.value(QStringLiteral("error")).toString(QStringLiteral("Undo stack empty")));
		_impl->appendMessage(
			thread,
			QStringLiteral("assistant"),
			reply,
			ok ? QStringLiteral("done") : QStringLiteral("error"),
			{ AssistantToolTrace{ .name = QStringLiteral("undo_design"), .label = QStringLiteral("design.json · undo"), .ok = ok } });
		Q_EMIT assistantUpdated();
		return;
	}
	if (trimmed == QStringLiteral("/permissions")) {
		_impl->appendMessage(thread, QStringLiteral("user"), trimmed);
		const auto guard = injectionGuardState();
		QStringList lines;
		lines.push_back(QStringLiteral("Socket: %1 (%2)")
			.arg(socketPath(), isSocketListening() ? QStringLiteral("LIVE 0600") : QStringLiteral("OFFLINE")));
		lines.push_back(QStringLiteral("Injection Guard: %1 · Session: %2")
			.arg(guard.enabled ? QStringLiteral("ON") : QStringLiteral("OFF"),
				guard.tainted ? QStringLiteral("TAINTED (mutations escalate to ASK)") : QStringLiteral("CLEAN")));
		for (const auto &rule : policyRules()) {
			lines.push_back(QStringLiteral("• %1: %2%3")
				.arg(rule.action, PolicyTierToString(rule.effectiveTier),
					rule.locked ? QStringLiteral(" [LOCKED]") : QString()));
		}
		_impl->appendMessage(
			thread,
			QStringLiteral("assistant"),
			lines.join(QLatin1Char('\n')),
			QStringLiteral("done"),
			{ AssistantToolTrace{ .name = QStringLiteral("policy.get"), .label = QStringLiteral("policy.get"), .ok = true } });
		Q_EMIT assistantUpdated();
		return;
	}
	if (trimmed == QStringLiteral("/design") || trimmed.startsWith(QStringLiteral("/design "))) {
		_impl->appendMessage(thread, QStringLiteral("user"), trimmed);
		const auto rawJson = trimmed.mid(7).trimmed();
		QJsonParseError err;
		const auto doc = QJsonDocument::fromJson(rawJson.toUtf8(), &err);
		if (rawJson.isEmpty() || err.error != QJsonParseError::NoError || !doc.isObject()) {
			_impl->appendMessage(
				thread,
				QStringLiteral("assistant"),
				QStringLiteral("Usage: /design {\"bubble_radius\": 10} or {\"radii\": {\"card\": 10}}\nChanges queue a DecisionCard (ASK) before writing design.json."),
				QStringLiteral("done"));
			Q_EMIT assistantUpdated();
			return;
		}
		const auto resp = _impl->server->handleRpcObject({
			{ QStringLiteral("jsonrpc"), QStringLiteral("2.0") },
			{ QStringLiteral("id"), QStringLiteral("dock-design") },
			{ QStringLiteral("method"), QStringLiteral("tools.call") },
			{ QStringLiteral("params"), QJsonObject{
				{ QStringLiteral("name"), QStringLiteral("change_design") },
				{ QStringLiteral("arguments"), QJsonObject{
					{ QStringLiteral("patch"), doc.object() },
					{ QStringLiteral("reason"), QStringLiteral("Requested via /design in AI Assistant dock") },
				} },
			} },
		});
		const auto approvalId = resp.value(QStringLiteral("result")).toObject()
			.value(QStringLiteral("approval")).toObject()
			.value(QStringLiteral("approvalId")).toString();
		_impl->appendMessage(
			thread,
			QStringLiteral("assistant"),
			approvalId.isEmpty()
				? QStringLiteral("Failed to queue design patch.")
				: QStringLiteral("Queued design.json patch for approval (%1). Use Approve on the DecisionCard above.").arg(approvalId),
			QStringLiteral("done"),
			{ AssistantToolTrace{ .name = QStringLiteral("change_design"), .label = QStringLiteral("change_design · ASK"), .ok = !approvalId.isEmpty() } });
		Q_EMIT assistantUpdated();
		return;
	}

	// Auto-title fresh threads from the first user message.
	if (thread.messages.empty()
		&& (thread.title == QStringLiteral("General") || thread.title == QStringLiteral("New Thread"))) {
		thread.title = AutoTitleFromPrompt(trimmed);
	}

	_impl->lastAskRequest = safeReq;
	_impl->hasLastAskRequest = true;

	_impl->appendMessage(thread, QStringLiteral("user"), trimmed);
	const auto reqId = QUuid::createUuid().toString(QUuid::WithoutBraces);
	auto &assistantMsg = _impl->appendMessage(
		thread,
		QStringLiteral("assistant"),
		QStringLiteral("Thinking via %1…").arg(thread.modelName),
		QStringLiteral("streaming"));

	_impl->activeRequestId = reqId;
	_impl->activeRequestThreadId = thread.threadId;
	_impl->activeAssistantMsgId = assistantMsg.id;
	_impl->activeStreamReceivedDelta = false;
	_impl->busy = true;
	_impl->statusText = QStringLiteral("streaming");
	_impl->saveThreads();
	Q_EMIT threadsChanged();
	Q_EMIT assistantUpdated();

	const auto accountId = _impl->session
		? QString::number(_impl->session->uniqueId())
		: QStringLiteral("local");
	const auto sessionKey = _impl->threadSessionKey(thread);
	const QJsonObject frame{
		{ QStringLiteral("type"), QStringLiteral("submit") },
		{ QStringLiteral("id"), reqId },
		{ QStringLiteral("source"), QStringLiteral("ai_assistant_dock") },
		{ QStringLiteral("account"), accountId },
		{ QStringLiteral("threadId"), thread.threadId },
		{ QStringLiteral("sessionEpoch"), thread.sessionEpoch },
		{ QStringLiteral("threadSessionKey"), sessionKey },
		{ QStringLiteral("chat"), sessionKey },
		{ QStringLiteral("topic"), QStringLiteral("0") },
		{ QStringLiteral("conversation"), sessionKey },
		{ QStringLiteral("prompt"), trimmed },
		{ QStringLiteral("activeChatId"), safeReq.pinnedChatId },
		{ QStringLiteral("activeChatTitle"), safeReq.pinnedChatTitle },
		{ QStringLiteral("pinnedChatId"), safeReq.pinnedChatId },
		{ QStringLiteral("pinnedChatTitle"), safeReq.pinnedChatTitle },
		{ QStringLiteral("quotedMessageId"), safeReq.quotedMessageId },
		{ QStringLiteral("quotedMessageText"), safeReq.quotedMessageText },
		{ QStringLiteral("quotedMediaType"), safeReq.quotedMediaType },
		{ QStringLiteral("summarizeFromQuoted"), safeReq.summarizeFromQuoted },
		{ QStringLiteral("draftReplyMode"), safeReq.draftReplyMode },
		{ QStringLiteral("modelProvider"), thread.modelProvider },
		{ QStringLiteral("modelId"), thread.modelId },
		{ QStringLiteral("thinkingLevel"), thread.thinkingLevel },
		{ QStringLiteral("mcpSocketPath"), socketPath() },
		{ QStringLiteral("messages"), QJsonArray() },
	};
	_impl->sendOmpFrame(frame, this);
}

void Runtime::retryLastMessage() {
	if (_impl->busy) {
		stopAssistant();
	}
	auto &thread = _impl->activeThreadRef();
	int lastUserIdx = -1;
	for (int i = int(thread.messages.size()) - 1; i >= 0; --i) {
		if (thread.messages[i].role == QStringLiteral("user")) {
			lastUserIdx = i;
			break;
		}
	}
	if (lastUserIdx < 0) {
		return;
	}
	const auto prompt = thread.messages[lastUserIdx].text;
	thread.messages.erase(thread.messages.begin() + lastUserIdx, thread.messages.end());
	_impl->saveThreads();
	auto req = _impl->hasLastAskRequest ? _impl->lastAskRequest : AskRequest{};
	req.prompt = prompt;
	askAssistant(req);
}

void Runtime::compactActiveThread(const QString &instructions) {
	if (_impl->busy || _impl->compacting) {
		return;
	}
	auto &thread = _impl->activeThreadRef();
	const auto reqId = QUuid::createUuid().toString(QUuid::WithoutBraces);
	_impl->activeRequestId = reqId;
	_impl->activeRequestThreadId = thread.threadId;
	_impl->activeAssistantMsgId.clear();
	_impl->compacting = true;
	_impl->busy = true;
	_impl->statusText = QStringLiteral("compacting");
	Q_EMIT assistantUpdated();
	Q_EMIT contextChanged();

	const auto accountId = _impl->session
		? QString::number(_impl->session->uniqueId())
		: QStringLiteral("local");
	const auto sessionKey = _impl->threadSessionKey(thread);
	const QJsonObject frame{
		{ QStringLiteral("type"), QStringLiteral("compact") },
		{ QStringLiteral("id"), reqId },
		{ QStringLiteral("source"), QStringLiteral("ai_assistant_dock") },
		{ QStringLiteral("account"), accountId },
		{ QStringLiteral("threadId"), thread.threadId },
		{ QStringLiteral("sessionEpoch"), thread.sessionEpoch },
		{ QStringLiteral("threadSessionKey"), sessionKey },
		{ QStringLiteral("conversation"), sessionKey },
		{ QStringLiteral("instructions"), instructions.trimmed() },
		{ QStringLiteral("modelProvider"), thread.modelProvider },
		{ QStringLiteral("modelId"), thread.modelId },
		{ QStringLiteral("thinkingLevel"), thread.thinkingLevel },
	};
	_impl->sendOmpFrame(frame, this);
}

std::vector<ModelOption> Runtime::availableModels() const {
	return CuratedModels();
}

bool Runtime::setThreadModel(
		const QString &threadId,
		const QString &provider,
		const QString &modelId,
		const QString &thinkingLevel) {
	auto *t = _impl->findThread(threadId.isEmpty() ? _impl->activeThreadId : threadId);
	if (!t || provider.trimmed().isEmpty() || modelId.trimmed().isEmpty()) {
		return false;
	}
	t->modelProvider = provider.trimmed();
	t->modelId = modelId.trimmed();
	t->modelName = DisplayNameForModel(t->modelProvider, t->modelId);
	t->contextWindow = ContextWindowForModel(t->modelProvider, t->modelId);
	if (!thinkingLevel.trimmed().isEmpty()) {
		t->thinkingLevel = thinkingLevel.trimmed();
	}
	_impl->saveThreads();
	Q_EMIT contextChanged();
	Q_EMIT threadsChanged();
	return true;
}

void Runtime::stopAssistant() {
	if (!_impl->busy && !_impl->compacting) {
		return;
	}
	if (!_impl->activeRequestId.isEmpty() && _impl->process.state() == QProcess::Running) {
		const auto accountId = _impl->session
			? QString::number(_impl->session->uniqueId())
			: QStringLiteral("local");
		const auto tid = _impl->activeRequestThreadId.isEmpty()
			? _impl->activeThreadId
			: _impl->activeRequestThreadId;
		const auto *cancelThread = _impl->findThread(tid);
		const auto sessionKey = cancelThread ? _impl->threadSessionKey(*cancelThread) : tid;
		const QJsonObject cancelFrame{
			{ QStringLiteral("type"), QStringLiteral("cancel") },
			{ QStringLiteral("id"), _impl->activeRequestId },
			{ QStringLiteral("account"), accountId },
			{ QStringLiteral("chat"), sessionKey },
			{ QStringLiteral("topic"), QStringLiteral("0") },
			{ QStringLiteral("conversation"), sessionKey },
		};
		_impl->process.write(QJsonDocument(cancelFrame).toJson(QJsonDocument::Compact) + '\n');
	}
	_impl->busy = false;
	_impl->compacting = false;
	_impl->statusText = QStringLiteral("stopped");
	if (auto *thread = _impl->findThread(_impl->activeRequestThreadId)) {
		if (auto *msg = _impl->findMessage(thread, _impl->activeAssistantMsgId)) {
			msg->status = QStringLiteral("done");
			if (!_impl->activeStreamReceivedDelta) {
				msg->text = QStringLiteral("Stopped by owner.");
			}
		}
	}
	_impl->activeRequestId.clear();
	_impl->activeRequestThreadId.clear();
	_impl->activeAssistantMsgId.clear();
	_impl->activeStreamReceivedDelta = false;
	_impl->saveThreads();
	Q_EMIT assistantUpdated();
}

void Runtime::newAssistantSession() {
	stopAssistant();
	(void)createThread(QStringLiteral("New Thread"));
}

bool Runtime::isAssistantBusy() const {
	return _impl->busy;
}

bool Runtime::isCompacting() const {
	return _impl->compacting;
}

QString Runtime::assistantStatusText() const {
	return _impl->statusText;
}

std::vector<AssistantMessage> Runtime::assistantHistory() const {
	return activeThread().messages;
}

std::vector<ApprovalTicket> Runtime::pendingApprovals() const {
	if (!_impl->server) {
		return {};
	}
	return _impl->server->listApprovals(/*pendingOnly=*/true);
}

std::vector<PolicyRuleDescriptor> Runtime::policyRules() const {
	if (!_impl->server) {
		return {};
	}
	return _impl->server->policy().rules();
}

InjectionGuardStatus Runtime::injectionGuardState() const {
	InjectionGuardStatus st;
	if (!_impl->server) {
		return st;
	}
	const auto &pol = _impl->server->policy();
	st.enabled = pol.injectionGuardEnabled();
	st.tainted = pol.hasAnyTaintedScope();
	const auto &records = pol.taintRecords();
	st.taintCount = static_cast<int>(records.size());
	if (!records.empty()) {
		st.lastReason = records.back().reason;
	}
	return st;
}

QJsonObject Runtime::decideApproval(
		const QString &approvalId,
		bool approve,
		const QString &reason,
		const QJsonObject &editedPayload) {
	if (!_impl->server) {
		return {};
	}
	QJsonObject params{
		{ QStringLiteral("approvalId"), approvalId },
		{ QStringLiteral("decision"), approve ? QStringLiteral("approve") : QStringLiteral("reject") },
		{ QStringLiteral("decidedBy"), QStringLiteral("desktop-ui") },
		{ QStringLiteral("reason"), reason },
	};
	if (!editedPayload.isEmpty()) {
		params.insert(QStringLiteral("editedPayload"), editedPayload);
	}
	return _impl->server->handleRpcObject({
		{ QStringLiteral("jsonrpc"), QStringLiteral("2.0") },
		{ QStringLiteral("id"), QStringLiteral("dock-decide") },
		{ QStringLiteral("method"), QStringLiteral("approvals.decide") },
		{ QStringLiteral("params"), params },
	});
}

PolicyUpdateResult Runtime::setRuleTier(const QString &action, PolicyTier tier) {
	if (!_impl->server) {
		return { false, PolicyUpdateError::UnknownAction, QStringLiteral("MCP server not initialized") };
	}
	const auto res = _impl->server->policy().setRule(action, tier, /*fromMcp=*/false);
	if (res.ok) {
		Q_EMIT policyChanged();
	}
	return res;
}

void Runtime::resetInjectionGuardTaint() {
	if (!_impl->server) {
		return;
	}
	_impl->server->policy().resetTaintForLocalOwner();
	Q_EMIT policyChanged();
}

QJsonObject Runtime::lastDesignDiff() const {
	return _impl->lastDesignDiff;
}

int Runtime::lastDesignRevision() const {
	return _impl->lastDesignRevision;
}

QJsonObject Runtime::undoLastDesign() {
	const auto res = Ayu::Obsidian::UndoLastDesignChange();
	const auto converted = FromObsidianResult(res);
	if (converted.ok) {
		_impl->lastDesignDiff = converted.appliedDiff;
		_impl->lastDesignRevision = converted.revision;
		Q_EMIT designChanged();
	}
	return converted.toJson();
}

std::vector<LoopSchedule> Runtime::activeLoops() const {
	return _impl->loops;
}

QString Runtime::addLoop(
		int intervalSecs,
		const QString &prompt,
		const QString &pinnedChatId,
		const QString &pinnedChatTitle,
		const QString &threadId) {
	const auto cleanPrompt = prompt.trimmed();
	if (cleanPrompt.isEmpty()) {
		return {};
	}
	const auto now = QDateTime::currentMSecsSinceEpoch();
	const auto clampedSecs = std::max(60, intervalSecs);
	auto safeChatId = pinnedChatId.trimmed();
	auto safeChatTitle = pinnedChatTitle.trimmed();
	if (!safeChatId.isEmpty()
		&& IsHardcodedNeverTarget(TargetContext{ .chatId = safeChatId })) {
		safeChatId.clear();
		safeChatTitle.clear();
	}
	const auto id = QStringLiteral("loop-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
	_impl->loops.push_back(LoopSchedule{
		.id = id,
		.threadId = threadId.isEmpty() ? activeThreadId() : threadId,
		.prompt = cleanPrompt,
		.pinnedChatId = safeChatId,
		.pinnedChatTitle = safeChatTitle,
		.intervalSecs = clampedSecs,
		.createdAtMs = now,
		.lastRunAtMs = 0,
		.nextRunAtMs = now + qint64(clampedSecs) * 1000,
		.enabled = true,
	});
	_impl->saveLoops();
	Q_EMIT loopsChanged();
	return id;
}

bool Runtime::removeLoop(const QString &loopId) {
	const auto it = std::find_if(
		_impl->loops.begin(),
		_impl->loops.end(),
		[&](const LoopSchedule &s) { return s.id == loopId; });
	if (it == _impl->loops.end()) {
		return false;
	}
	_impl->loops.erase(it);
	_impl->saveLoops();
	Q_EMIT loopsChanged();
	return true;
}

} // namespace Ayu::Mcp
