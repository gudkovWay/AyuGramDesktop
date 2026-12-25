#include "ayu/features/tern_handoff.h"

#include "ayu/features/telegram_mcp_policy.h"
#include "ayu/features/tern_handoff_core.h"

#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_inner_widget.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/view/history_view_list_widget.h"
#include "main/main_session.h"
#include "ui/image/image.h"
#include "window/window_session_controller.h"

#include <QtCore/QBuffer>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtGui/QImage>

#include <algorithm>
#include <memory>

namespace Ayu::TernHandoff {
namespace {

bool IsNeverPeer(const PeerData *peer) {
	if (!peer) {
		return true;
	}
	if (peer->isNotificationsUser()
		|| peer->id == PeerData::kServiceNotificationsId) {
		return true;
	}
	if (peer->isUser() && peerToUser(peer->id) == UserId(Ayu::Mcp::kTelegramServiceUserId)) {
		return true;
	}
	return false;
}

QString ResolveForwardedSenderName(not_null<HistoryItem*> item) {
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

QString BuildItemDeepLink(not_null<PeerData*> peer, qint64 msgId, qint64 topicRootId) {
	const bool isChannel = peer->isChannel();
	const bool isUser = peer->isUser();
	return BuildTgDeepLink(
		isChannel,
		isChannel ? peerToChannel(peer->id).bare : 0,
		isUser,
		isUser ? peerToUser(peer->id).bare : 0,
		peer->isChat() ? peerToChat(peer->id).bare : 0,
		peer->username(),
		msgId,
		topicRootId);
}

bool IsImageDocument(not_null<DocumentData*> doc) {
	const auto mime = doc->mimeString().trimmed().toLower();
	if (mime.startsWith(QStringLiteral("image/"))) {
		return true;
	}
	const auto ext = QFileInfo(doc->filename()).suffix().toLower();
	return ext == QStringLiteral("png")
		|| ext == QStringLiteral("jpg")
		|| ext == QStringLiteral("jpeg")
		|| ext == QStringLiteral("webp");
}

QString GuessImageMime(const QString &fileName, const QString &fallback) {
	const auto ext = QFileInfo(fileName).suffix().toLower();
	if (ext == QStringLiteral("png")) return QStringLiteral("image/png");
	if (ext == QStringLiteral("webp")) return QStringLiteral("image/webp");
	if (ext == QStringLiteral("jpg") || ext == QStringLiteral("jpeg")) return QStringLiteral("image/jpeg");
	return fallback.isEmpty() ? QStringLiteral("image/jpeg") : fallback;
}

struct PendingPhotoHandle {
	FullMsgId fullId;
	std::shared_ptr<Data::PhotoMedia> view;
	QString fileName;
};

void DispatchResolvedBundle(
		base::weak_ptr<Window::SessionController> weakController,
		not_null<Main::Session*> session,
		PeerId peerId,
		std::vector<FullMsgId> orderedIds,
		std::vector<PendingPhotoHandle> photoHandles,
		Fn<void()> clearSelected) {
	const auto controller = weakController.get();
	if (!controller) {
		return;
	}
	const auto peer = session->data().peerLoaded(peerId);
	if (!peer || IsNeverPeer(peer)) {
		controller->showToast(QString::fromUtf8("Заблокировано политикой безопасности (777000)"));
		return;
	}

	BundleBuildInput buildInput;
	buildInput.chatId = QString::number(peer->id.value);
	buildInput.peerId = static_cast<qint64>(peer->id.value);
	buildInput.peerTitle = peer->name();
	buildInput.tainted = false;

	std::vector<BundleAttachmentInput> attachments;
	qint64 anchorMsgId = 0;
	qint64 anchorTopicRootId = 0;

	const auto selfPeerId = session->userPeerId();

	for (const auto &fullId : orderedIds) {
		const auto item = session->data().message(fullId);
		if (!item) {
			continue;
		}
		const auto from = item->from();
		if (IsNeverPeer(from)) {
			continue;
		}
		if (const auto origSender = item->originalSender(); origSender && IsNeverPeer(origSender)) {
			continue;
		}
		const auto forwardedName = ResolveForwardedSenderName(item);
		if (from->id != selfPeerId || !forwardedName.isEmpty()) {
			buildInput.tainted = true;
		}

		if (anchorMsgId == 0) {
			anchorMsgId = static_cast<qint64>(item->id.bare);
			anchorTopicRootId = static_cast<qint64>(item->topicRootId().bare);
		}

		BundleMessageInput row;
		row.msgId = static_cast<qint64>(item->id.bare);
		row.dateSecs = static_cast<qint64>(item->date());
		row.authorId = static_cast<qint64>(from->id.value);
		row.senderName = from->name();
		row.forwardedFromName = forwardedName;
		const auto replyId = item->replyToId();
		if (replyId && replyId != item->topicRootId()) {
			row.replyToMsgId = static_cast<qint64>(replyId.bare);
		}
		row.topicRootId = static_cast<qint64>(item->topicRootId().bare);
		row.text = item->originalText().text;
		row.isPinned = item->isPinned();
		row.fromSelf = item->out();

		if (const auto media = item->media()) {
			if (const auto photo = media->photo()) {
				row.mediaType = QStringLiteral("photo");
				const auto fileName = QStringLiteral("telegram_%1_%2.jpg")
					.arg(peer->id.value)
					.arg(item->id.bare);
				row.mediaFileName = fileName;
				if (item->allowsForward() && int(attachments.size()) < kMaxHandoffAttachments) {
					std::shared_ptr<Data::PhotoMedia> view;
					for (const auto &h : photoHandles) {
						if (h.fullId == fullId) {
							view = h.view;
							break;
						}
					}
					if (!view) {
						view = photo->createMediaView();
					}
					QByteArray rawBytes = view->imageBytes(Data::PhotoSize::Large);
					QString mime = QStringLiteral("image/jpeg");
					QString attName = fileName;
					if (rawBytes.isEmpty()) {
						if (const auto *largeImg = view->image(Data::PhotoSize::Large)) {
							const auto qimg = largeImg->original();
							if (!qimg.isNull()) {
								QBuffer buf(&rawBytes);
								buf.open(QIODevice::WriteOnly);
								if (qimg.save(&buf, "PNG")) {
									mime = QStringLiteral("image/png");
									attName = QStringLiteral("telegram_%1_%2.png")
										.arg(peer->id.value)
										.arg(item->id.bare);
								}
							}
						}
					} else if (rawBytes.startsWith(QByteArray("\x89PNG", 4))) {
						mime = QStringLiteral("image/png");
						attName = QStringLiteral("telegram_%1_%2.png")
							.arg(peer->id.value)
							.arg(item->id.bare);
					}
					if (!rawBytes.isEmpty() && rawBytes.size() <= kMaxHandoffAttachmentBytes) {
						attachments.push_back(BundleAttachmentInput{
							.fileName = attName,
							.mimeType = mime,
							.inlineBytes = std::move(rawBytes),
						});
					}
				}
			} else if (const auto doc = media->document()) {
				row.mediaFileName = doc->filename();
				if (doc->sticker()) {
					row.mediaType = QStringLiteral("sticker");
				} else if (doc->isVideoFile() || doc->isAnimation()) {
					row.mediaType = QStringLiteral("video");
				} else {
					row.mediaType = QStringLiteral("document");
				}
				if (item->allowsForward()
					&& !doc->forbidsFileSave()
					&& IsImageDocument(doc)
					&& int(attachments.size()) < kMaxHandoffAttachments) {
					const auto cachedPath = doc->filepath(true);
					const auto fi = QFileInfo(cachedPath);
					if (!cachedPath.isEmpty()
						&& fi.exists()
						&& fi.isFile()
						&& fi.size() > 0
						&& fi.size() <= kMaxHandoffAttachmentBytes) {
						const auto name = doc->filename().trimmed().isEmpty()
							? fi.fileName()
							: doc->filename().trimmed();
						attachments.push_back(BundleAttachmentInput{
							.fileName = name,
							.mimeType = GuessImageMime(name, doc->mimeString()),
							.filePath = cachedPath,
						});
					}
				}
			}
		}

		buildInput.messages.push_back(std::move(row));
	}

	if (buildInput.messages.empty()) {
		controller->showToast(QString::fromUtf8("Нет доступных сообщений для отправки в Tern"));
		return;
	}

	buildInput.tgLink = BuildItemDeepLink(peer, anchorMsgId, anchorTopicRootId);
	const auto built = BuildTgBundlePayload(buildInput);
	const int msgCount = built.includedMessages;

	PostHandoffAsync(
		DefaultIngestSocketPath(),
		built.handoffJson,
		std::move(attachments),
		[weakController, msgCount, clearSelected = std::move(clearSelected)](HandoffUploadResult res) {
			const auto ctrl = weakController.get();
			if (!ctrl) {
				return;
			}
			if (!res.ok) {
				ctrl->showToast(QString::fromUtf8("Tern недоступен: %1").arg(res.error));
				return;
			}
			const auto toast = (res.uploadedAttachments > 0)
				? QString::fromUtf8("Отправлено в Tern · %1 сообщ. · %2 фото")
					.arg(msgCount)
					.arg(res.uploadedAttachments)
				: QString::fromUtf8("Отправлено в Tern · %1 сообщ.")
					.arg(msgCount);
			ctrl->showToast(toast);
			if (clearSelected) {
				clearSelected();
			}
		},
		nullptr,
		10000);
}

} // namespace

void SendMessagesToTern(
		not_null<Window::SessionController*> controller,
		const MessageIdsList &ids,
		Fn<void()> clearSelected) {
	if (ids.empty()) {
		return;
	}
	const auto session = &controller->session();
	std::vector<not_null<HistoryItem*>> items;
	items.reserve(ids.size());
	for (const auto &fullId : ids) {
		if (const auto item = session->data().message(fullId)) {
			items.push_back(item);
		}
	}
	if (items.empty()) {
		return;
	}
	std::sort(items.begin(), items.end(), [](not_null<HistoryItem*> a, not_null<HistoryItem*> b) {
		return a->id < b->id;
	});

	const auto peer = items.front()->history()->peer;
	if (IsNeverPeer(peer)) {
		controller->showToast(QString::fromUtf8("Заблокировано политикой безопасности (777000)"));
		return;
	}

	std::vector<FullMsgId> orderedIds;
	orderedIds.reserve(items.size());
	std::vector<PendingPhotoHandle> photoHandles;
	bool needPhotoWait = false;

	for (const auto item : items) {
		orderedIds.push_back(item->fullId());
		if (item->allowsForward()) {
			if (const auto media = item->media()) {
				if (const auto photo = media->photo()) {
					auto view = photo->createMediaView();
					if (view->imageBytes(Data::PhotoSize::Large).isEmpty()
						&& !view->image(Data::PhotoSize::Large)
						&& !photo->failed(Data::PhotoSize::Large)) {
						view->wanted(Data::PhotoSize::Large, Data::FileOrigin(item->fullId()));
						needPhotoWait = true;
					}
					photoHandles.push_back(PendingPhotoHandle{
						.fullId = item->fullId(),
						.view = std::move(view),
					});
				}
			}
		}
	}

	const auto weakController = base::make_weak(controller);
	const auto peerId = peer->id;

	if (!needPhotoWait) {
		DispatchResolvedBundle(
			weakController,
			session,
			peerId,
			std::move(orderedIds),
			std::move(photoHandles),
			std::move(clearSelected));
		return;
	}

	// Non-blocking brief preload (up to 2.5s) for uncached full-res photos so we
	// never raster-crush into thumbnails when a selected image is still loading.
	struct WaitState {
		std::vector<FullMsgId> orderedIds;
		std::vector<PendingPhotoHandle> photoHandles;
		Fn<void()> clearSelected;
		rpl::lifetime lifetime;
		bool dispatched = false;
	};
	auto state = std::make_shared<WaitState>();
	state->orderedIds = std::move(orderedIds);
	state->photoHandles = std::move(photoHandles);
	state->clearSelected = std::move(clearSelected);

	const auto finish = [weakController, session, peerId, state] {
		if (state->dispatched) {
			return;
		}
		state->dispatched = true;
		state->lifetime.destroy();
		DispatchResolvedBundle(
			weakController,
			session,
			peerId,
			std::move(state->orderedIds),
			std::move(state->photoHandles),
			std::move(state->clearSelected));
	};

	const auto allReady = [state] {
		for (const auto &h : state->photoHandles) {
			if (!h.view) continue;
			if (h.view->imageBytes(Data::PhotoSize::Large).isEmpty()
				&& !h.view->image(Data::PhotoSize::Large)
				&& !h.view->owner()->failed(Data::PhotoSize::Large)) {
				return false;
			}
		}
		return true;
	};

	session->downloaderTaskFinished(
	) | rpl::on_next([allReady, finish] {
		if (allReady()) {
			finish();
		}
	}, state->lifetime);

	QTimer::singleShot(2500, [finish] {
		finish();
	});
}

void SendSelectedToTern(
		not_null<HistoryInner*> widget,
		Fn<void()> clearSelected) {
	const auto items = widget->getSelectedItems();
	if (items.empty()) {
		return;
	}
	const auto controller = widget->session().tryResolveWindow();
	if (!controller) {
		return;
	}
	SendMessagesToTern(controller, items, std::move(clearSelected));
}

void SendSelectedToTern(
		not_null<HistoryView::ListWidget*> widget,
		Fn<void()> clearSelected) {
	const auto items = widget->getSelectedIds();
	if (items.empty()) {
		return;
	}
	const auto controller = widget->session().tryResolveWindow();
	if (!controller) {
		return;
	}
	SendMessagesToTern(controller, items, std::move(clearSelected));
}

} // namespace Ayu::TernHandoff
