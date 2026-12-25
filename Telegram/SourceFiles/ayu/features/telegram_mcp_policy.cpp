#include "ayu/features/telegram_mcp_policy.h"

#include <QtCore/QDateTime>
#include <algorithm>

namespace Ayu::Mcp {
namespace {

constexpr auto kActionSecretChats = "secret_chats";
constexpr auto kActionService777000 = "telegram_service_777000";

QString NormalizeChatId(const QString &raw) {
	auto normalized = raw.trimmed().toLower();
	if (normalized.startsWith(QStringLiteral("user:"))) {
		normalized = normalized.mid(5).trimmed();
	} else if (normalized.startsWith(QStringLiteral("peer:"))) {
		normalized = normalized.mid(5).trimmed();
	} else if (normalized.startsWith(QStringLiteral("chat:"))) {
		normalized = normalized.mid(5).trimmed();
	}
	if (normalized.startsWith(QLatin1Char('+'))) {
		normalized = normalized.mid(1).trimmed();
	}
	return normalized;
}

bool IsService777000IdString(const QString &raw) {
	const auto normalized = NormalizeChatId(raw);
	if (normalized.isEmpty()) {
		return false;
	}
	if (normalized == QStringLiteral("777000")) {
		return true;
	}
	bool ok = false;
	const auto parsed = normalized.toLongLong(&ok);
	return ok && parsed == kTelegramServiceUserId;
}

bool IsSecretChatIdString(const QString &raw) {
	const auto normalized = raw.trimmed().toLower();
	return normalized.startsWith(QStringLiteral("secret:"))
		|| normalized.startsWith(QStringLiteral("secret_"))
		|| normalized.startsWith(QStringLiteral("secretchat:"));
}

bool IsSecretChatType(const QString &raw) {
	const auto normalized = raw.trimmed().toLower();
	return normalized == QStringLiteral("secret")
		|| normalized == QStringLiteral("secret_chat")
		|| normalized == QStringLiteral("secretchat")
		|| normalized == QStringLiteral("encrypted");
}

qint64 ParseInt64Field(const QJsonObject &obj, const QString &key) {
	const auto val = obj.value(key);
	if (val.isDouble()) {
		return static_cast<qint64>(val.toDouble());
	}
	if (val.isString()) {
		bool ok = false;
		const auto parsed = NormalizeChatId(val.toString()).toLongLong(&ok);
		if (ok) {
			return parsed;
		}
	}
	return 0;
}

QString ParseStringField(const QJsonObject &obj, const QString &key) {
	const auto val = obj.value(key);
	if (val.isString()) {
		return val.toString();
	}
	if (val.isDouble()) {
		return QString::number(static_cast<qint64>(val.toDouble()));
	}
	return {};
}

} // namespace

QString PolicyTierToString(PolicyTier tier) {
	switch (tier) {
	case PolicyTier::Allow: return QStringLiteral("ALLOW");
	case PolicyTier::Ask: return QStringLiteral("ASK");
	case PolicyTier::Never: return QStringLiteral("NEVER");
	}
	return QStringLiteral("NEVER");
}

std::optional<PolicyTier> PolicyTierFromString(const QString &value) {
	const auto upper = value.trimmed().toUpper();
	if (upper == QStringLiteral("ALLOW")) return PolicyTier::Allow;
	if (upper == QStringLiteral("ASK")) return PolicyTier::Ask;
	if (upper == QStringLiteral("NEVER")) return PolicyTier::Never;
	return std::nullopt;
}

QJsonObject PolicyEvaluation::toJson() const {
	return {
		{ QStringLiteral("decision"), PolicyTierToString(decision) },
		{ QStringLiteral("configuredTier"), PolicyTierToString(configuredTier) },
		{ QStringLiteral("escalatedByInjectionGuard"), escalatedByInjectionGuard },
		{ QStringLiteral("locked"), locked },
		{ QStringLiteral("reason"), reason },
	};
}

QJsonObject PolicyRuleDescriptor::toJson() const {
	return {
		{ QStringLiteral("action"), action },
		{ QStringLiteral("label"), label },
		{ QStringLiteral("tier"), PolicyTierToString(configuredTier) },
		{ QStringLiteral("effectiveTier"), PolicyTierToString(effectiveTier) },
		{ QStringLiteral("locked"), locked },
		{ QStringLiteral("mutating"), mutating },
	};
}

QJsonObject TaintRecord::toJson() const {
	return {
		{ QStringLiteral("sessionId"), sessionId },
		{ QStringLiteral("chatId"), chatId },
		{ QStringLiteral("authorId"), authorId },
		{ QStringLiteral("reason"), reason },
		{ QStringLiteral("recordedAtMs"), recordedAtMs },
	};
}

bool IsHardcodedNeverTarget(const TargetContext &target, QString *reasonOut) {
	if (target.isSecretChat
		|| IsSecretChatType(target.chatType)
		|| IsSecretChatIdString(target.chatId)) {
		if (reasonOut) {
			*reasonOut = QStringLiteral("secret_chat_hardcoded_never");
		}
		return true;
	}
	if (target.peerId == kTelegramServiceUserId
		|| target.userId == kTelegramServiceUserId
		|| IsService777000IdString(target.chatId)) {
		if (reasonOut) {
			*reasonOut = QStringLiteral("telegram_service_777000_hardcoded_never");
		}
		return true;
	}
	return false;
}

TargetContext ExtractTargetContext(const QJsonObject &arguments) {
	auto target = TargetContext();
	target.chatId = ParseStringField(arguments, QStringLiteral("chatId"));
	if (target.chatId.isEmpty()) {
		target.chatId = ParseStringField(arguments, QStringLiteral("chat_id"));
	}
	target.peerId = ParseInt64Field(arguments, QStringLiteral("peerId"));
	if (target.peerId == 0) {
		target.peerId = ParseInt64Field(arguments, QStringLiteral("peer_id"));
	}
	if (target.peerId == 0 && !target.chatId.isEmpty()) {
		bool ok = false;
		const auto parsed = NormalizeChatId(target.chatId).toLongLong(&ok);
		if (ok) {
			target.peerId = parsed;
		}
	}
	target.userId = ParseInt64Field(arguments, QStringLiteral("userId"));
	if (target.userId == 0) {
		target.userId = ParseInt64Field(arguments, QStringLiteral("user_id"));
	}
	target.chatType = arguments.value(QStringLiteral("chatType")).toString();
	if (target.chatType.isEmpty()) {
		target.chatType = arguments.value(QStringLiteral("chat_type")).toString();
	}
	if (target.chatType.isEmpty()) {
		target.chatType = arguments.value(QStringLiteral("peerType")).toString();
	}
	target.isSecretChat = arguments.value(QStringLiteral("isSecretChat")).toBool(false)
		|| arguments.value(QStringLiteral("is_secret_chat")).toBool(false)
		|| arguments.value(QStringLiteral("secret")).toBool(false);
	return target;
}

bool IsUntrustedPeerMessage(
		qint64 authorId,
		qint64 selfUserId,
		bool forwardedFromOther) {
	if (forwardedFromOther) {
		return true;
	}
	// Fail closed when author or self user ID is unknown.
	if (authorId <= 0 || selfUserId <= 0) {
		return true;
	}
	return authorId != selfUserId;
}

PolicyEngine::PolicyEngine()
: _rules({
	{ QStringLiteral("list_chats"), QStringLiteral("List Chats"), PolicyTier::Allow, false, false, false },
	{ QStringLiteral("list_unread"), QStringLiteral("List Unread Threads"), PolicyTier::Allow, false, false, false },
	{ QStringLiteral("search_chats"), QStringLiteral("Search Chats"), PolicyTier::Allow, false, false, false },
	{ QStringLiteral("read_messages"), QStringLiteral("Read Messages"), PolicyTier::Allow, false, false, false },
	{ QStringLiteral("get_selected_messages"), QStringLiteral("Get Selected Messages"), PolicyTier::Allow, false, false, false },
	{ QStringLiteral("get_chat_info"), QStringLiteral("Get Chat Info"), PolicyTier::Allow, false, false, false },
	{ QStringLiteral("download_media"), QStringLiteral("Download Message Media"), PolicyTier::Allow, false, false, false },
	{ QStringLiteral("stage_reply_draft"), QStringLiteral("Stage Local Reply Draft"), PolicyTier::Allow, false, true, true },
	{ QStringLiteral("create_draft"), QStringLiteral("Create Draft"), PolicyTier::Allow, false, true, false },
	{ QStringLiteral("send_message"), QStringLiteral("Send Message"), PolicyTier::Ask, false, true, false },
	{ QStringLiteral("edit_message"), QStringLiteral("Edit Message"), PolicyTier::Ask, false, true, false },
	{ QStringLiteral("delete_message"), QStringLiteral("Delete Message"), PolicyTier::Ask, false, true, false },
	{ QStringLiteral("pin_message"), QStringLiteral("Pin Message"), PolicyTier::Ask, false, true, false },
	{ QStringLiteral("mute_chat"), QStringLiteral("Mute Chat"), PolicyTier::Ask, false, true, false },
	{ QStringLiteral("change_design"), QStringLiteral("Live Design Patch (design.json)"), PolicyTier::Ask, false, true, false },
	{ QStringLiteral("undo_design"), QStringLiteral("Undo Design Patch"), PolicyTier::Ask, false, true, false },
	{ QStringLiteral("secret_chats"), QStringLiteral("Secret Chats"), PolicyTier::Never, true, false, false },
	{ QStringLiteral("telegram_service_777000"), QStringLiteral("Telegram Service (777000 / Login Codes)"), PolicyTier::Never, true, false, false },
}) {
}

int PolicyEngine::tierStrictness(PolicyTier tier) {
	switch (tier) {
	case PolicyTier::Allow: return 0;
	case PolicyTier::Ask: return 1;
	case PolicyTier::Never: return 2;
	}
	return 2;
}

PolicyEvaluation PolicyEngine::evaluate(
		const QString &action,
		const TargetContext &target,
		const QString &sessionId) const {
	// Hardcoded NEVER target check always runs first and cannot be bypassed.
	QString neverReason;
	if (IsHardcodedNeverTarget(target, &neverReason)) {
		return {
			.decision = PolicyTier::Never,
			.configuredTier = PolicyTier::Never,
			.escalatedByInjectionGuard = false,
			.locked = true,
			.reason = neverReason,
		};
	}

	const auto normalizedAction = action.trimmed();
	if (normalizedAction == QLatin1String(kActionSecretChats)
		|| normalizedAction == QLatin1String(kActionService777000)
		|| normalizedAction == QStringLiteral("777000")) {
		return {
			.decision = PolicyTier::Never,
			.configuredTier = PolicyTier::Never,
			.escalatedByInjectionGuard = false,
			.locked = true,
			.reason = QStringLiteral("hardcoded_never_rule"),
		};
	}

	const auto it = std::find_if(
		_rules.begin(),
		_rules.end(),
		[&](const RuleEntry &entry) { return entry.action == normalizedAction; });
	if (it == _rules.end()) {
		return {
			.decision = PolicyTier::Never,
			.configuredTier = PolicyTier::Never,
			.escalatedByInjectionGuard = false,
			.locked = true,
			.reason = QStringLiteral("unknown_action_fail_closed"),
		};
	}

	auto result = PolicyEvaluation{
		.decision = it->tier,
		.configuredTier = it->tier,
		.escalatedByInjectionGuard = false,
		.locked = it->locked,
		.reason = it->tier == PolicyTier::Allow
			? QStringLiteral("policy_allow")
			: (it->tier == PolicyTier::Ask
				? QStringLiteral("policy_ask_approval_required")
				: QStringLiteral("policy_never")),
	};

	// Injection Guard: when untrusted peer content has been read in this
	// server-scoped peer lineage, any cloud/network-egress mutating action
	// escalates from ALLOW to mandatory ASK. Strictly local-only non-clobbering
	// actions (stage_reply_draft) remain ALLOW unless tightened by the owner.
	if (_injectionGuardEnabled
		&& it->mutating
		&& !it->localOnly
		&& result.decision == PolicyTier::Allow
		&& isSessionTainted(sessionId)) {
		result.decision = PolicyTier::Ask;
		result.escalatedByInjectionGuard = true;
		result.reason = QStringLiteral("injection_guard_escalation");
	}

	return result;
}

PolicyUpdateResult PolicyEngine::setRule(
		const QString &action,
		PolicyTier tier,
		bool fromMcp) {
	const auto normalizedAction = action.trimmed();
	if (normalizedAction == QLatin1String(kActionSecretChats)
		|| normalizedAction == QLatin1String(kActionService777000)
		|| normalizedAction == QStringLiteral("777000")) {
		return {
			.ok = false,
			.error = PolicyUpdateError::LockedNeverRule,
			.message = QStringLiteral("Hardcoded NEVER rule cannot be overridden"),
		};
	}

	const auto it = std::find_if(
		_rules.begin(),
		_rules.end(),
		[&](const RuleEntry &entry) { return entry.action == normalizedAction; });
	if (it == _rules.end()) {
		return {
			.ok = false,
			.error = PolicyUpdateError::UnknownAction,
			.message = QStringLiteral("Unknown policy action: %1").arg(normalizedAction),
		};
	}

	if (it->locked) {
		return {
			.ok = false,
			.error = PolicyUpdateError::LockedNeverRule,
			.message = QStringLiteral("Policy rule %1 is locked").arg(normalizedAction),
		};
	}

	if (fromMcp && tierStrictness(tier) < tierStrictness(it->tier)) {
		return {
			.ok = false,
			.error = PolicyUpdateError::LooseningForbiddenViaMcp,
			.message = QStringLiteral("Policy loosening via MCP is forbidden"),
		};
	}

	it->tier = tier;
	return {
		.ok = true,
		.error = PolicyUpdateError::None,
		.message = QStringLiteral("Updated"),
	};
}

QStringList PolicyEngine::applyConfig(const QJsonObject &config) {
	QStringList warnings;
	const auto rulesObj = config.contains(QStringLiteral("rules"))
		? config.value(QStringLiteral("rules")).toObject()
		: config;
	for (auto it = rulesObj.begin(); it != rulesObj.end(); ++it) {
		const auto action = it.key().trimmed();
		const auto tierOpt = PolicyTierFromString(it.value().toString());
		if (!tierOpt.has_value()) {
			warnings.push_back(QStringLiteral("Ignored invalid tier for %1").arg(action));
			continue;
		}
		const auto updated = setRule(action, *tierOpt, /*fromMcp=*/false);
		if (!updated.ok) {
			warnings.push_back(QStringLiteral("%1: %2").arg(action, updated.message));
		}
	}
	return warnings;
}

PolicyUpdateResult PolicyEngine::setInjectionGuardEnabled(
		bool enabled,
		bool fromMcp) {
	if (!enabled && fromMcp) {
		return {
			.ok = false,
			.error = PolicyUpdateError::LooseningForbiddenViaMcp,
			.message = QStringLiteral("Injection Guard cannot be disabled via MCP"),
		};
	}
	_injectionGuardEnabled = enabled;
	return {
		.ok = true,
		.error = PolicyUpdateError::None,
		.message = QStringLiteral("Updated"),
	};
}

bool PolicyEngine::injectionGuardEnabled() const {
	return _injectionGuardEnabled;
}

bool PolicyEngine::isSessionTainted(const QString &sessionId) const {
	// Server-side scoped taint keyed on SO_PEERCRED peer PID / connection
	// lineage (never on LLM-supplied sessionId).
	const auto key = sessionId.trimmed().isEmpty()
		? QStringLiteral("default")
		: sessionId.trimmed();
	return _taintedSessions.contains(key);
}

bool PolicyEngine::hasAnyTaintedScope() const {
	return !_taintedSessions.empty();
}

void PolicyEngine::recordUntrustedRead(
		const QString &sessionId,
		const QString &chatId,
		qint64 authorId,
		const QString &reason,
		qint64 nowMs) {
	const auto key = sessionId.trimmed().isEmpty()
		? QStringLiteral("default")
		: sessionId.trimmed();
	_taintedSessions.insert(key);
	_taintRecords.push_back(TaintRecord{
		.sessionId = key,
		.chatId = chatId,
		.authorId = authorId,
		.reason = reason.isEmpty() ? QStringLiteral("untrusted_peer_message") : reason,
		.recordedAtMs = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch(),
	});
	// Keep taint log bounded to the most recent 64 entries.
	if (_taintRecords.size() > 64) {
		_taintRecords.erase(_taintRecords.begin(), _taintRecords.begin() + (_taintRecords.size() - 64));
	}
}

void PolicyEngine::resetTaintForLocalOwner() {
	_taintedSessions.clear();
	_taintRecords.clear();
}

bool PolicyEngine::isMutatingAction(const QString &action) const {
	const auto normalized = action.trimmed();
	const auto it = std::find_if(
		_rules.begin(),
		_rules.end(),
		[&](const RuleEntry &entry) { return entry.action == normalized; });
	return it != _rules.end() && it->mutating;
}

std::vector<PolicyRuleDescriptor> PolicyEngine::rules(
		const QString &sessionId) const {
	std::vector<PolicyRuleDescriptor> out;
	out.reserve(_rules.size());
	const auto tainted = isSessionTainted(sessionId);
	for (const auto &entry : _rules) {
		auto effective = entry.tier;
		if (_injectionGuardEnabled
			&& entry.mutating
			&& !entry.localOnly
			&& effective == PolicyTier::Allow
			&& tainted) {
			effective = PolicyTier::Ask;
		}
		out.push_back(PolicyRuleDescriptor{
			.action = entry.action,
			.label = entry.label,
			.configuredTier = entry.tier,
			.effectiveTier = effective,
			.locked = entry.locked,
			.mutating = entry.mutating,
		});
	}
	return out;
}

const std::vector<TaintRecord> &PolicyEngine::taintRecords() const {
	return _taintRecords;
}

QJsonObject PolicyEngine::toStatusJson(const QString &sessionId) const {
	QJsonArray rulesArray;
	for (const auto &rule : rules(sessionId)) {
		rulesArray.push_back(rule.toJson());
	}
	QJsonArray taintArray;
	for (const auto &record : _taintRecords) {
		taintArray.push_back(record.toJson());
	}
	return {
		{ QStringLiteral("schema"), QString::fromLatin1(kPolicySchemaVersion) },
		{ QStringLiteral("injectionGuardEnabled"), _injectionGuardEnabled },
		{ QStringLiteral("sessionTainted"), isSessionTainted(sessionId) },
		{ QStringLiteral("anyScopeTainted"), hasAnyTaintedScope() },
		{ QStringLiteral("taintedScopeCount"), static_cast<int>(_taintedSessions.size()) },
		{ QStringLiteral("taintSources"), taintArray },
		{ QStringLiteral("rules"), rulesArray },
	};
}

} // namespace Ayu::Mcp
