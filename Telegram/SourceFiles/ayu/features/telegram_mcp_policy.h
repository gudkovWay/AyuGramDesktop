#pragma once

#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace Ayu::Mcp {

inline constexpr qint64 kTelegramServiceUserId = 777000;
inline constexpr auto kPolicySchemaVersion = "telegram-mcp/v1";

enum class PolicyTier {
	Allow,
	Ask,
	Never,
};

[[nodiscard]] QString PolicyTierToString(PolicyTier tier);
[[nodiscard]] std::optional<PolicyTier> PolicyTierFromString(const QString &value);

struct TargetContext {
	QString chatId = {};
	qint64 peerId = 0;
	qint64 userId = 0;
	QString chatType = {}; // "private", "group", "supergroup", "channel", "secret", "saved"
	bool isSecretChat = false;
};

struct PolicyEvaluation {
	PolicyTier decision = PolicyTier::Never;
	PolicyTier configuredTier = PolicyTier::Never;
	bool escalatedByInjectionGuard = false;
	bool locked = false;
	QString reason;

	[[nodiscard]] QJsonObject toJson() const;
};

struct PolicyRuleDescriptor {
	QString action;
	QString label;
	PolicyTier configuredTier = PolicyTier::Ask;
	PolicyTier effectiveTier = PolicyTier::Ask;
	bool locked = false;
	bool mutating = false;

	[[nodiscard]] QJsonObject toJson() const;
};

struct TaintRecord {
	QString sessionId;
	QString chatId;
	qint64 authorId = 0;
	QString reason;
	qint64 recordedAtMs = 0;

	[[nodiscard]] QJsonObject toJson() const;
};

enum class PolicyUpdateError {
	None,
	UnknownAction,
	LockedNeverRule,
	LooseningForbiddenViaMcp,
	InvalidTier,
};

struct PolicyUpdateResult {
	bool ok = false;
	PolicyUpdateError error = PolicyUpdateError::None;
	QString message;
};

[[nodiscard]] bool IsHardcodedNeverTarget(
	const TargetContext &target,
	QString *reasonOut = nullptr);

[[nodiscard]] TargetContext ExtractTargetContext(const QJsonObject &arguments);

[[nodiscard]] bool IsUntrustedPeerMessage(
	qint64 authorId,
	qint64 selfUserId,
	bool forwardedFromOther = false);

class PolicyEngine final {
public:
	PolicyEngine();

	[[nodiscard]] PolicyEvaluation evaluate(
		const QString &action,
		const TargetContext &target = {},
		const QString &sessionId = QStringLiteral("default")) const;

	// Hardcoded NEVER rules cannot be overridden even by config.
	// Loosening via MCP is always rejected.
	[[nodiscard]] PolicyUpdateResult setRule(
		const QString &action,
		PolicyTier tier,
		bool fromMcp);

	// Loads user config overrides while strictly preserving hardcoded NEVER
	// invariants (secret_chats and telegram_service_777000).
	[[nodiscard]] QStringList applyConfig(const QJsonObject &config);

	[[nodiscard]] PolicyUpdateResult setInjectionGuardEnabled(
		bool enabled,
		bool fromMcp);

	[[nodiscard]] bool injectionGuardEnabled() const;
	[[nodiscard]] bool isSessionTainted(
		const QString &sessionId = QStringLiteral("default")) const;
	[[nodiscard]] bool hasAnyTaintedScope() const;

	void recordUntrustedRead(
		const QString &sessionId,
		const QString &chatId,
		qint64 authorId,
		const QString &reason = QStringLiteral("untrusted_peer_message"),
		qint64 nowMs = 0);

	// Local owner-only reset (never exposed via MCP tools).
	void resetTaintForLocalOwner();

	[[nodiscard]] bool isMutatingAction(const QString &action) const;
	[[nodiscard]] std::vector<PolicyRuleDescriptor> rules(
		const QString &sessionId = QStringLiteral("default")) const;
	[[nodiscard]] const std::vector<TaintRecord> &taintRecords() const;
	[[nodiscard]] QJsonObject toStatusJson(
		const QString &sessionId = QStringLiteral("default")) const;

private:
	struct RuleEntry {
		QString action;
		QString label;
		PolicyTier tier = PolicyTier::Ask;
		bool locked = false;
		bool mutating = false;
		bool localOnly = false;
	};

	static int tierStrictness(PolicyTier tier);

	std::vector<RuleEntry> _rules;
	bool _injectionGuardEnabled = true;
	std::set<QString> _taintedSessions;
	std::vector<TaintRecord> _taintRecords;
};

} // namespace Ayu::Mcp
