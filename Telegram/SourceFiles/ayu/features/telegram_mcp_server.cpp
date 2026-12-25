#include "ayu/features/telegram_mcp_server.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QPointer>
#include <QtCore/QUuid>

#include <algorithm>
#include <cerrno>
#include <cstring>

#ifdef Q_OS_UNIX
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Ayu::Mcp {
namespace {

constexpr size_t kMaxApprovalHistory = 256;
constexpr qint64 kMaxStagingAttachmentBytes = 20 * 1024 * 1024;

struct PeerCredentials {
	bool ok = false;
	qint64 pid = 0;
};

PeerCredentials VerifyPeerCredentials(QLocalSocket *socket) {
#if defined(Q_OS_LINUX)
	const auto fd = socket->socketDescriptor();
	if (fd < 0) {
		return {};
	}
	ucred cred{};
	socklen_t len = sizeof(cred);
	if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
		return {};
	}
	if (cred.uid != ::geteuid()) {
		return {};
	}
	return { true, static_cast<qint64>(cred.pid) };
#else
	Q_UNUSED(socket);
	return { true, 0 };
#endif
}

QString ReadProcStartTimeTicks(qint64 pid) {
#if defined(Q_OS_LINUX)
	if (pid <= 0) {
		return {};
	}
	QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
	if (!statFile.open(QIODevice::ReadOnly)) {
		return {};
	}
	const auto data = statFile.read(4096);
	const int rparen = data.lastIndexOf(')');
	if (rparen < 0 || rparen + 2 >= data.size()) {
		return {};
	}
	// Fields after ") ": field 3 is state (index 0), field 22 is starttime (index 19).
	const auto fields = data.mid(rparen + 2).trimmed().split(' ');
	if (fields.size() > 19) {
		return QString::fromLatin1(fields[19]);
	}
#else
	Q_UNUSED(pid);
#endif
	return {};
}

QString BuildServerPeerScopeKey(qint64 peerPid, quint64 connSeq) {
#if defined(Q_OS_LINUX)
	const auto selfPid = static_cast<qint64>(::getpid());
	if (peerPid > 0 && peerPid != selfPid) {
		const auto startTicks = ReadProcStartTimeTicks(peerPid);
		if (!startTicks.isEmpty()) {
			return QStringLiteral("pid:%1:%2").arg(peerPid).arg(startTicks);
		}
		return QStringLiteral("pid:%1").arg(peerPid);
	}
#else
	Q_UNUSED(peerPid);
#endif
	return QStringLiteral("conn:%1").arg(connSeq);
}

bool IsSensitiveFilesystemPath(const QString &resolved, QString *errorOut) {
	const auto segments = resolved.split(QLatin1Char('/'), Qt::SkipEmptyParts);
	for (const auto &seg : segments) {
		const auto lower = seg.toLower();
		if (lower == QStringLiteral("tdata")
			|| lower == QStringLiteral(".ssh")
			|| lower == QStringLiteral(".gnupg")
			|| lower == QStringLiteral(".aws")
			|| lower == QStringLiteral(".kube")
			|| lower == QStringLiteral("keyrings")
			|| lower == QStringLiteral(".mozilla")) {
			if (errorOut) {
				*errorOut = QStringLiteral("Refusing access to sensitive directory (%1)").arg(seg);
			}
			return true;
		}
	}
	if (resolved.contains(QStringLiteral("/.config/systemd"), Qt::CaseInsensitive)
		|| resolved.contains(QStringLiteral("/.config/google-chrome"), Qt::CaseInsensitive)
		|| resolved.contains(QStringLiteral("/.config/chromium"), Qt::CaseInsensitive)) {
		if (errorOut) {
			*errorOut = QStringLiteral("Refusing access to sensitive config directory");
		}
		return true;
	}
	return false;
}

bool RemoveStaleSocketIfSafe(const QString &socketPath, QString *errorOut) {
#ifdef Q_OS_UNIX
	const auto encoded = QFile::encodeName(socketPath);
	struct stat st{};
	if (::lstat(encoded.constData(), &st) != 0) {
		if (errno == ENOENT) {
			return true;
		}
		if (errorOut) {
			*errorOut = QStringLiteral("Failed to stat existing socket path: %1")
				.arg(QString::fromLocal8Bit(std::strerror(errno)));
		}
		return false;
	}
	if (!S_ISSOCK(st.st_mode)) {
		if (errorOut) {
			*errorOut = QStringLiteral("Refusing to remove non-socket path: %1").arg(socketPath);
		}
		return false;
	}
	if (st.st_uid != ::geteuid()) {
		if (errorOut) {
			*errorOut = QStringLiteral("Refusing to remove socket owned by another user");
		}
		return false;
	}
	if (::unlink(encoded.constData()) != 0) {
		if (errorOut) {
			*errorOut = QStringLiteral("Failed to unlink stale socket: %1")
				.arg(QString::fromLocal8Bit(std::strerror(errno)));
		}
		return false;
	}
	return true;
#else
	Q_UNUSED(socketPath);
	Q_UNUSED(errorOut);
	return true;
#endif
}

QJsonObject MergeEditedPayload(const QJsonObject &base, const QJsonObject &edited) {
	if (edited.isEmpty()) {
		return base;
	}
	auto merged = base;
	for (auto it = edited.begin(); it != edited.end(); ++it) {
		merged.insert(it.key(), it.value());
	}
	return merged;
}

qint64 ExtractMessageAuthorId(const QJsonObject &msg) {
	for (const auto &key : {
			QStringLiteral("authorId"),
			QStringLiteral("author_id"),
			QStringLiteral("senderId"),
			QStringLiteral("sender_id"),
			QStringLiteral("fromId"),
			QStringLiteral("from_id"),
		}) {
		const auto val = msg.value(key);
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

} // namespace

QJsonObject DesignOperationResult::toJson() const {
	QJsonObject obj{
		{ QStringLiteral("ok"), ok },
		{ QStringLiteral("revision"), revision },
		{ QStringLiteral("undoDepth"), undoDepth },
		{ QStringLiteral("appliedDiff"), appliedDiff },
		{ QStringLiteral("snapshot"), snapshot },
	};
	if (!error.isEmpty()) {
		obj.insert(QStringLiteral("error"), error);
	}
	return obj;
}

QString DefaultSocketPath() {
	const auto overridePath = qEnvironmentVariable("AYUGRAM_MCP_SOCKET").trimmed();
	if (!overridePath.isEmpty()) {
		return overridePath;
	}
	const auto runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
	if (!runtimeDir.isEmpty()) {
		return QDir(runtimeDir).filePath(QStringLiteral("ayugram-mcp.sock"));
	}
#ifdef Q_OS_UNIX
	return QStringLiteral("/tmp/ayugram-mcp-%1/ayugram-mcp.sock").arg(::geteuid());
#else
	return QDir::temp().filePath(QStringLiteral("ayugram-mcp.sock"));
#endif
}

QString DefaultMediaExportDir() {
	const auto runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
	if (!runtimeDir.isEmpty()) {
		return QDir(runtimeDir).filePath(QStringLiteral("ayugram-mcp-media"));
	}
#ifdef Q_OS_UNIX
	return QStringLiteral("/tmp/ayugram-mcp-%1/media").arg(::geteuid());
#else
	return QDir::temp().filePath(QStringLiteral("ayugram-mcp-media"));
#endif
}

bool ValidateSafeMediaSavePath(
		const QString &savePath,
		QString *resolvedOut,
		QString *errorOut) {
	const auto trimmed = savePath.trimmed();
	if (trimmed.isEmpty() || trimmed.contains(QChar('\0'))) {
		if (errorOut) *errorOut = QStringLiteral("Invalid media savePath");
		return false;
	}

	auto expanded = trimmed;
	if (expanded == QStringLiteral("~")) {
		expanded = QDir::homePath();
	} else if (expanded.startsWith(QStringLiteral("~/"))) {
		expanded = QDir::homePath() + expanded.mid(1);
	}

	const auto absPath = QDir::cleanPath(QFileInfo(expanded).absoluteFilePath());
	const auto homeDir = QDir::cleanPath(QFileInfo(QDir::homePath()).canonicalFilePath());
	const auto runtimeMediaDir = QDir::cleanPath(DefaultMediaExportDir());

	// Resolve deepest existing ancestor canonically to prevent symlink escapes.
	auto probe = QFileInfo(absPath);
	QString suffix;
	while (!probe.exists()) {
		const auto name = probe.fileName();
		if (name.isEmpty()) {
			break;
		}
		suffix = suffix.isEmpty() ? name : (name + QLatin1Char('/') + suffix);
		const auto parentPath = probe.path();
		if (parentPath == probe.filePath()) {
			break;
		}
		probe = QFileInfo(parentPath);
	}
	const auto canonicalBase = probe.exists()
		? QDir::cleanPath(probe.canonicalFilePath())
		: QDir::cleanPath(probe.absoluteFilePath());
	const auto resolved = suffix.isEmpty()
		? canonicalBase
		: QDir::cleanPath(canonicalBase + QLatin1Char('/') + suffix);

	const auto isWithin = [](const QString &path, const QString &root) {
		if (root.isEmpty()) return false;
		if (path == root) return true;
		const auto prefix = root.endsWith(QLatin1Char('/')) ? root : (root + QLatin1Char('/'));
		return path.startsWith(prefix);
	};

	if (!isWithin(resolved, homeDir) && !isWithin(resolved, runtimeMediaDir)) {
		if (errorOut) {
			*errorOut = QStringLiteral("savePath must reside under $HOME or $XDG_RUNTIME_DIR/ayugram-mcp-media");
		}
		return false;
	}

	if (IsSensitiveFilesystemPath(resolved, errorOut)) {
		return false;
	}

	if (resolvedOut) {
		*resolvedOut = resolved;
	}
	return true;
}

bool ValidateSafeStagingAttachmentPath(
		const QString &filePath,
		QString *resolvedOut,
		QString *errorOut) {
	const auto trimmed = filePath.trimmed();
	if (trimmed.isEmpty() || trimmed.contains(QChar('\0'))) {
		if (errorOut) *errorOut = QStringLiteral("Invalid attachmentPath");
		return false;
	}

	auto expanded = trimmed;
	if (expanded == QStringLiteral("~")) {
		expanded = QDir::homePath();
	} else if (expanded.startsWith(QStringLiteral("~/"))) {
		expanded = QDir::homePath() + expanded.mid(1);
	}

	const QFileInfo fi(expanded);
	if (!fi.exists() || !fi.isFile() || !fi.isReadable()) {
		if (errorOut) {
			*errorOut = QStringLiteral("attachmentPath does not exist or is not a readable regular file: %1")
				.arg(trimmed);
		}
		return false;
	}
	if (fi.size() <= 0 || fi.size() > kMaxStagingAttachmentBytes) {
		if (errorOut) {
			*errorOut = QStringLiteral("attachmentPath size is out of bounds (must be 1..20 MiB)");
		}
		return false;
	}

	const auto canonical = QDir::cleanPath(fi.canonicalFilePath());
	if (canonical.isEmpty()) {
		if (errorOut) *errorOut = QStringLiteral("Failed to canonicalize attachmentPath");
		return false;
	}

	const auto isWithin = [](const QString &path, const QString &root) {
		if (root.isEmpty()) return false;
		if (path == root) return true;
		const auto prefix = root.endsWith(QLatin1Char('/')) ? root : (root + QLatin1Char('/'));
		return path.startsWith(prefix);
	};

	const auto homeDir = QDir::cleanPath(QFileInfo(QDir::homePath()).canonicalFilePath());
	const auto runtimeDir = QDir::cleanPath(
		QFileInfo(qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed()).canonicalFilePath());
	const auto tmpDir = QDir::cleanPath(QFileInfo(QStringLiteral("/tmp")).canonicalFilePath());

	if (!isWithin(canonical, homeDir)
		&& !isWithin(canonical, runtimeDir)
		&& !isWithin(canonical, tmpDir)) {
		if (errorOut) {
			*errorOut = QStringLiteral("attachmentPath must reside under $HOME, $XDG_RUNTIME_DIR, or /tmp");
		}
		return false;
	}

	if (IsSensitiveFilesystemPath(canonical, errorOut)) {
		return false;
	}

	if (resolvedOut) {
		*resolvedOut = canonical;
	}
	return true;
}

bool EnsureSecureSocketDir(const QString &socketPath, QString *errorOut) {
#ifdef Q_OS_UNIX
	const auto dirPath = QFileInfo(socketPath).absolutePath();
	if (dirPath.isEmpty()) {
		if (errorOut) *errorOut = QStringLiteral("Socket path has no parent directory");
		return false;
	}
	const auto encodedDir = QFile::encodeName(dirPath);
	struct stat st{};
	if (::lstat(encodedDir.constData(), &st) != 0) {
		if (errno != ENOENT) {
			if (errorOut) {
				*errorOut = QStringLiteral("Cannot stat socket directory: %1")
					.arg(QString::fromLocal8Bit(std::strerror(errno)));
			}
			return false;
		}
		if (!QDir().mkpath(dirPath)) {
			if (errorOut) *errorOut = QStringLiteral("Failed to create socket directory: %1").arg(dirPath);
			return false;
		}
		if (::chmod(encodedDir.constData(), 0700) != 0) {
			if (errorOut) {
				*errorOut = QStringLiteral("Failed to chmod 0700 socket directory: %1")
					.arg(QString::fromLocal8Bit(std::strerror(errno)));
			}
			return false;
		}
		if (::lstat(encodedDir.constData(), &st) != 0) {
			if (errorOut) *errorOut = QStringLiteral("Failed to verify created socket directory");
			return false;
		}
	}

	if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
		if (errorOut) *errorOut = QStringLiteral("Socket parent path must be a real directory (not a symlink)");
		return false;
	}
	if (st.st_uid != ::geteuid()) {
		if (errorOut) *errorOut = QStringLiteral("Socket parent directory is not owned by current user");
		return false;
	}
	if ((st.st_mode & 0077) != 0) {
		// Never chmod shared system directories like /tmp.
		if (dirPath == QStringLiteral("/tmp") || dirPath == QStringLiteral("/var/tmp")) {
			if (errorOut) *errorOut = QStringLiteral("Refusing to place MCP socket directly inside shared temp dir");
			return false;
		}
		if (::chmod(encodedDir.constData(), 0700) != 0
			|| ::lstat(encodedDir.constData(), &st) != 0
			|| (st.st_mode & 0077) != 0) {
			if (errorOut) *errorOut = QStringLiteral("Socket parent directory must have 0700 owner-only permissions");
			return false;
		}
	}
	return true;
#else
	Q_UNUSED(socketPath);
	Q_UNUSED(errorOut);
	return true;
#endif
}

TelegramMcpServer::TelegramMcpServer(
	std::shared_ptr<TelegramMcpBackend> backend,
	DesignBridge designBridge,
	QObject *parent)
: QObject(parent)
, _backend(std::move(backend))
, _designBridge(std::move(designBridge))
, _clock([] { return QDateTime::currentMSecsSinceEpoch(); }) {
	QObject::connect(&_server, &QLocalServer::newConnection, this, [this] {
		onNewConnection();
	});
}

TelegramMcpServer::~TelegramMcpServer() {
	stop();
}

bool TelegramMcpServer::start(const QString &socketPath, QString *errorOut) {
	stop();
	const auto targetPath = socketPath.trimmed().isEmpty()
		? DefaultSocketPath()
		: socketPath.trimmed();

	if (!EnsureSecureSocketDir(targetPath, errorOut)) {
		return false;
	}
	if (!RemoveStaleSocketIfSafe(targetPath, errorOut)) {
		return false;
	}

#ifdef Q_OS_UNIX
	// Bind under umask(0177) so the socket inode is created atomically as 0600
	// without any world/group-accessible TOCTOU window, then verify via lstat.
	const mode_t oldMask = ::umask(0177);
	const bool ok = _server.listen(targetPath);
	::umask(oldMask);
	if (!ok) {
		if (errorOut) {
			*errorOut = QStringLiteral("Failed to bind MCP Unix socket %1: %2")
				.arg(targetPath, _server.errorString());
		}
		return false;
	}
	const auto encodedSocket = QFile::encodeName(targetPath);
	if (::chmod(encodedSocket.constData(), 0600) != 0) {
		_server.close();
		::unlink(encodedSocket.constData());
		if (errorOut) {
			*errorOut = QStringLiteral("Failed to enforce 0600 permissions on socket");
		}
		return false;
	}
	struct stat st{};
	if (::lstat(encodedSocket.constData(), &st) != 0
		|| !S_ISSOCK(st.st_mode)
		|| st.st_uid != ::geteuid()
		|| (st.st_mode & 0777) != 0600) {
		_server.close();
		::unlink(encodedSocket.constData());
		if (errorOut) {
			*errorOut = QStringLiteral("Socket permission verification failed (expected 0600 owner-only)");
		}
		return false;
	}
#else
	if (!_server.listen(targetPath)) {
		if (errorOut) *errorOut = _server.errorString();
		return false;
	}
#endif

	_socketPath = targetPath;
	return true;
}

void TelegramMcpServer::stop() {
	for (auto &[sock, conn] : _clients) {
		if (sock) {
			sock->disconnect(this);
			sock->close();
			sock->deleteLater();
		}
	}
	_clients.clear();
	if (_server.isListening()) {
		_server.close();
	}
	if (!_socketPath.isEmpty()) {
		QString ignored;
		(void)RemoveStaleSocketIfSafe(_socketPath, &ignored);
		_socketPath.clear();
	}
}

bool TelegramMcpServer::isListening() const {
	return _server.isListening();
}

QString TelegramMcpServer::socketPath() const {
	return _socketPath;
}

void TelegramMcpServer::setBackend(std::shared_ptr<TelegramMcpBackend> backend) {
	_backend = std::move(backend);
}

void TelegramMcpServer::setDesignBridge(DesignBridge bridge) {
	_designBridge = std::move(bridge);
}

void TelegramMcpServer::setApprovalTtlMs(qint64 ttlMs) {
	if (ttlMs > 0) {
		_approvalTtlMs = ttlMs;
	}
}

void TelegramMcpServer::setClock(std::function<qint64()> nowMsFn) {
	if (nowMsFn) {
		_clock = std::move(nowMsFn);
	}
}

void TelegramMcpServer::setOnApprovalsChanged(std::function<void()> callback) {
	_onApprovalsChanged = std::move(callback);
}

void TelegramMcpServer::setOnPolicyChanged(std::function<void()> callback) {
	_onPolicyChanged = std::move(callback);
}

void TelegramMcpServer::setOnDesignChanged(
		std::function<void(const DesignOperationResult &)> callback) {
	_onDesignChanged = std::move(callback);
}

PolicyEngine &TelegramMcpServer::policy() {
	return _policy;
}

const PolicyEngine &TelegramMcpServer::policy() const {
	return _policy;
}

qint64 TelegramMcpServer::nowMs() const {
	return _clock ? _clock() : QDateTime::currentMSecsSinceEpoch();
}

void TelegramMcpServer::onNewConnection() {
	while (auto *socket = _server.nextPendingConnection()) {
		const auto creds = VerifyPeerCredentials(socket);
		if (!creds.ok) {
			socket->abort();
			socket->deleteLater();
			continue;
		}
		auto conn = std::make_unique<ClientConnection>();
		conn->socket = socket;
		conn->peerScopeKey = BuildServerPeerScopeKey(creds.pid, _nextConnSeq++);
		_clients.emplace(socket, std::move(conn));
		QObject::connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
			onClientReadyRead(socket);
		});
		QObject::connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
			onClientDisconnected(socket);
		});
	}
}

void TelegramMcpServer::onClientReadyRead(QLocalSocket *socket) {
	const auto it = _clients.find(socket);
	if (it == _clients.end()) {
		return;
	}
	const auto peerScope = it->second->peerScopeKey;
	const auto frames = it->second->decoder.append(socket->readAll());
	if (it->second->decoder.failed()) {
		const auto err = MakeRpcError(
			QJsonValue::Null,
			kRpcParseError,
			QStringLiteral("Malformed or oversized JSON-RPC frame"));
		socket->write(EncodeNdjsonFrame(err));
		socket->flush();
		socket->disconnectFromServer();
		return;
	}
	QPointer<QLocalSocket> weakSocket(socket);
	for (const auto &frame : frames) {
		const auto response = handleRpcObjectForScope(frame, peerScope);
		if (!weakSocket || !_clients.contains(socket)) {
			return;
		}
		if (!response.isEmpty()) {
			socket->write(EncodeNdjsonFrame(response));
		}
	}
	if (weakSocket && _clients.contains(socket)) {
		socket->flush();
	}
}

void TelegramMcpServer::onClientDisconnected(QLocalSocket *socket) {
	_clients.erase(socket);
	socket->deleteLater();
}

void TelegramMcpServer::expireStaleApprovals() {
	const auto now = nowMs();
	bool changed = false;
	for (auto &ticket : _approvals) {
		if (ticket.status == ApprovalStatus::Pending && now >= ticket.expiresAtMs) {
			ticket.status = ApprovalStatus::Expired;
			changed = true;
		}
	}
	if (changed && _onApprovalsChanged) {
		_onApprovalsChanged();
	}
}

void TelegramMcpServer::pruneHistoricalApprovals() {
	if (_approvals.size() <= kMaxApprovalHistory) {
		return;
	}
	auto it = std::find_if(_approvals.begin(), _approvals.end(), [](const ApprovalTicket &t) {
		return t.status != ApprovalStatus::Pending;
	});
	if (it != _approvals.end()) {
		_approvals.erase(it);
	}
}

std::vector<ApprovalTicket> TelegramMcpServer::listApprovals(bool pendingOnly) {
	expireStaleApprovals();
	std::vector<ApprovalTicket> out;
	out.reserve(_approvals.size());
	for (const auto &ticket : _approvals) {
		if (!pendingOnly || ticket.status == ApprovalStatus::Pending) {
			out.push_back(ticket);
		}
	}
	return out;
}

std::optional<ApprovalTicket> TelegramMcpServer::getApproval(const QString &approvalId) {
	expireStaleApprovals();
	const auto it = std::find_if(
		_approvals.begin(),
		_approvals.end(),
		[&](const ApprovalTicket &t) { return t.approvalId == approvalId; });
	if (it == _approvals.end()) {
		return std::nullopt;
	}
	return *it;
}

QJsonObject TelegramMcpServer::handleRpcObject(const QJsonObject &frame) {
	return handleRpcObjectForScope(frame, QStringLiteral("local:inproc"));
}

QJsonObject TelegramMcpServer::handleRpcObjectForScope(
		const QJsonObject &frame,
		const QString &peerScopeKey) {
	const auto scope = peerScopeKey.trimmed().isEmpty()
		? QStringLiteral("local:inproc")
		: peerScopeKey.trimmed();
	QString parseError;
	const auto reqOpt = ParseRpcRequest(frame, &parseError);
	if (!reqOpt.has_value()) {
		return MakeRpcError(
			frame.contains(QStringLiteral("id")) ? frame.value(QStringLiteral("id")) : QJsonValue::Null,
			kRpcInvalidRequest,
			parseError);
	}
	const auto &req = *reqOpt;
	if (req.method == QStringLiteral("server.info")) {
		return handleServerInfo(req.id, scope);
	}
	if (req.method == QStringLiteral("policy.get")) {
		return handlePolicyGet(req.id, req.params, scope);
	}
	if (req.method == QStringLiteral("policy.evaluate")) {
		return handlePolicyEvaluate(req.id, req.params, scope);
	}
	if (req.method == QStringLiteral("policy.set_rule")) {
		return handlePolicySetRule(req.id, req.params, scope);
	}
	if (req.method == QStringLiteral("tools.list")) {
		return handleToolsList(req.id);
	}
	if (req.method == QStringLiteral("tools.call")) {
		return handleToolsCall(req.id, req.params, scope);
	}
	if (req.method == QStringLiteral("approvals.list")) {
		return handleApprovalsList(req.id, req.params, scope);
	}
	if (req.method == QStringLiteral("approvals.get")) {
		return handleApprovalsGet(req.id, req.params);
	}
	if (req.method == QStringLiteral("approvals.decide")) {
		return handleApprovalsDecide(req.id, req.params);
	}
	return MakeRpcError(
		req.id,
		kRpcMethodNotFound,
		QStringLiteral("Unknown method: %1").arg(req.method));
}

QJsonObject TelegramMcpServer::handleServerInfo(
		const QJsonValue &id,
		const QString &peerScope) {
	const auto pending = listApprovals(/*pendingOnly=*/true);
	return MakeRpcResult(id, {
		{ QStringLiteral("name"), QStringLiteral("ayugram-mcp") },
		{ QStringLiteral("version"), QStringLiteral("1.1.0") },
		{ QStringLiteral("schema"), QString::fromLatin1(kPolicySchemaVersion) },
		{ QStringLiteral("socketPath"), _socketPath },
		{ QStringLiteral("injectionGuardEnabled"), _policy.injectionGuardEnabled() },
		{ QStringLiteral("sessionTainted"), _policy.isSessionTainted(peerScope) },
		{ QStringLiteral("anyScopeTainted"), _policy.hasAnyTaintedScope() },
		{ QStringLiteral("peerScope"), peerScope },
		{ QStringLiteral("pendingApprovals"), static_cast<int>(pending.size()) },
	});
}

QJsonObject TelegramMcpServer::handlePolicyGet(
		const QJsonValue &id,
		const QJsonObject &params,
		const QString &peerScope) {
	Q_UNUSED(params);
	return MakeRpcResult(id, _policy.toStatusJson(peerScope));
}

QJsonObject TelegramMcpServer::handlePolicyEvaluate(
		const QJsonValue &id,
		const QJsonObject &params,
		const QString &peerScope) {
	const auto action = params.value(QStringLiteral("action")).toString().trimmed();
	if (action.isEmpty()) {
		return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("action is required"));
	}
	const auto target = ExtractTargetContext(
		params.contains(QStringLiteral("target"))
			? params.value(QStringLiteral("target")).toObject()
			: params);
	const auto eval = _policy.evaluate(action, target, peerScope);
	return MakeRpcResult(id, eval.toJson());
}

QJsonObject TelegramMcpServer::handlePolicySetRule(
		const QJsonValue &id,
		const QJsonObject &params,
		const QString &peerScope) {
	// MCP / socket callers may never loosen policy or override hardcoded NEVER rules.
	if (params.contains(QStringLiteral("injectionGuardEnabled"))) {
		const auto enabled = params.value(QStringLiteral("injectionGuardEnabled")).toBool(true);
		const auto res = _policy.setInjectionGuardEnabled(enabled, /*fromMcp=*/true);
		if (!res.ok) {
			return MakeRpcError(id, kRpcPolicyLooseningForbidden, res.message);
		}
		return MakeRpcResult(id, _policy.toStatusJson(peerScope));
	}
	const auto action = params.value(QStringLiteral("action")).toString().trimmed();
	const auto tierStr = params.value(QStringLiteral("tier")).toString();
	const auto tierOpt = PolicyTierFromString(tierStr);
	if (action.isEmpty() || !tierOpt.has_value()) {
		return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("action and valid tier (ALLOW|ASK|NEVER) are required"));
	}
	const auto res = _policy.setRule(action, *tierOpt, /*fromMcp=*/true);
	if (!res.ok) {
		const int code = (res.error == PolicyUpdateError::LooseningForbiddenViaMcp)
			? kRpcPolicyLooseningForbidden
			: (res.error == PolicyUpdateError::LockedNeverRule
				? kRpcPolicyDeniedNever
				: kRpcInvalidParams);
		return MakeRpcError(id, code, res.message);
	}
	if (_onPolicyChanged) {
		_onPolicyChanged();
	}
	return MakeRpcResult(id, _policy.toStatusJson(peerScope));
}

QJsonObject TelegramMcpServer::handleToolsList(const QJsonValue &id) {
	return MakeRpcResult(id, {
		{ QStringLiteral("tools"), McpToolDefinitions() },
	});
}

QJsonObject TelegramMcpServer::handleToolsCall(
		const QJsonValue &id,
		const QJsonObject &params,
		const QString &peerScope) {
	const auto toolName = params.value(QStringLiteral("name")).toString().trimmed();
	if (toolName.isEmpty()) {
		return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("tools.call requires non-empty name"));
	}
	const auto arguments = params.value(QStringLiteral("arguments")).toObject();
	// Strictly ignore untrusted LLM-supplied params["sessionId"] for taint scoping;
	// use server-assigned SO_PEERCRED / connection scope instead.
	const auto &sessionId = peerScope;

	// Read-only introspection tools exposed to MCP clients.
	if (toolName == QStringLiteral("get_policy")) {
		return MakeRpcResult(id, {
			{ QStringLiteral("status"), QStringLiteral("executed") },
			{ QStringLiteral("decision"), QStringLiteral("ALLOW") },
			{ QStringLiteral("data"), _policy.toStatusJson(sessionId) },
			{ QStringLiteral("sessionTainted"), _policy.isSessionTainted(sessionId) },
		});
	}
	if (toolName == QStringLiteral("get_approval_status")) {
		const auto approvalId = arguments.value(QStringLiteral("approvalId")).toString().trimmed();
		if (approvalId.isEmpty()) {
			return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("approvalId is required"));
		}
		const auto ticketOpt = getApproval(approvalId);
		if (!ticketOpt.has_value()) {
			return MakeRpcError(id, kRpcApprovalNotFound, QStringLiteral("Approval ticket not found"));
		}
		return MakeRpcResult(id, {
			{ QStringLiteral("status"), QStringLiteral("executed") },
			{ QStringLiteral("decision"), QStringLiteral("ALLOW") },
			{ QStringLiteral("approval"), ticketOpt->toJson() },
		});
	}

	// Control-plane mutations are NEVER callable via MCP tools.call.
	if (toolName == QStringLiteral("approvals.decide")
		|| toolName == QStringLiteral("approve_ticket")
		|| toolName == QStringLiteral("policy.set_rule")
		|| toolName == QStringLiteral("set_policy")
		|| toolName == QStringLiteral("disable_injection_guard")) {
		return MakeRpcError(
			id,
			kRpcPolicyLooseningForbidden,
			QStringLiteral("Control-plane action %1 is forbidden via MCP tools").arg(toolName));
	}

	const auto target = ExtractTargetContext(arguments);
	const auto eval = _policy.evaluate(toolName, target, sessionId);

	if (eval.decision == PolicyTier::Never) {
		return MakeRpcError(
			id,
			kRpcPolicyDeniedNever,
			QStringLiteral("Blocked by Telegram MCP NEVER policy (%1)").arg(eval.reason),
			eval.toJson());
	}

	if (eval.decision == PolicyTier::Ask) {
		expireStaleApprovals();
		const auto created = nowMs();
		const auto chatId = target.chatId;
		auto chatTitle = arguments.value(QStringLiteral("chatTitle")).toString();
		if (chatTitle.isEmpty() && _backend && !chatId.isEmpty()) {
			chatTitle = _backend->chatTitle(chatId);
		}
		if (chatTitle.isEmpty() && (toolName == QStringLiteral("change_design") || toolName == QStringLiteral("undo_design"))) {
			chatTitle = QStringLiteral("design.json");
		}
		ApprovalTicket ticket{
			.approvalId = QStringLiteral("tg-apr-") + QUuid::createUuid().toString(QUuid::WithoutBraces),
			.action = toolName,
			.source = SourceLabelForAction(toolName),
			.chatId = chatId,
			.chatTitle = chatTitle,
			.preview = BuildApprovalPreview(toolName, arguments),
			.payload = arguments,
			.status = ApprovalStatus::Pending,
			.escalatedByInjectionGuard = eval.escalatedByInjectionGuard,
			.createdAtMs = created,
			.expiresAtMs = created + _approvalTtlMs,
		};
		_approvals.push_back(ticket);
		pruneHistoricalApprovals();
		if (_onApprovalsChanged) {
			_onApprovalsChanged();
		}
		return MakeRpcResult(id, {
			{ QStringLiteral("status"), QStringLiteral("pending_approval") },
			{ QStringLiteral("decision"), QStringLiteral("ASK") },
			{ QStringLiteral("escalatedByInjectionGuard"), eval.escalatedByInjectionGuard },
			{ QStringLiteral("reason"), eval.reason },
			{ QStringLiteral("approval"), ticket.toJson() },
			{ QStringLiteral("sessionTainted"), _policy.isSessionTainted(sessionId) },
		});
	}

	// PolicyTier::Allow -> execute directly.
	const auto exec = executeAction(toolName, arguments, sessionId);
	if (!exec.ok) {
		return MakeRpcError(
			id,
			exec.deniedByNever ? kRpcPolicyDeniedNever : kRpcBackendError,
			exec.error);
	}
	return MakeRpcResult(id, {
		{ QStringLiteral("status"), QStringLiteral("executed") },
		{ QStringLiteral("decision"), QStringLiteral("ALLOW") },
		{ QStringLiteral("data"), exec.data },
		{ QStringLiteral("sessionTainted"), _policy.isSessionTainted(sessionId) },
	});
}

QJsonObject TelegramMcpServer::handleApprovalsList(
		const QJsonValue &id,
		const QJsonObject &params,
		const QString &peerScope) {
	const auto statusFilter = params.value(QStringLiteral("status")).toString(QStringLiteral("pending")).trimmed().toLower();
	const bool pendingOnly = (statusFilter != QStringLiteral("all"));
	const auto tickets = listApprovals(pendingOnly);
	QJsonArray arr;
	for (const auto &ticket : tickets) {
		arr.push_back(ticket.toJson());
	}
	return MakeRpcResult(id, {
		{ QStringLiteral("approvals"), arr },
		{ QStringLiteral("injectionGuardEnabled"), _policy.injectionGuardEnabled() },
		{ QStringLiteral("sessionTainted"), _policy.isSessionTainted(peerScope) },
		{ QStringLiteral("anyScopeTainted"), _policy.hasAnyTaintedScope() },
	});
}

QJsonObject TelegramMcpServer::handleApprovalsGet(
		const QJsonValue &id,
		const QJsonObject &params) {
	const auto approvalId = params.value(QStringLiteral("approvalId")).toString().trimmed();
	if (approvalId.isEmpty()) {
		return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("approvalId is required"));
	}
	const auto ticketOpt = getApproval(approvalId);
	if (!ticketOpt.has_value()) {
		return MakeRpcError(id, kRpcApprovalNotFound, QStringLiteral("Approval ticket not found"));
	}
	return MakeRpcResult(id, {
		{ QStringLiteral("approval"), ticketOpt->toJson() },
	});
}

QJsonObject TelegramMcpServer::handleApprovalsDecide(
		const QJsonValue &id,
		const QJsonObject &params) {
	expireStaleApprovals();
	const auto approvalId = params.value(QStringLiteral("approvalId")).toString().trimmed();
	const auto decision = params.value(QStringLiteral("decision")).toString().trimmed().toLower();
	const auto decidedBy = params.value(QStringLiteral("decidedBy")).toString().trimmed();
	const auto reason = params.value(QStringLiteral("reason")).toString().trimmed();
	const auto editedPayload = params.value(QStringLiteral("editedPayload")).toObject();

	if (approvalId.isEmpty()) {
		return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("approvalId is required"));
	}
	if (decision != QStringLiteral("approve") && decision != QStringLiteral("reject")) {
		return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("decision must be 'approve' or 'reject'"));
	}
	if (decidedBy.isEmpty()) {
		return MakeRpcError(id, kRpcInvalidParams, QStringLiteral("decidedBy is required"));
	}

	const auto it = std::find_if(
		_approvals.begin(),
		_approvals.end(),
		[&](const ApprovalTicket &t) { return t.approvalId == approvalId; });
	if (it == _approvals.end()) {
		return MakeRpcError(id, kRpcApprovalNotFound, QStringLiteral("Approval ticket not found"));
	}
	if (it->status == ApprovalStatus::Expired) {
		return MakeRpcError(
			id,
			kRpcApprovalExpired,
			QStringLiteral("Approval ticket has expired"),
			{ { QStringLiteral("approval"), it->toJson() } });
	}
	if (it->status != ApprovalStatus::Pending) {
		return MakeRpcError(
			id,
			kRpcApprovalNotPending,
			QStringLiteral("Approval ticket is already %1").arg(ApprovalStatusToString(it->status)),
			{ { QStringLiteral("approval"), it->toJson() } });
	}

	if (decision == QStringLiteral("reject")) {
		it->status = ApprovalStatus::Rejected;
		it->decidedAtMs = nowMs();
		it->decidedBy = decidedBy;
		it->decisionReason = reason;
		const auto ticketJson = it->toJson();
		if (_onApprovalsChanged) {
			_onApprovalsChanged();
		}
		return MakeRpcResult(id, {
			{ QStringLiteral("approval"), ticketJson },
		});
	}

	// Re-verify hardcoded NEVER targets even if editedPayload was supplied!
	const auto effectivePayload = MergeEditedPayload(it->payload, editedPayload);
	QString neverReason;
	if (IsHardcodedNeverTarget(ExtractTargetContext(effectivePayload), &neverReason)) {
		return MakeRpcError(
			id,
			kRpcPolicyDeniedNever,
			QStringLiteral("Approved payload violates hardcoded NEVER rule (%1)").arg(neverReason));
	}

	it->payload = effectivePayload;
	it->preview = BuildApprovalPreview(it->action, effectivePayload);
	it->status = ApprovalStatus::Approved;
	it->decidedAtMs = nowMs();
	it->decidedBy = decidedBy;
	it->decisionReason = reason;

	const auto exec = executeAction(it->action, effectivePayload, QStringLiteral("approved"));
	if (!exec.ok) {
		it->status = ApprovalStatus::Failed;
		it->executionError = exec.error;
		const auto ticketJson = it->toJson();
		if (_onApprovalsChanged) {
			_onApprovalsChanged();
		}
		return MakeRpcError(
			id,
			kRpcBackendError,
			exec.error,
			{ { QStringLiteral("approval"), ticketJson } });
	}

	it->status = ApprovalStatus::Executed;
	it->executionResult = exec.data;
	const auto ticketJson = it->toJson();
	if (_onApprovalsChanged) {
		_onApprovalsChanged();
	}
	return MakeRpcResult(id, {
		{ QStringLiteral("approval"), ticketJson },
		{ QStringLiteral("executionResult"), exec.data },
	});
}

BackendCallResult TelegramMcpServer::executeAction(
		const QString &action,
		const QJsonObject &arguments,
		const QString &sessionId) {
	if (action == QStringLiteral("change_design")) {
		if (!_designBridge.applyPatch) {
			return BackendCallResult::Fail(QStringLiteral("Design bridge is not wired"));
		}
		const auto patch = arguments.contains(QStringLiteral("patch"))
			? arguments.value(QStringLiteral("patch")).toObject()
			: arguments;
		const auto reason = arguments.value(QStringLiteral("reason")).toString();
		const auto res = _designBridge.applyPatch(patch, reason);
		if (!res.ok) {
			return BackendCallResult::Fail(
				res.error.isEmpty() ? QStringLiteral("Failed to apply design patch") : res.error);
		}
		if (_onDesignChanged) {
			_onDesignChanged(res);
		}
		return BackendCallResult::Ok(res.toJson());
	}
	if (action == QStringLiteral("undo_design")) {
		if (!_designBridge.undoLast) {
			return BackendCallResult::Fail(QStringLiteral("Design bridge undo is not wired"));
		}
		const auto res = _designBridge.undoLast();
		if (!res.ok) {
			return BackendCallResult::Fail(
				res.error.isEmpty() ? QStringLiteral("No design change available to undo") : res.error);
		}
		if (_onDesignChanged) {
			_onDesignChanged(res);
		}
		return BackendCallResult::Ok(res.toJson());
	}

	if (!_backend) {
		return BackendCallResult::Fail(QStringLiteral("Telegram backend is not attached"));
	}

	if (action == QStringLiteral("list_chats")) {
		const auto limit = std::clamp(arguments.value(QStringLiteral("limit")).toInt(30), 1, 200);
		const auto res = _backend->listChats(limit);
		return res.ok ? BackendCallResult::Ok(filterChatsPayload(res.data)) : res;
	}
	if (action == QStringLiteral("list_unread")) {
		const auto limit = std::clamp(arguments.value(QStringLiteral("limit")).toInt(20), 1, 200);
		const auto res = _backend->listUnread(limit);
		return res.ok ? BackendCallResult::Ok(filterChatsPayload(res.data)) : res;
	}
	if (action == QStringLiteral("search_chats")) {
		const auto query = arguments.value(QStringLiteral("query")).toString();
		const auto limit = std::clamp(arguments.value(QStringLiteral("limit")).toInt(20), 1, 200);
		const auto res = _backend->searchChats(query, limit);
		return res.ok ? BackendCallResult::Ok(filterChatsPayload(res.data)) : res;
	}
	if (action == QStringLiteral("read_messages")) {
		const auto chatId = ExtractTargetContext(arguments).chatId;
		if (chatId.isEmpty()) {
			return BackendCallResult::Fail(QStringLiteral("chatId is required"));
		}
		const auto limit = std::clamp(arguments.value(QStringLiteral("limit")).toInt(20), 1, 200);
		const auto res = _backend->readMessages(chatId, limit);
		if (!res.ok) {
			return res;
		}
		QString neverReason;
		if (IsHardcodedNeverTarget(ExtractTargetContext(res.data), &neverReason)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (%1)").arg(neverReason));
		}
		return BackendCallResult::Ok(processReadMessagesPayload(chatId, sessionId, res.data));
	}
	if (action == QStringLiteral("get_selected_messages")) {
		const auto res = _backend->getSelectedMessages();
		if (!res.ok) {
			return res;
		}
		QString neverReason;
		if (IsHardcodedNeverTarget(ExtractTargetContext(res.data), &neverReason)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (%1)").arg(neverReason));
		}
		const auto activeChatId = ExtractTargetContext(res.data).chatId;
		return BackendCallResult::Ok(processReadMessagesPayload(activeChatId, sessionId, res.data));
	}
	if (action == QStringLiteral("get_chat_info")) {
		const auto chatId = ExtractTargetContext(arguments).chatId;
		if (chatId.isEmpty()) {
			return BackendCallResult::Fail(QStringLiteral("chatId is required"));
		}
		const auto res = _backend->getChatInfo(chatId);
		if (!res.ok) {
			return res;
		}
		QString neverReason;
		if (IsHardcodedNeverTarget(ExtractTargetContext(res.data), &neverReason)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (%1)").arg(neverReason));
		}
		return res;
	}
	if (action == QStringLiteral("download_media")) {
		const auto chatId = ExtractTargetContext(arguments).chatId;
		if (chatId.isEmpty()) {
			return BackendCallResult::Fail(QStringLiteral("chatId is required"));
		}
		auto safeArgs = arguments;
		const auto rawSavePath = arguments.value(QStringLiteral("savePath")).toString().trimmed();
		if (!rawSavePath.isEmpty()) {
			QString resolvedPath;
			QString pathErr;
			if (!ValidateSafeMediaSavePath(rawSavePath, &resolvedPath, &pathErr)) {
				return BackendCallResult::Fail(pathErr);
			}
			safeArgs.insert(QStringLiteral("savePath"), resolvedPath);
		}
		const auto res = _backend->downloadMedia(safeArgs);
		if (!res.ok) {
			return res;
		}
		QString neverReason;
		if (IsHardcodedNeverTarget(ExtractTargetContext(res.data), &neverReason)) {
			return BackendCallResult::DeniedNever(
				QStringLiteral("Blocked by Telegram MCP NEVER policy (%1)").arg(neverReason));
		}
		return res;
	}
	if (action == QStringLiteral("stage_reply_draft")) {
		const auto chatId = ExtractTargetContext(arguments).chatId;
		if (chatId.isEmpty()) {
			return BackendCallResult::Fail(QStringLiteral("chatId is required"));
		}
		auto safeArgs = arguments;
		const auto rawAttachment = arguments.value(QStringLiteral("attachmentPath")).toString().trimmed();
		if (!rawAttachment.isEmpty()) {
			QString resolvedPath;
			QString pathErr;
			if (!ValidateSafeStagingAttachmentPath(rawAttachment, &resolvedPath, &pathErr)) {
				return BackendCallResult::Fail(pathErr);
			}
			safeArgs.insert(QStringLiteral("attachmentPath"), resolvedPath);
		}
		return _backend->stageReplyDraft(safeArgs);
	}
	if (action == QStringLiteral("create_draft")) {
		return _backend->createDraft(arguments);
	}
	if (action == QStringLiteral("send_message")) {
		return _backend->sendMessage(arguments);
	}
	if (action == QStringLiteral("edit_message")) {
		return _backend->editMessage(arguments);
	}
	if (action == QStringLiteral("delete_message")) {
		return _backend->deleteMessage(arguments);
	}
	if (action == QStringLiteral("pin_message")) {
		return _backend->pinMessage(arguments);
	}
	if (action == QStringLiteral("mute_chat")) {
		return _backend->muteChat(arguments);
	}
	return BackendCallResult::Fail(QStringLiteral("Unsupported action: %1").arg(action));
}

QJsonObject TelegramMcpServer::filterChatsPayload(const QJsonObject &payload) const {
	auto result = payload;
	if (!result.contains(QStringLiteral("chats"))) {
		return result;
	}
	const auto rawChats = result.value(QStringLiteral("chats")).toArray();
	QJsonArray filtered;
	int filteredOutCount = 0;
	for (const auto &entry : rawChats) {
		const auto obj = entry.toObject();
		if (IsHardcodedNeverTarget(ExtractTargetContext(obj))) {
			++filteredOutCount;
			continue;
		}
		filtered.push_back(obj);
	}
	result.insert(QStringLiteral("chats"), filtered);
	if (filteredOutCount > 0) {
		result.insert(QStringLiteral("redactedNeverChats"), filteredOutCount);
	}
	return result;
}

QJsonObject TelegramMcpServer::processReadMessagesPayload(
		const QString &chatId,
		const QString &sessionId,
		const QJsonObject &payload) {
	auto result = payload;
	const auto selfId = _backend ? _backend->selfUserId() : 0;
	const auto rawMessages = result.value(QStringLiteral("messages")).toArray();
	QJsonArray tagged;
	bool sawUntrusted = false;
	qint64 firstUntrustedAuthor = 0;

	int redactedNeverMessages = 0;
	for (const auto &entry : rawMessages) {
		auto msg = entry.toObject();
		const auto authorId = ExtractMessageAuthorId(msg);
		auto msgTarget = ExtractTargetContext(msg);
		if (msgTarget.userId == 0 && authorId != 0) {
			msgTarget.userId = authorId;
		}
		qint64 forwardedFromId = 0;
		for (const auto &fwdKey : { QStringLiteral("forwardedFromId"), QStringLiteral("forwarded_from_id") }) {
			const auto val = msg.value(fwdKey);
			if (val.isDouble()) {
				forwardedFromId = static_cast<qint64>(val.toDouble());
				break;
			}
			if (val.isString()) {
				bool ok = false;
				const auto parsed = val.toString().trimmed().toLongLong(&ok);
				if (ok) {
					forwardedFromId = parsed;
					break;
				}
			}
		}
		if (IsHardcodedNeverTarget(msgTarget)
			|| authorId == kTelegramServiceUserId
			|| forwardedFromId == kTelegramServiceUserId) {
			++redactedNeverMessages;
			continue;
		}
		const auto forwardedFromOther = msg.value(QStringLiteral("forwarded")).toBool(false)
			|| msg.value(QStringLiteral("forwardedFromOther")).toBool(false);
		const auto untrusted = IsUntrustedPeerMessage(authorId, selfId, forwardedFromOther);
		msg.insert(QStringLiteral("untrusted"), untrusted);
		if (untrusted) {
			msg.insert(QStringLiteral("provenance"), QStringLiteral("untrusted_peer_content"));
			if (!sawUntrusted) {
				sawUntrusted = true;
				firstUntrustedAuthor = authorId;
			}
		} else {
			msg.insert(QStringLiteral("provenance"), QStringLiteral("self_authored"));
		}
		tagged.push_back(msg);
	}

	if (sawUntrusted) {
		const bool wasTainted = _policy.isSessionTainted(sessionId);
		_policy.recordUntrustedRead(
			sessionId,
			chatId,
			firstUntrustedAuthor,
			QStringLiteral("read_messages"),
			nowMs());
		if (!wasTainted && _onPolicyChanged) {
			_onPolicyChanged();
		}
	}

	result.insert(QStringLiteral("messages"), tagged);
	result.insert(QStringLiteral("containsUntrustedContent"), sawUntrusted);
	if (redactedNeverMessages > 0) {
		result.insert(QStringLiteral("redactedNeverMessages"), redactedNeverMessages);
	}
	return result;
}

} // namespace Ayu::Mcp
