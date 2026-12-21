#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QString>
#include <cstdint>
#include <optional>
#include <vector>

namespace Ayu::Mcp {

inline constexpr int kRpcParseError = -32700;
inline constexpr int kRpcInvalidRequest = -32600;
inline constexpr int kRpcMethodNotFound = -32601;
inline constexpr int kRpcInvalidParams = -32602;
inline constexpr int kRpcInternalError = -32603;

inline constexpr int kRpcPolicyDeniedNever = -32003;
inline constexpr int kRpcApprovalNotFound = -32004;
inline constexpr int kRpcApprovalExpired = -32005;
inline constexpr int kRpcApprovalNotPending = -32006;
inline constexpr int kRpcPolicyLooseningForbidden = -32010;
inline constexpr int kRpcBackendError = -32020;

inline constexpr qint64 kDefaultApprovalTtlMs = 5 * 60 * 1000; // 300s
inline constexpr int kMaxRpcFrameBytes = 8 * 1024 * 1024;

struct JsonRpcRequest {
	QJsonValue id = QJsonValue::Null;
	QString method;
	QJsonObject params;
	bool hasId = false;
};

enum class ApprovalStatus {
	Pending,
	Approved,
	Executed,
	Rejected,
	Expired,
	Failed,
};

[[nodiscard]] QString ApprovalStatusToString(ApprovalStatus status);
[[nodiscard]] std::optional<ApprovalStatus> ApprovalStatusFromString(const QString &value);

struct ApprovalTicket {
	QString approvalId = {};
	QString action = {};
	QString source = {};
	QString chatId = {};
	QString chatTitle = {};
	QString preview = {};
	QJsonObject payload = {};
	ApprovalStatus status = ApprovalStatus::Pending;
	bool escalatedByInjectionGuard = false;
	qint64 createdAtMs = 0;
	qint64 expiresAtMs = 0;
	std::optional<qint64> decidedAtMs = std::nullopt;
	QString decidedBy = {};
	QString decisionReason = {};
	std::optional<QJsonObject> executionResult = std::nullopt;
	QString executionError = {};

	[[nodiscard]] QJsonObject toJson() const;
};

[[nodiscard]] std::optional<JsonRpcRequest> ParseRpcRequest(
	const QJsonObject &frame,
	QString *errorOut = nullptr);

[[nodiscard]] QJsonObject MakeRpcResult(
	const QJsonValue &id,
	const QJsonObject &result);

[[nodiscard]] QJsonObject MakeRpcError(
	const QJsonValue &id,
	int code,
	const QString &message,
	const QJsonObject &data = {});

[[nodiscard]] QByteArray EncodeNdjsonFrame(const QJsonObject &frame);

[[nodiscard]] QString SourceLabelForAction(const QString &action);
[[nodiscard]] QString BuildApprovalPreview(
	const QString &action,
	const QJsonObject &payload);

// Canonical MCP tool descriptors exposed to LLM clients (note: approvals.decide
// is intentionally excluded — LLMs can never self-approve pending tickets).
[[nodiscard]] QJsonArray McpToolDefinitions();

class FrameDecoder final {
public:
	[[nodiscard]] std::vector<QJsonObject> append(const QByteArray &bytes);
	[[nodiscard]] bool failed() const;
	void reset();

private:
	QByteArray _pending;
	bool _failed = false;
};

} // namespace Ayu::Mcp
