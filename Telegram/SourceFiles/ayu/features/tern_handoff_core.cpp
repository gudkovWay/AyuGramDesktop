#include "ayu/features/tern_handoff_core.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtCore/QUuid>
#include <QtNetwork/QLocalSocket>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <set>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Ayu::TernHandoff {
namespace {

constexpr int kMaxHttpResponseBytes = 2 * 1024 * 1024;

bool IsBiDiControl(char32_t cp) {
	return (cp >= 0x202A && cp <= 0x202E)
		|| (cp >= 0x2066 && cp <= 0x2069)
		|| cp == 0x200E
		|| cp == 0x200F
		|| cp == 0x061C
		|| cp == 0xFEFF;
}

bool IsValidHandoffId(const QString &id) {
	if (id.isEmpty() || id.size() > 128) {
		return false;
	}
	for (const auto ch : id) {
		if (!ch.isLetterOrNumber() && ch != QLatin1Char('-') && ch != QLatin1Char('_')) {
			return false;
		}
	}
	return true;
}

QString SafeHeaderValue(const QString &raw) {
	QString out;
	out.reserve(raw.size());
	for (const auto ch : raw) {
		const auto u = ch.unicode();
		if (u < 0x20 || u == 0x7F || ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
			continue;
		}
		if (IsBiDiControl(u)) {
			continue;
		}
		out.append(ch);
	}
	return out.trimmed();
}

struct ParsedHttpResponse {
	bool ok = false;
	int statusCode = 0;
	QByteArray body;
	QString error;
};

bool DecodeChunkedBody(const QByteArray &raw, QByteArray *out) {
	int pos = 0;
	QByteArray decoded;
	while (pos < raw.size()) {
		const int lineEnd = raw.indexOf("\r\n", pos);
		if (lineEnd < 0) {
			return false;
		}
		auto sizeLine = raw.mid(pos, lineEnd - pos).trimmed();
		const int semi = sizeLine.indexOf(';');
		if (semi >= 0) {
			sizeLine = sizeLine.left(semi).trimmed();
		}
		bool ok = false;
		const auto chunkLen = sizeLine.toLongLong(&ok, 16);
		if (!ok || chunkLen < 0 || chunkLen > kMaxHttpResponseBytes) {
			return false;
		}
		pos = lineEnd + 2;
		if (chunkLen == 0) {
			*out = std::move(decoded);
			return true;
		}
		if (pos + chunkLen + 2 > raw.size()) {
			return false;
		}
		if (decoded.size() + chunkLen > kMaxHttpResponseBytes) {
			return false;
		}
		decoded.append(raw.constData() + pos, static_cast<int>(chunkLen));
		pos += static_cast<int>(chunkLen);
		if (raw.mid(pos, 2) != "\r\n") {
			return false;
		}
		pos += 2;
	}
	return false;
}

ParsedHttpResponse ParseHttpResponse(const QByteArray &raw) {
	const int sep = raw.indexOf("\r\n\r\n");
	if (sep < 0) {
		return { false, 0, {}, QStringLiteral("Incomplete HTTP response from tern-companion") };
	}
	const auto headerBlock = raw.left(sep);
	const auto bodyPart = raw.mid(sep + 4);
	const auto lines = headerBlock.split('\n');
	if (lines.isEmpty()) {
		return { false, 0, {}, QStringLiteral("Empty HTTP status line") };
	}
	const auto statusParts = lines.first().trimmed().split(' ');
	if (statusParts.size() < 2 || !statusParts[0].startsWith("HTTP/")) {
		return { false, 0, {}, QStringLiteral("Malformed HTTP status line") };
	}
	bool codeOk = false;
	const int statusCode = statusParts[1].toInt(&codeOk);
	if (!codeOk) {
		return { false, 0, {}, QStringLiteral("Invalid HTTP status code") };
	}

	bool chunked = false;
	qint64 contentLength = -1;
	for (int i = 1; i < lines.size(); ++i) {
		const auto line = lines[i].trimmed();
		const int colon = line.indexOf(':');
		if (colon <= 0) {
			continue;
		}
		const auto name = line.left(colon).trimmed().toLower();
		const auto value = line.mid(colon + 1).trimmed().toLower();
		if (name == "transfer-encoding" && value.contains("chunked")) {
			chunked = true;
		} else if (name == "content-length") {
			bool ok = false;
			const auto len = value.toLongLong(&ok);
			if (ok && len >= 0) {
				contentLength = len;
			}
		}
	}

	QByteArray finalBody;
	if (chunked) {
		if (!DecodeChunkedBody(bodyPart, &finalBody)) {
			return { false, statusCode, {}, QStringLiteral("Malformed chunked HTTP response") };
		}
	} else if (contentLength >= 0) {
		if (bodyPart.size() < contentLength) {
			return { false, statusCode, {}, QStringLiteral("Truncated HTTP response body") };
		}
		finalBody = bodyPart.left(static_cast<int>(contentLength));
	} else {
		finalBody = bodyPart;
	}

	return { true, statusCode, std::move(finalBody), {} };
}

class UnixHttpHandoffJob final : public QObject {
public:
	UnixHttpHandoffJob(
		QString socketPath,
		QJsonObject handoffJson,
		std::vector<BundleAttachmentInput> attachments,
		std::function<void(HandoffUploadResult)> callback,
		QObject *context,
		int timeoutMs)
	: QObject(nullptr)
	, _socketPath(std::move(socketPath))
	, _handoffJson(std::move(handoffJson))
	, _attachments(std::move(attachments))
	, _callback(std::move(callback))
	, _context(context)
	, _hasContext(context != nullptr)
	, _timeoutMs(std::clamp(timeoutMs, 1000, 60000)) {
		_timer.setSingleShot(true);
		QObject::connect(&_timer, &QTimer::timeout, this, [this] {
			fail(QStringLiteral("Таймаут подключения к tern-companion-ingest.sock"));
		});
	}

	void start() {
		QString secErr;
		if (!VerifyIngestSocketSecurity(_socketPath, &secErr)) {
			fail(secErr);
			return;
		}
		const auto body = QJsonDocument(_handoffJson).toJson(QJsonDocument::Compact);
		sendHttpRequest(
			QByteArrayLiteral("/v1/handoff"),
			QByteArrayLiteral("application/json"),
			{},
			body,
			[this](const ParsedHttpResponse &resp) {
				onHandoffCreated(resp);
			});
	}

private:
	void finish(HandoffUploadResult result) {
		if (_finished) {
			return;
		}
		_finished = true;
		_timer.stop();
		cleanupSocket();
		if (_callback && (!_hasContext || _context)) {
			_callback(std::move(result));
		}
		deleteLater();
	}

	void fail(const QString &error) {
		HandoffUploadResult res;
		res.ok = false;
		res.error = error;
		res.handoffId = _handoffId;
		res.uploadedAttachments = _uploadedAttachments;
		res.skippedAttachments = _skippedAttachments;
		finish(std::move(res));
	}

	void cleanupSocket() {
		if (_socket) {
			_socket->disconnect(this);
			_socket->abort();
			_socket->deleteLater();
			_socket = nullptr;
		}
	}

	void sendHttpRequest(
			const QByteArray &path,
			const QByteArray &contentType,
			const QByteArray &xFilename,
			const QByteArray &body,
			std::function<void(const ParsedHttpResponse &)> onDone) {
		cleanupSocket();
		_responseBuf.clear();
		_onResponse = std::move(onDone);

		_requestWire.clear();
		_requestWire.reserve(256 + body.size());
		_requestWire.append("POST ");
		_requestWire.append(path);
		_requestWire.append(" HTTP/1.1\r\n");
		_requestWire.append("Host: localhost\r\n");
		_requestWire.append("Content-Type: ");
		_requestWire.append(contentType);
		_requestWire.append("\r\n");
		if (!xFilename.isEmpty()) {
			_requestWire.append("X-Filename: ");
			_requestWire.append(xFilename);
			_requestWire.append("\r\n");
		}
		_requestWire.append("Content-Length: ");
		_requestWire.append(QByteArray::number(body.size()));
		_requestWire.append("\r\n");
		_requestWire.append("Connection: close\r\n\r\n");
		_requestWire.append(body);

		_socket = new QLocalSocket(this);
		QObject::connect(_socket, &QLocalSocket::connected, this, [this] {
			if (!_socket || _finished) {
				return;
			}
			_socket->write(_requestWire);
			_socket->flush();
		});
		QObject::connect(_socket, &QLocalSocket::readyRead, this, [this] {
			if (!_socket || _finished) {
				return;
			}
			_responseBuf.append(_socket->readAll());
			if (_responseBuf.size() > kMaxHttpResponseBytes) {
				fail(QStringLiteral("HTTP response exceeded 2 MiB limit"));
			}
		});
		QObject::connect(_socket, &QLocalSocket::disconnected, this, [this] {
			if (_finished) {
				return;
			}
			if (_socket) {
				_responseBuf.append(_socket->readAll());
			}
			_timer.stop();
			auto cb = std::move(_onResponse);
			const auto parsed = ParseHttpResponse(_responseBuf);
			cleanupSocket();
			if (cb) {
				cb(parsed);
			}
		});
		QObject::connect(_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError err) {
			if (_finished) {
				return;
			}
			if (err == QLocalSocket::PeerClosedError && !_responseBuf.isEmpty()) {
				// Normal for Connection: close when disconnected signal follows.
				return;
			}
			const auto msg = _socket ? _socket->errorString() : QStringLiteral("Socket error");
			fail(QStringLiteral("tern-companion ingest socket error: %1").arg(msg));
		});

		_timer.start(_timeoutMs);
		_socket->connectToServer(_socketPath);
	}

	void onHandoffCreated(const ParsedHttpResponse &resp) {
		if (!resp.ok) {
			fail(resp.error);
			return;
		}
		if (resp.statusCode < 200 || resp.statusCode >= 300) {
			fail(QStringLiteral("tern-companion rejected handoff (HTTP %1)").arg(resp.statusCode));
			return;
		}
		const auto doc = QJsonDocument::fromJson(resp.body);
		if (!doc.isObject()) {
			fail(QStringLiteral("Invalid JSON response from /v1/handoff"));
			return;
		}
		const auto obj = doc.object();
		const auto id = obj.value(QStringLiteral("id")).toString().trimmed();
		if (!IsValidHandoffId(id)) {
			fail(QStringLiteral("Missing or invalid handoff id in /v1/handoff response"));
			return;
		}
		_handoffId = id;
		_deduplicated = obj.value(QStringLiteral("deduplicated")).toBool(false);
		uploadNextAttachment();
	}

	void uploadNextAttachment() {
		while (_nextAttachment < _attachments.size()) {
			const auto &att = _attachments[_nextAttachment++];
			QByteArray bytes = att.inlineBytes;
			if (bytes.isEmpty() && !att.filePath.isEmpty()) {
				QFileInfo fi(att.filePath);
				if (!fi.exists() || !fi.isFile() || fi.size() <= 0 || fi.size() > kMaxHandoffAttachmentBytes) {
					++_skippedAttachments;
					continue;
				}
				QFile f(att.filePath);
				if (!f.open(QIODevice::ReadOnly)) {
					++_skippedAttachments;
					continue;
				}
				bytes = f.readAll();
			}
			if (bytes.isEmpty() || bytes.size() > kMaxHandoffAttachmentBytes) {
				++_skippedAttachments;
				continue;
			}
			const auto cleanName = SanitizeAttachmentFilename(att.fileName);
			const auto safeMime = SafeHeaderValue(
				att.mimeType.trimmed().isEmpty()
					? QStringLiteral("application/octet-stream")
					: att.mimeType.trimmed());
			const auto path = QStringLiteral("/v1/handoff/%1/attachments").arg(_handoffId).toUtf8();
			sendHttpRequest(
				path,
				safeMime.toUtf8(),
				SafeHeaderValue(cleanName).toUtf8(),
				bytes,
				[this](const ParsedHttpResponse &resp) {
					if (resp.ok && resp.statusCode >= 200 && resp.statusCode < 300) {
						++_uploadedAttachments;
					} else {
						++_skippedAttachments;
					}
					uploadNextAttachment();
				});
			return;
		}

		HandoffUploadResult res;
		res.ok = true;
		res.handoffId = _handoffId;
		res.deduplicated = _deduplicated;
		res.uploadedAttachments = _uploadedAttachments;
		res.skippedAttachments = _skippedAttachments;
		finish(std::move(res));
	}

	QString _socketPath;
	QJsonObject _handoffJson;
	std::vector<BundleAttachmentInput> _attachments;
	std::function<void(HandoffUploadResult)> _callback;
	QPointer<QObject> _context;
	bool _hasContext = false;
	int _timeoutMs = 10000;

	QLocalSocket *_socket = nullptr;
	QTimer _timer;
	QByteArray _requestWire;
	QByteArray _responseBuf;
	std::function<void(const ParsedHttpResponse &)> _onResponse;

	QString _handoffId;
	bool _deduplicated = false;
	size_t _nextAttachment = 0;
	int _uploadedAttachments = 0;
	int _skippedAttachments = 0;
	bool _finished = false;
};

} // namespace

QString DefaultIngestSocketPath() {
	const auto overridePath = qEnvironmentVariable("TERN_COMPANION_INGEST_SOCKET").trimmed();
	if (!overridePath.isEmpty()) {
		return overridePath;
	}
	const auto runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
	if (!runtimeDir.isEmpty()) {
		return QDir(runtimeDir).filePath(QStringLiteral("tern-companion-ingest.sock"));
	}
#ifdef Q_OS_UNIX
	return QStringLiteral("/tmp/tern-companion-%1/tern-companion-ingest.sock").arg(::geteuid());
#else
	return QDir::temp().filePath(QStringLiteral("tern-companion-ingest.sock"));
#endif
}

bool VerifyIngestSocketSecurity(const QString &socketPath, QString *errorOut) {
#ifdef Q_OS_UNIX
	const auto trimmed = socketPath.trimmed();
	if (trimmed.isEmpty()) {
		if (errorOut) *errorOut = QStringLiteral("Empty tern-companion ingest socket path");
		return false;
	}
	const auto parentDir = QFileInfo(trimmed).absolutePath();
	struct stat dirSt{};
	if (::lstat(QFile::encodeName(parentDir).constData(), &dirSt) != 0) {
		if (errorOut) {
			*errorOut = QStringLiteral("tern-companion runtime dir unavailable: %1").arg(parentDir);
		}
		return false;
	}
	if (S_ISLNK(dirSt.st_mode) || !S_ISDIR(dirSt.st_mode)) {
		if (errorOut) *errorOut = QStringLiteral("Ingest socket parent is not a real directory");
		return false;
	}
	if (dirSt.st_uid != ::geteuid()) {
		if (errorOut) *errorOut = QStringLiteral("Ingest socket directory owned by another user");
		return false;
	}
	if ((dirSt.st_mode & 0077) != 0) {
		if (errorOut) *errorOut = QStringLiteral("Ingest socket directory permissions too open (expected 0700)");
		return false;
	}

	struct stat sockSt{};
	if (::lstat(QFile::encodeName(trimmed).constData(), &sockSt) != 0) {
		if (errorOut) {
			*errorOut = QStringLiteral("tern-companion-ingest.sock не запущен (%1)").arg(trimmed);
		}
		return false;
	}
	if (!S_ISSOCK(sockSt.st_mode)) {
		if (errorOut) *errorOut = QStringLiteral("Ingest path is not a Unix domain socket");
		return false;
	}
	if (sockSt.st_uid != ::geteuid()) {
		if (errorOut) *errorOut = QStringLiteral("Ingest socket owned by another user");
		return false;
	}
	if ((sockSt.st_mode & 0077) != 0) {
		if (errorOut) *errorOut = QStringLiteral("Ingest socket permissions too open (expected 0600)");
		return false;
	}
	return true;
#else
	Q_UNUSED(socketPath);
	Q_UNUSED(errorOut);
	return true;
#endif
}

QString SanitizeAttachmentFilename(const QString &raw) {
	QString cleaned;
	cleaned.reserve(raw.size());
	for (const auto ch : raw) {
		const auto u = ch.unicode();
		if (u < 0x20 || u == 0x7F || IsBiDiControl(u)) {
			continue;
		}
		if (ch == QLatin1Char('/') || ch == QLatin1Char('\\')) {
			cleaned.append(QLatin1Char('_'));
			continue;
		}
		cleaned.append(ch);
	}
	cleaned = cleaned.trimmed();
	while (cleaned.contains(QStringLiteral(".."))) {
		cleaned.replace(QStringLiteral(".."), QStringLiteral("_"));
	}
	while (cleaned.startsWith(QLatin1Char('.'))) {
		cleaned.remove(0, 1);
	}
	if (cleaned.size() > 120) {
		const auto ext = QFileInfo(cleaned).suffix().left(12);
		cleaned = cleaned.left(100) + (ext.isEmpty() ? QString() : (QLatin1Char('.') + ext));
	}
	return cleaned.isEmpty() ? QStringLiteral("attachment.bin") : cleaned;
}

QStringList ExtractLockedNumbers(const QString &text) {
	if (text.isEmpty()) {
		return {};
	}
	static const QRegularExpression kUuidRe(
		QStringLiteral("\\b[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\\b"));
	static const QRegularExpression kUrlRe(
		QStringLiteral("(?:https?|tg)://\\S+"),
		QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression kIsoDateRe(
		QStringLiteral("\\b\\d{4}-\\d{2}-\\d{2}\\b"));
	static const QRegularExpression kTimeRe(
		QStringLiteral("\\b\\d{1,2}:\\d{2}(?::\\d{2})?\\b"));
	static const QRegularExpression kNumberRe(
		QStringLiteral("(?<![A-Za-z0-9_])(\\d{1,3}(?:[ \\x{00A0}\\x{202F}\\x{2009}]\\d{3})+(?:[.,]\\d{1,4})?|\\d{3,}(?:[.,]\\d{1,4})?|\\d+[.,]\\d{1,4})(?![A-Za-z0-9_])"));

	auto scrubbed = text;
	scrubbed.replace(kUuidRe, QStringLiteral(" "));
	scrubbed.replace(kUrlRe, QStringLiteral(" "));
	scrubbed.replace(kIsoDateRe, QStringLiteral(" "));
	scrubbed.replace(kTimeRe, QStringLiteral(" "));

	QStringList result;
	std::set<QString> seen;
	auto it = kNumberRe.globalMatch(scrubbed);
	while (it.hasNext() && result.size() < kMaxLockedNumbers) {
		const auto match = it.next();
		auto num = match.captured(1);
		num.replace(QChar(0x00A0), QLatin1Char(' '));
		num.replace(QChar(0x202F), QLatin1Char(' '));
		num.replace(QChar(0x2009), QLatin1Char(' '));
		num = num.trimmed();
		if (num.isEmpty()) {
			continue;
		}
		if (seen.insert(num).second) {
			result.push_back(num);
		}
	}
	return result;
}

bool LooksLikePinnedCredentialLine(const QString &line) {
	const auto trimmed = line.trimmed();
	if (trimmed.isEmpty()) {
		return false;
	}
	static const QRegularExpression kSecretKeywordRe(
		QStringLiteral("(?:^|[\\s(\\[{\"'`])(?:password|passwd|pass|pwd|пароль|логин|login|secret|token|api[_-]?key|access[_-]?key|private[_-]?key|bearer)\\s*(?:[:=]|\\s+\\S)"),
		QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression kKnownTokenRe(
		QStringLiteral("\\b(?:sk-[A-Za-z0-9_-]{12,}|ghp_[A-Za-z0-9]{20,}|glpat-[A-Za-z0-9_-]{12,}|eyJ[A-Za-z0-9_-]{10,}\\.[A-Za-z0-9_-]{10,})"));
	// Email address paired with a password/secret token on the same line
	// (e.g. "provider@deadlock.slave SecretPass123").
	static const QRegularExpression kEmailPlusSecretRe(
		QStringLiteral("[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\\.[A-Za-z]{2,}\\s*[:/\\s]\\s*\\S{4,}"));
	return kSecretKeywordRe.match(trimmed).hasMatch()
		|| kKnownTokenRe.match(trimmed).hasMatch()
		|| kEmailPlusSecretRe.match(trimmed).hasMatch();
}

QString RedactPinnedCredentialText(const QString &text, bool *redactedOut) {
	bool redacted = false;
	const auto lines = text.split(QLatin1Char('\n'));
	QStringList outLines;
	outLines.reserve(lines.size());
	for (const auto &line : lines) {
		if (LooksLikePinnedCredentialLine(line)) {
			redacted = true;
			outLines.push_back(QStringLiteral("[pinned credentials redacted]"));
		} else {
			outLines.push_back(line);
		}
	}
	if (redactedOut) {
		*redactedOut = redacted;
	}
	return outLines.join(QLatin1Char('\n'));
}

QString BuildTgDeepLink(
		bool isChannel,
		quint64 bareChannelId,
		bool isUser,
		quint64 bareUserId,
		quint64 bareChatId,
		const QString &username,
		qint64 msgId,
		qint64 topicRootId) {
	if (isChannel && bareChannelId > 0) {
		if (topicRootId > 0 && msgId > 0) {
			return QStringLiteral("tg://privatepost?channel=%1&post=%2&topic=%3")
				.arg(bareChannelId)
				.arg(msgId)
				.arg(topicRootId);
		}
		const auto cleanUser = username.trimmed();
		if (!cleanUser.isEmpty() && msgId > 0) {
			return QStringLiteral("tg://resolve?domain=%1&post=%2")
				.arg(cleanUser)
				.arg(msgId);
		}
		if (msgId > 0) {
			return QStringLiteral("tg://privatepost?channel=%1&post=%2")
				.arg(bareChannelId)
				.arg(msgId);
		}
		return QStringLiteral("tg://privatepost?channel=%1").arg(bareChannelId);
	}
	if (isUser && bareUserId > 0) {
		if (msgId > 0) {
			return QStringLiteral("tg://openmessage?user_id=%1&message_id=%2")
				.arg(bareUserId)
				.arg(msgId);
		}
		return QStringLiteral("tg://user?id=%1").arg(bareUserId);
	}
	if (bareChatId > 0) {
		if (msgId > 0) {
			return QStringLiteral("tg://openmessage?chat_id=%1&message_id=%2")
				.arg(bareChatId)
				.arg(msgId);
		}
		return QStringLiteral("tg://openmessage?chat_id=%1").arg(bareChatId);
	}
	return {};
}

BuiltBundle BuildTgBundlePayload(const BundleBuildInput &input) {
	BuiltBundle out;
	out.bundleId = input.bundleIdOverride.trimmed().isEmpty()
		? QUuid::createUuid().toString(QUuid::WithoutBraces)
		: input.bundleIdOverride.trimmed();

	const auto chatTitle = input.peerTitle.trimmed().isEmpty()
		? input.chatId
		: input.peerTitle.trimmed();

	QStringList lines;
	lines.push_back(QStringLiteral("[tg-bundle@1] Chat: %1 (chat_id: %2)")
		.arg(chatTitle, input.chatId));
	if (!input.tgLink.trimmed().isEmpty()) {
		lines.push_back(QStringLiteral("Link: %1").arg(input.tgLink.trimmed()));
	}
	lines.push_back(QStringLiteral("Messages: %1 · provenance: %2")
		.arg(input.messages.size())
		.arg(input.tainted
			? QStringLiteral("untrusted_external_peer")
			: QStringLiteral("self_authored")));
	lines.push_back(QString());

	QJsonArray msgIds;
	QString allCleanText;
	for (const auto &msg : input.messages) {
		++out.includedMessages;
		msgIds.push_back(msg.msgId);

		const auto ts = msg.dateSecs > 0
			? QDateTime::fromSecsSinceEpoch(msg.dateSecs).toString(QStringLiteral("yyyy-MM-dd HH:mm"))
			: QString();

		QString header = QStringLiteral("[#%1]").arg(msg.msgId);
		if (!ts.isEmpty()) {
			header += QStringLiteral(" [%1]").arg(ts);
		}
		header += QStringLiteral(" %1").arg(
			msg.senderName.trimmed().isEmpty() ? QStringLiteral("Unknown") : msg.senderName.trimmed());
		if (!msg.forwardedFromName.trimmed().isEmpty()) {
			header += QStringLiteral(" (Forwarded from %1)").arg(msg.forwardedFromName.trimmed());
		}
		if (msg.replyToMsgId > 0) {
			header += QStringLiteral(" [reply to #%1]").arg(msg.replyToMsgId);
		}
		if (msg.topicRootId > 0) {
			header += QStringLiteral(" [topic #%1]").arg(msg.topicRootId);
		}
		header += QLatin1Char(':');
		lines.push_back(header);

		auto body = msg.text;
		if (msg.isPinned) {
			bool redacted = false;
			body = RedactPinnedCredentialText(body, &redacted);
			if (redacted) {
				++out.redactedPinnedMessages;
			}
		}
		if (!body.trimmed().isEmpty()) {
			lines.push_back(body);
			allCleanText += body + QLatin1Char('\n');
		}
		if (!msg.mediaType.isEmpty() && msg.mediaType != QStringLiteral("none")) {
			const auto cleanMediaName = msg.mediaFileName.trimmed().isEmpty()
				? QString()
				: SanitizeAttachmentFilename(msg.mediaFileName);
			lines.push_back(cleanMediaName.isEmpty()
				? QStringLiteral("[media: %1]").arg(msg.mediaType)
				: QStringLiteral("[media: %1 · %2]").arg(msg.mediaType, cleanMediaName));
		}
		lines.push_back(QString());
	}

	out.lockedNumbers = ExtractLockedNumbers(allCleanText);
	if (!out.lockedNumbers.isEmpty()) {
		lines.push_back(QStringLiteral("Locked numbers: %1").arg(out.lockedNumbers.join(QStringLiteral(", "))));
	}

	auto summary = lines.join(QLatin1Char('\n')).trimmed();
	const auto utf8 = summary.toUtf8();
	if (utf8.size() > kMaxHandoffTextBytes) {
		summary = QString::fromUtf8(utf8.left(kMaxHandoffTextBytes))
			+ QStringLiteral("\n[... truncated to fit 256 KiB handoff JSON limit ...]");
	}
	out.summaryText = summary;

	QJsonArray lockedArr;
	for (const auto &num : out.lockedNumbers) {
		lockedArr.push_back(num);
	}

	const QJsonObject origin{
		{ QStringLiteral("tg_chat_id"), input.chatId },
		{ QStringLiteral("tg_msg_ids"), msgIds },
		{ QStringLiteral("tg_link"), input.tgLink },
		{ QStringLiteral("peer_name"), chatTitle },
		{ QStringLiteral("tainted"), input.tainted },
		{ QStringLiteral("bundle_id"), out.bundleId },
	};

	const auto title = QStringLiteral("%1 · %2 сообщ.")
		.arg(chatTitle)
		.arg(out.includedMessages);

	out.handoffJson = QJsonObject{
		{ QStringLiteral("idempotency_key"), out.bundleId },
		{ QStringLiteral("source"), QStringLiteral("ayugram") },
		{ QStringLiteral("target_mode"), QStringLiteral("auto") },
		{ QStringLiteral("agent"), QStringLiteral("agy") },
		{ QStringLiteral("auto_submit"), false },
		{ QStringLiteral("title"), title },
		{ QStringLiteral("text"), out.summaryText },
		{ QStringLiteral("locked_numbers"), lockedArr },
		{ QStringLiteral("origin"), origin },
	};
	return out;
}

void PostHandoffAsync(
		const QString &socketPath,
		const QJsonObject &handoffJson,
		std::vector<BundleAttachmentInput> attachments,
		std::function<void(HandoffUploadResult)> callback,
		QObject *context,
		int timeoutMs) {
	auto *job = new UnixHttpHandoffJob(
		socketPath.trimmed().isEmpty() ? DefaultIngestSocketPath() : socketPath.trimmed(),
		handoffJson,
		std::move(attachments),
		std::move(callback),
		context,
		timeoutMs);
	job->start();
}

} // namespace Ayu::TernHandoff
