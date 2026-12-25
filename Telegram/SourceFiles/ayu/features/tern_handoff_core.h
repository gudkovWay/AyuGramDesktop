#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <cstdint>
#include <functional>
#include <vector>

namespace Ayu::TernHandoff {

inline constexpr qint64 kMaxHandoffAttachmentBytes = 8 * 1024 * 1024;
inline constexpr int kMaxHandoffTextBytes = 200 * 1024;
inline constexpr int kMaxLockedNumbers = 64;
inline constexpr int kMaxHandoffAttachments = 12;

struct BundleAttachmentInput {
	QString fileName;
	QString mimeType;
	QString filePath;
	QByteArray inlineBytes;
};

struct BundleMessageInput {
	qint64 msgId = 0;
	qint64 dateSecs = 0;
	qint64 authorId = 0;
	QString senderName;
	QString forwardedFromName;
	qint64 replyToMsgId = 0;
	qint64 topicRootId = 0;
	QString text;
	QString mediaType;
	QString mediaFileName;
	bool isPinned = false;
	bool fromSelf = false;
};

struct BundleBuildInput {
	QString chatId;
	qint64 peerId = 0;
	QString peerTitle;
	QString tgLink;
	bool tainted = true;
	std::vector<BundleMessageInput> messages;
	QString bundleIdOverride;
};

struct BuiltBundle {
	QString bundleId;
	QString summaryText;
	QStringList lockedNumbers;
	QJsonObject handoffJson;
	int includedMessages = 0;
	int redactedPinnedMessages = 0;
};

struct HandoffUploadResult {
	bool ok = false;
	QString handoffId;
	bool deduplicated = false;
	int uploadedAttachments = 0;
	int skippedAttachments = 0;
	QString error;
};

[[nodiscard]] QString DefaultIngestSocketPath();

// Fail-closed ownership and 0700/0600 permission check before connecting to
// $XDG_RUNTIME_DIR/tern-companion-ingest.sock.
[[nodiscard]] bool VerifyIngestSocketSecurity(
	const QString &socketPath,
	QString *errorOut = nullptr);

// Strips path separators, traversal, control characters, HTTP header newlines,
// and Unicode BiDi override/isolate characters.
[[nodiscard]] QString SanitizeAttachmentFilename(const QString &raw);

// Extracts verbatim numeric literals (preserving Russian thousand spaces like
// "184 639" and "150 000") while ignoring UUID hex chunks, URLs, and HH:MM times.
[[nodiscard]] QStringList ExtractLockedNumbers(const QString &text);

[[nodiscard]] bool LooksLikePinnedCredentialLine(const QString &line);
[[nodiscard]] QString RedactPinnedCredentialText(
	const QString &text,
	bool *redactedOut = nullptr);

[[nodiscard]] QString BuildTgDeepLink(
	bool isChannel,
	quint64 bareChannelId,
	bool isUser,
	quint64 bareUserId,
	quint64 bareChatId,
	const QString &username,
	qint64 msgId,
	qint64 topicRootId = 0);

[[nodiscard]] BuiltBundle BuildTgBundlePayload(const BundleBuildInput &input);

// Non-blocking HTTP/1.1-over-Unix-socket upload to tern-companion-ingest.sock
// (ZERO Bearer token):
//   1. POST /v1/handoff
//   2. POST /v1/handoff/{id}/attachments (raw bytes + Content-Type + X-Filename)
void PostHandoffAsync(
	const QString &socketPath,
	const QJsonObject &handoffJson,
	std::vector<BundleAttachmentInput> attachments,
	std::function<void(HandoffUploadResult)> callback,
	QObject *context = nullptr,
	int timeoutMs = 10000);

} // namespace Ayu::TernHandoff
