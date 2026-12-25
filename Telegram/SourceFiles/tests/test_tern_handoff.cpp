#include "ayu/features/tern_handoff_core.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QEventLoop>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>
#include <QtNetwork/QLocalServer>
#include <QtNetwork/QLocalSocket>

#include <iostream>
#include <sys/stat.h>

namespace {

using namespace Ayu::TernHandoff;

struct CapturedHttpRequest {
	QByteArray method;
	QByteArray path;
	QMap<QByteArray, QByteArray> headers;
	QByteArray body;
};

bool TryParseRequest(const QByteArray &buf, CapturedHttpRequest *out) {
	const int sep = buf.indexOf("\r\n\r\n");
	if (sep < 0) return false;
	const auto head = buf.left(sep);
	const auto lines = head.split('\n');
	if (lines.isEmpty()) return false;
	const auto reqLine = lines.first().trimmed().split(' ');
	if (reqLine.size() < 2) return false;

	QMap<QByteArray, QByteArray> headers;
	qint64 contentLength = 0;
	for (int i = 1; i < lines.size(); ++i) {
		const auto line = lines[i].trimmed();
		const int colon = line.indexOf(':');
		if (colon <= 0) continue;
		const auto k = line.left(colon).trimmed().toLower();
		const auto v = line.mid(colon + 1).trimmed();
		headers.insert(k, v);
		if (k == "content-length") {
			contentLength = v.toLongLong();
		}
	}
	const auto body = buf.mid(sep + 4);
	if (body.size() < contentLength) return false;
	out->method = reqLine[0];
	out->path = reqLine[1];
	out->headers = std::move(headers);
	out->body = body.left(static_cast<int>(contentLength));
	return true;
}

} // namespace

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	int failures = 0;
	int checks = 0;
	const auto check = [&](bool ok, const char *name) {
		++checks;
		if (!ok) {
			++failures;
			std::cerr << "FAILED: " << name << '\n';
		}
	};

	// 1. Filename sanitization (BiDi, traversal, CR/LF)
	{
		const auto bidi = QStringLiteral("../../evil/\u202Egpj.exe\r\nX-Injected: 1.png");
		const auto clean = SanitizeAttachmentFilename(bidi);
		check(!clean.contains(QStringLiteral("..")) && !clean.contains(QLatin1Char('/'))
			&& !clean.contains(QChar(0x202E)) && !clean.contains(QLatin1Char('\r'))
			&& !clean.contains(QLatin1Char('\n')),
			"SanitizeAttachmentFilename strips traversal, BiDi, and header newlines");
		check(SanitizeAttachmentFilename(QStringLiteral("   ")).compare(QStringLiteral("attachment.bin")) == 0,
			"SanitizeAttachmentFilename falls back to attachment.bin on empty input");
	}

	// 2. Locked numbers extraction (Russian thousand spaces, decimals, excluding UUID & HH:MM)
	{
		const auto text = QString::fromUtf8(
			"Заявка 184 639 показывает совпадает, а чек 150\u00A0000 (185 000.00 UZS) "
			"UUID 06b2e023-f703-78bd-8000-0f5b612a8427 в 13:28 на 2026-12-25");
		const auto nums = ExtractLockedNumbers(text);
		check(nums.size() == 3
			&& nums[0] == QStringLiteral("184 639")
			&& nums[1] == QStringLiteral("150 000")
			&& nums[2] == QStringLiteral("185 000.00"),
			"ExtractLockedNumbers captures Russian thousand-spaced amounts and ignores UUID/time/date");
	}

	// 3. Pinned credential redaction
	{
		bool redacted = false;
		const auto safe = RedactPinnedCredentialText(
			QStringLiteral("Dev login:\nprovider@deadlock.slave SuperSecret99!\nNormal bug note: 184 639"),
			&redacted);
		check(redacted
			&& !safe.contains(QStringLiteral("SuperSecret99!"))
			&& safe.contains(QStringLiteral("[pinned credentials redacted]"))
			&& safe.contains(QStringLiteral("184 639")),
			"RedactPinnedCredentialText scrubs email+password line while preserving normal text");
	}

	// 4. Lossless tg-bundle@1 payload construction
	{
		BundleBuildInput in;
		in.chatId = QStringLiteral("5167691068");
		in.peerId = 5167691068LL;
		in.peerTitle = QStringLiteral("Tech Malaky");
		in.tgLink = BuildTgDeepLink(false, 0, true, 5167691068ULL, 0, {}, 901, 0);
		in.tainted = true;
		in.bundleIdOverride = QStringLiteral("bundle-test-uuid-1");
		in.messages = {
			BundleMessageInput{
				.msgId = 900,
				.dateSecs = 1766669280,
				.authorId = 2002,
				.senderName = QStringLiteral("Tech Malaky"),
				.forwardedFromName = QStringLiteral("Support Charon"),
				.text = QString::fromUtf8("UUID 06b2e023-f703-78bd-8000-0f5b612a8427 сумма 184 639 vs 150 000"),
				.mediaType = QStringLiteral("photo"),
				.mediaFileName = QStringLiteral("payscrow.jpg"),
			},
			BundleMessageInput{
				.msgId = 901,
				.dateSecs = 1766669340,
				.authorId = 2002,
				.senderName = QStringLiteral("Tech Malaky"),
				.replyToMsgId = 900,
				.text = QStringLiteral("provider@deadlock.slave TopSecretPass123"),
				.isPinned = true,
			},
		};
		const auto built = BuildTgBundlePayload(in);
		check(built.includedMessages == 2 && built.redactedPinnedMessages == 1,
			"BuildTgBundlePayload tracks included and redacted pinned messages");
		check(built.summaryText.contains(QStringLiteral("[tg-bundle@1]"))
			&& built.summaryText.contains(QStringLiteral("[#900]"))
			&& built.summaryText.contains(QStringLiteral("Forwarded from Support Charon"))
			&& built.summaryText.contains(QStringLiteral("[reply to #900]"))
			&& built.summaryText.contains(QStringLiteral("06b2e023-f703-78bd-8000-0f5b612a8427"))
			&& built.summaryText.contains(QStringLiteral("tg://openmessage?user_id=5167691068&message_id=901"))
			&& !built.summaryText.contains(QStringLiteral("TopSecretPass123")),
			"BuildTgBundlePayload preserves speakers, reply, UUID, tg:// link and scrubs pinned secrets");
		check(built.handoffJson.value(QStringLiteral("idempotency_key")).toString() == QStringLiteral("bundle-test-uuid-1")
			&& built.handoffJson.value(QStringLiteral("source")).toString() == QStringLiteral("ayugram")
			&& built.handoffJson.value(QStringLiteral("target_mode")).toString() == QStringLiteral("auto")
			&& built.handoffJson.value(QStringLiteral("agent")).toString() == QStringLiteral("agy")
			&& !built.handoffJson.value(QStringLiteral("auto_submit")).toBool(true)
			&& built.handoffJson.value(QStringLiteral("locked_numbers")).toArray().size() == 2,
			"BuildTgBundlePayload produces exact tern-companion wire schema");
		const auto origin = built.handoffJson.value(QStringLiteral("origin")).toObject();
		check(origin.value(QStringLiteral("tg_chat_id")).toString() == QStringLiteral("5167691068")
			&& origin.value(QStringLiteral("tg_msg_ids")).toArray().size() == 2
			&& origin.value(QStringLiteral("peer_name")).toString() == QStringLiteral("Tech Malaky")
			&& origin.value(QStringLiteral("tainted")).toBool(false)
			&& origin.value(QStringLiteral("bundle_id")).toString() == QStringLiteral("bundle-test-uuid-1"),
			"BuildTgBundlePayload origin metadata matches contract");
	}

	// 5. Non-blocking HTTP-over-Unix-socket upload (metadata + 2 binary attachments + zero Bearer)
	{
		QTemporaryDir tmpDir;
		check(tmpDir.isValid(), "temp dir valid");
		const auto runDir = tmpDir.filePath(QStringLiteral("run"));
		QDir().mkpath(runDir);
		::chmod(QFile::encodeName(runDir).constData(), 0700);
		const auto sockPath = runDir + QStringLiteral("/tern-companion-ingest.sock");

		QLocalServer mockServer;
		const mode_t oldMask = ::umask(0177);
		const bool listened = mockServer.listen(sockPath);
		::umask(oldMask);
		::chmod(QFile::encodeName(sockPath).constData(), 0600);
		check(listened, "mock ingest socket listening with 0600");

		std::vector<CapturedHttpRequest> received;
		QObject::connect(&mockServer, &QLocalServer::newConnection, &app, [&] {
			while (auto *sock = mockServer.nextPendingConnection()) {
				auto buf = std::make_shared<QByteArray>();
				QObject::connect(sock, &QLocalSocket::readyRead, sock, [sock, buf, &received] {
					buf->append(sock->readAll());
					CapturedHttpRequest req;
					if (!TryParseRequest(*buf, &req)) {
						return;
					}
					received.push_back(req);
					QByteArray body;
					QByteArray status = "200 OK";
					if (req.path == "/v1/handoff") {
						body = R"({"ok":true,"deduplicated":false,"id":"hf-abc123"})";
					} else if (req.path == "/v1/handoff/hf-abc123/attachments") {
						status = "201 Created";
						body = R"({"ok":true,"index":0,"bytes":4})";
					} else {
						status = "404 Not Found";
						body = R"({"ok":false})";
					}
					const QByteArray resp = "HTTP/1.1 " + status + "\r\n"
						+ "Content-Type: application/json\r\n"
						+ "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
						+ "Connection: close\r\n\r\n"
						+ body;
					sock->write(resp);
					sock->flush();
					sock->disconnectFromServer();
				});
			}
		});

		const auto filePath = tmpDir.filePath(QStringLiteral("disk_shot.png"));
		{
			QFile f(filePath);
			check(f.open(QIODevice::WriteOnly), "disk attachment fixture created");
			f.write(QByteArray("\x89PNG\r\n\x1a\nDISK", 12));
		}

		std::vector<BundleAttachmentInput> attachments = {
			BundleAttachmentInput{
				.fileName = QStringLiteral("../\u202Einline.jpg"),
				.mimeType = QStringLiteral("image/jpeg"),
				.inlineBytes = QByteArray("\xFF\xD8\xFF\xE0INLINE", 10),
			},
			BundleAttachmentInput{
				.fileName = QStringLiteral("disk_shot.png"),
				.mimeType = QStringLiteral("image/png"),
				.filePath = filePath,
			},
			// Oversized > 8 MiB attachment must be skipped safely
			BundleAttachmentInput{
				.fileName = QStringLiteral("huge.png"),
				.mimeType = QStringLiteral("image/png"),
				.inlineBytes = QByteArray(kMaxHandoffAttachmentBytes + 1, 'x'),
			},
		};

		HandoffUploadResult uploadRes;
		bool done = false;
		QEventLoop loop;
		QTimer::singleShot(5000, &loop, &QEventLoop::quit);
		PostHandoffAsync(
			sockPath,
			QJsonObject{
				{ QStringLiteral("idempotency_key"), QStringLiteral("k-1") },
				{ QStringLiteral("source"), QStringLiteral("ayugram") },
				{ QStringLiteral("text"), QStringLiteral("hello") },
			},
			std::move(attachments),
			[&](HandoffUploadResult res) {
				uploadRes = std::move(res);
				done = true;
				loop.quit();
			});
		loop.exec();

		check(done && uploadRes.ok && uploadRes.handoffId == QStringLiteral("hf-abc123")
			&& uploadRes.uploadedAttachments == 2 && uploadRes.skippedAttachments == 1,
			"PostHandoffAsync uploads metadata + 2 valid attachments and skips >8 MiB");
		check(received.size() == 3, "mock ingest received 1 handoff + 2 attachments");
		if (received.size() == 3) {
			check(!received[0].headers.contains("authorization")
				&& !received[1].headers.contains("authorization"),
				"zero Bearer Authorization header sent to ingest socket");
			check(received[1].headers.value("content-type") == "image/jpeg"
				&& !received[1].headers.value("x-filename").contains("..")
				&& received[1].body == QByteArray("\xFF\xD8\xFF\xE0INLINE", 10),
				"inline photo uploaded with raw bytes and sanitized X-Filename");
			check(received[2].headers.value("content-type") == "image/png"
				&& received[2].body == QByteArray("\x89PNG\r\n\x1a\nDISK", 12),
				"disk photo uploaded with raw bytes");
		}
		mockServer.close();

		// Offline ingest socket fails gracefully
		HandoffUploadResult offlineRes;
		bool offlineDone = false;
		QEventLoop loop2;
		QTimer::singleShot(3000, &loop2, &QEventLoop::quit);
		PostHandoffAsync(
			runDir + QStringLiteral("/missing.sock"),
			QJsonObject{ { QStringLiteral("text"), QStringLiteral("hi") } },
			{},
			[&](HandoffUploadResult res) {
				offlineRes = std::move(res);
				offlineDone = true;
				loop2.quit();
			});
		if (!offlineDone) {
			loop2.exec();
		}
		check(offlineDone && !offlineRes.ok && !offlineRes.error.isEmpty(),
			"missing ingest socket returns clear non-blocking error");
	}

	std::cout << "Tern handoff: " << checks << " checks, " << failures << " failures\n";
	return failures == 0 ? 0 : 1;
}
