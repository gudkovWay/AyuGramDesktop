#include "ayu/ui/obsidian_design.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

namespace Ayu::Obsidian {
namespace {

constexpr auto kMaxUndoSnapshots = 64;
constexpr auto kMonochromeChromaThreshold = 0.035;
constexpr auto kDarkMinL = 0.74;
constexpr auto kDarkMaxL = 0.82;
constexpr auto kDarkMinC = 0.10;
constexpr auto kDarkMaxC = 0.16;

struct LinearRgb {
	double r = 0.0;
	double g = 0.0;
	double b = 0.0;
};

double SrgbToLinear(double c) {
	c = std::clamp(c, 0.0, 1.0);
	return (c <= 0.04045)
		? (c / 12.92)
		: std::pow((c + 0.055) / 1.055, 2.4);
}

double LinearToSrgb(double c) {
	c = std::clamp(c, 0.0, 1.0);
	return (c <= 0.0031308)
		? (12.92 * c)
		: (1.055 * std::pow(c, 1.0 / 2.4) - 0.055);
}

LinearRgb OklchToLinearRgb(const OklchColor &oklch) {
	const auto a = oklch.c * std::cos(oklch.hRad);
	const auto b = oklch.c * std::sin(oklch.hRad);

	const auto l_ = oklch.l + 0.3963377774 * a + 0.2158037573 * b;
	const auto m_ = oklch.l - 0.1055613458 * a - 0.0638541728 * b;
	const auto s_ = oklch.l - 0.0894841775 * a - 1.2914855480 * b;

	const auto l = l_ * l_ * l_;
	const auto m = m_ * m_ * m_;
	const auto s = s_ * s_ * s_;

	return {
		.r = +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
		.g = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
		.b = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s,
	};
}

bool InSrgbGamut(const LinearRgb &rgb) {
	constexpr auto eps = 1e-4;
	return rgb.r >= -eps && rgb.r <= 1.0 + eps
		&& rgb.g >= -eps && rgb.g <= 1.0 + eps
		&& rgb.b >= -eps && rgb.b <= 1.0 + eps;
}

QColor LinearRgbToQColor(const LinearRgb &rgb) {
	return QColor(
		std::clamp(static_cast<int>(std::lround(LinearToSrgb(rgb.r) * 255.0)), 0, 255),
		std::clamp(static_cast<int>(std::lround(LinearToSrgb(rgb.g) * 255.0)), 0, 255),
		std::clamp(static_cast<int>(std::lround(LinearToSrgb(rgb.b) * 255.0)), 0, 255));
}

bool ParseAccentLine(const QString &raw, QColor *out) {
	if (!out) return false;
	const auto trimmed = raw.trimmed();
	if (trimmed.isEmpty()) return false;
	if (ParseHexColor(trimmed, out)) {
		return true;
	}
	// Accept hex without leading '#' (e.g. "e99ddb")
	if (trimmed.size() == 6 || trimmed.size() == 8) {
		if (ParseHexColor(QStringLiteral("#") + trimmed, out)) {
			return true;
		}
	}
	// Accept "R,G,B" or "rgb(R, G, B)"
	static const auto rgbRe = QRegularExpression(
		QStringLiteral(R"(^(?:rgb\s*\(\s*)?(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*(\d{1,3})(?:\s*\))?$)"),
		QRegularExpression::CaseInsensitiveOption);
	const auto match = rgbRe.match(trimmed);
	if (match.hasMatch()) {
		const auto r = match.captured(1).toInt();
		const auto g = match.captured(2).toInt();
		const auto b = match.captured(3).toInt();
		if (r >= 0 && r <= 255 && g >= 0 && g <= 255 && b >= 0 && b <= 255) {
			*out = QColor(r, g, b);
			return true;
		}
	}
	return false;
}

QColor ResolveAccentForTokens(const AccentConfig &cfg) {
	if (cfg.mode == QStringLiteral("static")) {
		return cfg.fallback.isValid() ? cfg.fallback : QColor(0xE9, 0x9D, 0xDB);
	}
	return ReadLiveAccent(cfg.sourcePath, cfg.fallback);
}

bool ReadColorField(
		const QJsonObject &obj,
		const QString &key,
		QColor *target,
		QString *error) {
	if (!obj.contains(key)) return true;
	const auto val = obj.value(key);
	if (!val.isString()) {
		if (error) *error = QStringLiteral("Field '%1' must be a hex color string").arg(key);
		return false;
	}
	QColor parsed;
	if (!ParseHexColor(val.toString(), &parsed)) {
		if (error) *error = QStringLiteral("Invalid hex color for '%1': %2").arg(key, val.toString());
		return false;
	}
	*target = parsed;
	return true;
}

bool ReadIntField(
		const QJsonObject &obj,
		const QString &key,
		int minVal,
		int maxVal,
		int *target,
		QString *error) {
	if (!obj.contains(key)) return true;
	const auto val = obj.value(key);
	if (!val.isDouble()) {
		if (error) *error = QStringLiteral("Field '%1' must be an integer").arg(key);
		return false;
	}
	const auto d = val.toDouble();
	const auto rounded = static_cast<int>(std::lround(d));
	if (std::abs(d - rounded) > 1e-6 || rounded < minVal || rounded > maxVal) {
		if (error) {
			*error = QStringLiteral("Field '%1' out of range [%2, %3]")
				.arg(key).arg(minVal).arg(maxVal);
		}
		return false;
	}
	*target = rounded;
	return true;
}

bool ReadDoubleField(
		const QJsonObject &obj,
		const QString &key,
		double minVal,
		double maxVal,
		double *target,
		QString *error) {
	if (!obj.contains(key)) return true;
	const auto val = obj.value(key);
	if (!val.isDouble()) {
		if (error) *error = QStringLiteral("Field '%1' must be a number").arg(key);
		return false;
	}
	const auto d = val.toDouble();
	if (!std::isfinite(d) || d < minVal || d > maxVal) {
		if (error) {
			*error = QStringLiteral("Field '%1' out of range [%2, %3]")
				.arg(key).arg(minVal).arg(maxVal);
		}
		return false;
	}
	*target = d;
	return true;
}

bool ReadStringField(
		const QJsonObject &obj,
		const QString &key,
		QString *target,
		QString *error) {
	if (!obj.contains(key)) return true;
	const auto val = obj.value(key);
	if (!val.isString() || val.toString().trimmed().isEmpty()) {
		if (error) *error = QStringLiteral("Field '%1' must be a non-empty string").arg(key);
		return false;
	}
	*target = val.toString().trimmed();
	return true;
}

bool ApplyPatchIntoTokens(
		const QJsonObject &patch,
		DesignTokens *tokens,
		QString *error) {
	if (!tokens) return false;
	auto next = *tokens;

	if (patch.contains(QStringLiteral("schema"))) {
		const auto schema = patch.value(QStringLiteral("schema")).toString();
		if (schema != QLatin1String(kSchemaVersion)) {
			if (error) {
				*error = QStringLiteral("Unsupported schema '%1' (expected '%2')")
					.arg(schema, QLatin1String(kSchemaVersion));
			}
			return false;
		}
		next.schema = schema;
	}

	// Convenience flat aliases for MCP/agent tool ergonomics.
	if (patch.contains(QStringLiteral("bubble_radius"))) {
		if (!ReadIntField(patch, QStringLiteral("bubble_radius"), 0, 32, &next.radii.card, error)) {
			return false;
		}
	}
	if (patch.contains(QStringLiteral("bubbleRadius"))) {
		if (!ReadIntField(patch, QStringLiteral("bubbleRadius"), 0, 32, &next.radii.card, error)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("surfaces"))) {
		if (!patch.value(QStringLiteral("surfaces")).isObject()) {
			if (error) *error = QStringLiteral("'surfaces' must be an object");
			return false;
		}
		const auto s = patch.value(QStringLiteral("surfaces")).toObject();
		if (!ReadColorField(s, QStringLiteral("bg0"), &next.surfaces.bg0, error)
			|| !ReadColorField(s, QStringLiteral("bg1"), &next.surfaces.bg1, error)
			|| !ReadColorField(s, QStringLiteral("bg2"), &next.surfaces.bg2, error)
			|| !ReadColorField(s, QStringLiteral("bg3"), &next.surfaces.bg3, error)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("borders"))) {
		if (!patch.value(QStringLiteral("borders")).isObject()) {
			if (error) *error = QStringLiteral("'borders' must be an object");
			return false;
		}
		const auto b = patch.value(QStringLiteral("borders")).toObject();
		if (!ReadColorField(b, QStringLiteral("subtle"), &next.borders.subtle, error)
			|| !ReadColorField(b, QStringLiteral("default"), &next.borders.def, error)
			|| !ReadIntField(b, QStringLiteral("widthPx"), 1, 2, &next.borders.widthPx, error)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("text"))) {
		if (!patch.value(QStringLiteral("text")).isObject()) {
			if (error) *error = QStringLiteral("'text' must be an object");
			return false;
		}
		const auto t = patch.value(QStringLiteral("text")).toObject();
		if (!ReadColorField(t, QStringLiteral("primary"), &next.text.primary, error)
			|| !ReadColorField(t, QStringLiteral("secondary"), &next.text.secondary, error)
			|| !ReadColorField(t, QStringLiteral("muted"), &next.text.muted, error)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("accent"))) {
		if (!patch.value(QStringLiteral("accent")).isObject()) {
			if (error) *error = QStringLiteral("'accent' must be an object");
			return false;
		}
		const auto a = patch.value(QStringLiteral("accent")).toObject();
		if (a.contains(QStringLiteral("mode"))) {
			const auto mode = a.value(QStringLiteral("mode")).toString();
			if (mode != QStringLiteral("quickshell-oklch") && mode != QStringLiteral("static")) {
				if (error) *error = QStringLiteral("Invalid accent.mode '%1'").arg(mode);
				return false;
			}
			next.accent.mode = mode;
		}
		if (!ReadStringField(a, QStringLiteral("sourcePath"), &next.accent.sourcePath, error)
			|| !ReadColorField(a, QStringLiteral("fallback"), &next.accent.fallback, error)
			|| !ReadDoubleField(a, QStringLiteral("washAlpha"), 0.0, 0.5, &next.accent.washAlpha, error)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("semantics"))) {
		if (!patch.value(QStringLiteral("semantics")).isObject()) {
			if (error) *error = QStringLiteral("'semantics' must be an object");
			return false;
		}
		// Security invariant: semantic status colors (ASK/ALLOW/NEVER/NEUTRAL) are
		// frozen so neither wallpaper sync nor MCP patches can spoof security cues.
		const auto sem = patch.value(QStringLiteral("semantics")).toObject();
		const auto canonical = Semantics{};
		const auto checkLocked = [&](const QString &key, const QColor &expected) -> bool {
			if (!sem.contains(key)) return true;
			QColor parsed;
			if (!ReadColorField(sem, key, &parsed, error)) return false;
			if (parsed != expected) {
				if (error) {
					*error = QStringLiteral("Semantic token 'semantics.%1' is locked to %2 for security")
						.arg(key, FormatHexColor(expected));
				}
				return false;
			}
			return true;
		};
		if (!checkLocked(QStringLiteral("ask"), canonical.ask)
			|| !checkLocked(QStringLiteral("ok"), canonical.ok)
			|| !checkLocked(QStringLiteral("err"), canonical.err)
			|| !checkLocked(QStringLiteral("neutral"), canonical.neutral)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("radii"))) {
		if (!patch.value(QStringLiteral("radii")).isObject()) {
			if (error) *error = QStringLiteral("'radii' must be an object");
			return false;
		}
		const auto r = patch.value(QStringLiteral("radii")).toObject();
		if (!ReadIntField(r, QStringLiteral("chip"), 0, 24, &next.radii.chip, error)
			|| !ReadIntField(r, QStringLiteral("control"), 0, 24, &next.radii.control, error)
			|| !ReadIntField(r, QStringLiteral("card"), 0, 32, &next.radii.card, error)
			|| !ReadIntField(r, QStringLiteral("sheetTop"), 0, 36, &next.radii.sheetTop, error)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("typography"))) {
		if (!patch.value(QStringLiteral("typography")).isObject()) {
			if (error) *error = QStringLiteral("'typography' must be an object");
			return false;
		}
		const auto ty = patch.value(QStringLiteral("typography")).toObject();
		if (!ReadStringField(ty, QStringLiteral("uiFamily"), &next.typography.uiFamily, error)
			|| !ReadStringField(ty, QStringLiteral("monoFamily"), &next.typography.monoFamily, error)
			|| !ReadStringField(ty, QStringLiteral("assistantFamily"), &next.typography.assistantFamily, error)
			|| !ReadIntField(ty, QStringLiteral("uiSizePx"), 10, 24, &next.typography.uiSizePx, error)
			|| !ReadIntField(ty, QStringLiteral("monoSizePx"), 9, 20, &next.typography.monoSizePx, error)
			|| !ReadIntField(ty, QStringLiteral("assistantSizePx"), 10, 32, &next.typography.assistantSizePx, error)) {
			return false;
		}
	}

	if (patch.contains(QStringLiteral("chrome"))) {
		if (!patch.value(QStringLiteral("chrome")).isObject()) {
			if (error) *error = QStringLiteral("'chrome' must be an object");
			return false;
		}
		const auto ch = patch.value(QStringLiteral("chrome")).toObject();
		if (!ReadIntField(ch, QStringLiteral("railWidthPx"), 44, 72, &next.chrome.railWidthPx, error)
			|| !ReadIntField(ch, QStringLiteral("sidebarWidthPx"), 200, 420, &next.chrome.sidebarWidthPx, error)
			|| !ReadIntField(ch, QStringLiteral("assistantDockWidthPx"), 260, 520, &next.chrome.assistantDockWidthPx, error)) {
			return false;
		}
		if (ch.contains(QStringLiteral("vimIndicatorPlacement"))) {
			const auto v = ch.value(QStringLiteral("vimIndicatorPlacement")).toString();
			if (v != QStringLiteral("rail-bottom")) {
				if (error) *error = QStringLiteral("chrome.vimIndicatorPlacement must be 'rail-bottom'");
				return false;
			}
			next.chrome.vimIndicatorPlacement = v;
		}
		if (ch.contains(QStringLiteral("headerIconStyle"))) {
			const auto v = ch.value(QStringLiteral("headerIconStyle")).toString();
			if (v != QStringLiteral("bare-stroke-1.5")) {
				if (error) *error = QStringLiteral("chrome.headerIconStyle must be 'bare-stroke-1.5'");
				return false;
			}
			next.chrome.headerIconStyle = v;
		}
	}

	next.accent.resolved = ResolveAccentForTokens(next.accent);
	*tokens = next;
	return true;
}

void DiffJsonRecursive(
		const QString &prefix,
		const QJsonObject &before,
		const QJsonObject &after,
		QJsonObject *out) {
	for (auto it = after.begin(); it != after.end(); ++it) {
		const auto key = prefix.isEmpty() ? it.key() : (prefix + QLatin1Char('.') + it.key());
		const auto oldVal = before.value(it.key());
		const auto newVal = it.value();
		if (oldVal == newVal) continue;
		if (oldVal.isObject() && newVal.isObject()) {
			DiffJsonRecursive(key, oldVal.toObject(), newVal.toObject(), out);
		} else {
			out->insert(key, QJsonObject{
				{ QStringLiteral("from"), oldVal },
				{ QStringLiteral("to"), newVal },
			});
		}
	}
}

QJsonObject ComputeDesignDiff(const DesignTokens &before, const DesignTokens &after) {
	QJsonObject diff;
	DiffJsonRecursive(
		QString(),
		DesignToJson(before, true),
		DesignToJson(after, true),
		&diff);
	return diff;
}

bool AtomicWriteJson(const QString &path, const QJsonObject &obj, QByteArray *writtenBytes) {
	if (path.isEmpty()) return true;
	const auto expanded = ExpandHomePath(path);
	const auto info = QFileInfo(expanded);
	if (!QDir().mkpath(info.absolutePath())) {
		return false;
	}
	const auto payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);
	QSaveFile file(expanded);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return false;
	}
	if (file.write(payload) != payload.size()) {
		file.cancelWriting();
		return false;
	}
	if (!file.commit()) {
		return false;
	}
	if (writtenBytes) {
		*writtenBytes = payload;
	}
	return true;
}

class DesignFileWatcher final : public QObject {
public:
	explicit DesignFileWatcher(QObject *parent = nullptr)
	: QObject(parent)
	, _watcher(this)
	, _debounce(this) {
		_debounce.setSingleShot(true);
		_debounce.setInterval(25);
		connect(&_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString &) {
			scheduleReload();
		});
		connect(&_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString &) {
			rewatch();
			scheduleReload();
		});
		connect(&_debounce, &QTimer::timeout, this, [this] {
			rewatch();
			if (!ReloadDesignFromDisk()) {
				RefreshLiveAccent();
			}
		});
	}

	void rewatch() {
		const auto currentFiles = _watcher.files();
		if (!currentFiles.isEmpty()) {
			_watcher.removePaths(currentFiles);
		}
		const auto currentDirs = _watcher.directories();
		if (!currentDirs.isEmpty()) {
			_watcher.removePaths(currentDirs);
		}
		const auto addTarget = [&](const QString &rawPath) {
			if (rawPath.isEmpty()) return;
			const auto full = ExpandHomePath(rawPath);
			const auto info = QFileInfo(full);
			if (info.exists() && info.isFile()) {
				_watcher.addPath(full);
			}
			const auto dirPath = info.absolutePath();
			if (QDir(dirPath).exists()) {
				_watcher.addPath(dirPath);
			}
		};
		addTarget(DesignFilePath());
		addTarget(ActiveDesign().accent.sourcePath);
	}

private:
	void scheduleReload() {
		// Strictly event-driven single-shot debounce; zero idle timers.
		_debounce.start();
	}

	QFileSystemWatcher _watcher;
	QTimer _debounce;
};

struct EngineState {
	std::mutex mutex;
	DesignTokens active = [] {
		auto d = DefaultDesign();
		d.accent.resolved = ResolveAccentForTokens(d.accent);
		return d;
	}();
	std::deque<DesignTokens> undoStack;
	int revision = 0;
	QString designPath = DefaultDesignPath();
	QByteArray lastWrittenBytes;
	bool initializedFromDisk = false;
	uint64_t nextListenerId = 1;
	std::map<uint64_t, ChangeCallback> listeners;
	QPointer<DesignFileWatcher> watcher;
};

EngineState &State() {
	static EngineState instance;
	return instance;
}

void NotifyListeners(const DesignTokens &tokens) {
	std::vector<ChangeCallback> callbacks;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		callbacks.reserve(st.listeners.size());
		for (const auto &[id, cb] : st.listeners) {
			if (cb) callbacks.push_back(cb);
		}
	}
	for (const auto &cb : callbacks) {
		cb(tokens);
	}
}

} // namespace

QColor DesignTokens::accentWash(double alphaOverride) const {
	const auto alpha = (alphaOverride >= 0.0)
		? std::clamp(alphaOverride, 0.0, 1.0)
		: std::clamp(accent.washAlpha, 0.0, 1.0);
	auto c = accent.resolved;
	c.setAlphaF(alpha);
	return c;
}

QColor DesignTokens::composerBg() const {
	// Canonical UnifiedComposer background #121419 when surfaces are default.
	if (surfaces.bg1 == QColor(0x0E, 0x10, 0x14) && surfaces.bg2 == QColor(0x14, 0x17, 0x1D)) {
		return QColor(0x12, 0x14, 0x19);
	}
	return surfaces.bg2;
}

QString DefaultDesignPath() {
	return QStringLiteral("~/.config/ayugram-stealth/design.json");
}

QString DefaultAccentSourcePath() {
	return QStringLiteral("~/.local/state/quickshell/rgb-accent");
}

QString ExpandHomePath(const QString &path) {
	if (path == QStringLiteral("~")) {
		return QDir::homePath();
	}
	if (path.startsWith(QStringLiteral("~/"))) {
		return QDir::homePath() + path.mid(1);
	}
	return path;
}

QString FormatHexColor(const QColor &color) {
	if (!color.isValid()) return QStringLiteral("#000000");
	if (color.alpha() < 255) {
		return QStringLiteral("#%1%2%3%4")
			.arg(color.red(), 2, 16, QLatin1Char('0'))
			.arg(color.green(), 2, 16, QLatin1Char('0'))
			.arg(color.blue(), 2, 16, QLatin1Char('0'))
			.arg(color.alpha(), 2, 16, QLatin1Char('0'))
			.toUpper();
	}
	return QStringLiteral("#%1%2%3")
		.arg(color.red(), 2, 16, QLatin1Char('0'))
		.arg(color.green(), 2, 16, QLatin1Char('0'))
		.arg(color.blue(), 2, 16, QLatin1Char('0'))
		.toUpper();
}

bool ParseHexColor(const QString &text, QColor *out) {
	if (!out) return false;
	const auto s = text.trimmed();
	if (!s.startsWith(QLatin1Char('#'))) return false;
	const auto hex = s.mid(1);
	if (hex.size() != 6 && hex.size() != 8) return false;
	bool ok = false;
	const auto r = hex.mid(0, 2).toInt(&ok, 16);
	if (!ok) return false;
	const auto g = hex.mid(2, 2).toInt(&ok, 16);
	if (!ok) return false;
	const auto b = hex.mid(4, 2).toInt(&ok, 16);
	if (!ok) return false;
	auto a = 255;
	if (hex.size() == 8) {
		a = hex.mid(6, 2).toInt(&ok, 16);
		if (!ok) return false;
	}
	*out = QColor(r, g, b, a);
	return true;
}

OklchColor RgbToOklch(const QColor &color) {
	const auto r = SrgbToLinear(color.redF());
	const auto g = SrgbToLinear(color.greenF());
	const auto b = SrgbToLinear(color.blueF());

	const auto l = 0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b;
	const auto m = 0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b;
	const auto s = 0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b;

	const auto l_ = std::cbrt(std::max(0.0, l));
	const auto m_ = std::cbrt(std::max(0.0, m));
	const auto s_ = std::cbrt(std::max(0.0, s));

	const auto L = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_;
	const auto A = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_;
	const auto B = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_;

	return {
		.l = L,
		.c = std::hypot(A, B),
		.hRad = std::atan2(B, A),
	};
}

QColor OklchToRgb(const OklchColor &oklch) {
	return LinearRgbToQColor(OklchToLinearRgb(oklch));
}

QColor ClampOklchDarkAccent(const QColor &input, const QColor &monochromeFallback) {
	if (!input.isValid()) {
		return monochromeFallback;
	}
	const auto oklch = RgbToOklch(input);
	if (oklch.c < kMonochromeChromaThreshold) {
		return monochromeFallback;
	}
	const auto targetL = std::clamp(oklch.l, kDarkMinL, kDarkMaxL);
	const auto targetC = std::clamp(oklch.c, kDarkMinC, kDarkMaxC);

	const auto direct = OklchToLinearRgb({ targetL, targetC, oklch.hRad });
	if (InSrgbGamut(direct)) {
		return LinearRgbToQColor(direct);
	}
	// If out of sRGB gamut at high L, try sliding L down within [0.74, targetL] first.
	if (targetL > kDarkMinL) {
		auto loL = kDarkMinL;
		auto hiL = targetL;
		if (InSrgbGamut(OklchToLinearRgb({ loL, targetC, oklch.hRad }))) {
			for (auto i = 0; i < 16; ++i) {
				const auto mid = 0.5 * (loL + hiL);
				if (InSrgbGamut(OklchToLinearRgb({ mid, targetC, oklch.hRad }))) {
					loL = mid;
				} else {
					hiL = mid;
				}
			}
			return LinearRgbToQColor(OklchToLinearRgb({ loL, targetC, oklch.hRad }));
		}
	}
	// Otherwise reduce chroma gently into sRGB gamut while keeping target L and hue.
	auto loC = 0.0;
	auto hiC = targetC;
	for (auto i = 0; i < 18; ++i) {
		const auto mid = 0.5 * (loC + hiC);
		if (InSrgbGamut(OklchToLinearRgb({ targetL, mid, oklch.hRad }))) {
			loC = mid;
		} else {
			hiC = mid;
		}
	}
	return LinearRgbToQColor(OklchToLinearRgb({ targetL, loC, oklch.hRad }));
}

QColor ReadLiveAccent(const QString &sourcePath, const QColor &fallback) {
	const auto resolvedFallback = fallback.isValid() ? fallback : QColor(0xE9, 0x9D, 0xDB);
	if (!sourcePath.isEmpty()) {
		QFile file(ExpandHomePath(sourcePath));
		if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
			const auto content = QString::fromUtf8(file.read(256));
			QColor parsed;
			if (ParseAccentLine(content, &parsed)) {
				return ClampOklchDarkAccent(parsed);
			}
		}
	}
	return ClampOklchDarkAccent(resolvedFallback);
}

DesignTokens DefaultDesign() {
	DesignTokens tokens;
	tokens.accent.resolved = tokens.accent.fallback;
	return tokens;
}

QJsonObject DesignToJson(const DesignTokens &tokens, bool includeResolved) {
	QJsonObject accent{
		{ QStringLiteral("mode"), tokens.accent.mode },
		{ QStringLiteral("sourcePath"), tokens.accent.sourcePath },
		{ QStringLiteral("fallback"), FormatHexColor(tokens.accent.fallback) },
		{ QStringLiteral("washAlpha"), tokens.accent.washAlpha },
	};
	if (includeResolved) {
		accent.insert(QStringLiteral("resolved"), FormatHexColor(tokens.accent.resolved));
	}
	return QJsonObject{
		{ QStringLiteral("schema"), tokens.schema },
		{ QStringLiteral("surfaces"), QJsonObject{
			{ QStringLiteral("bg0"), FormatHexColor(tokens.surfaces.bg0) },
			{ QStringLiteral("bg1"), FormatHexColor(tokens.surfaces.bg1) },
			{ QStringLiteral("bg2"), FormatHexColor(tokens.surfaces.bg2) },
			{ QStringLiteral("bg3"), FormatHexColor(tokens.surfaces.bg3) },
		} },
		{ QStringLiteral("borders"), QJsonObject{
			{ QStringLiteral("subtle"), FormatHexColor(tokens.borders.subtle) },
			{ QStringLiteral("default"), FormatHexColor(tokens.borders.def) },
			{ QStringLiteral("widthPx"), tokens.borders.widthPx },
		} },
		{ QStringLiteral("text"), QJsonObject{
			{ QStringLiteral("primary"), FormatHexColor(tokens.text.primary) },
			{ QStringLiteral("secondary"), FormatHexColor(tokens.text.secondary) },
			{ QStringLiteral("muted"), FormatHexColor(tokens.text.muted) },
		} },
		{ QStringLiteral("accent"), accent },
		{ QStringLiteral("semantics"), QJsonObject{
			{ QStringLiteral("ask"), FormatHexColor(tokens.semantics.ask) },
			{ QStringLiteral("ok"), FormatHexColor(tokens.semantics.ok) },
			{ QStringLiteral("err"), FormatHexColor(tokens.semantics.err) },
			{ QStringLiteral("neutral"), FormatHexColor(tokens.semantics.neutral) },
		} },
		{ QStringLiteral("radii"), QJsonObject{
			{ QStringLiteral("chip"), tokens.radii.chip },
			{ QStringLiteral("control"), tokens.radii.control },
			{ QStringLiteral("card"), tokens.radii.card },
			{ QStringLiteral("sheetTop"), tokens.radii.sheetTop },
		} },
		{ QStringLiteral("typography"), QJsonObject{
			{ QStringLiteral("uiFamily"), tokens.typography.uiFamily },
			{ QStringLiteral("monoFamily"), tokens.typography.monoFamily },
			{ QStringLiteral("assistantFamily"), tokens.typography.assistantFamily },
			{ QStringLiteral("uiSizePx"), tokens.typography.uiSizePx },
			{ QStringLiteral("monoSizePx"), tokens.typography.monoSizePx },
			{ QStringLiteral("assistantSizePx"), tokens.typography.assistantSizePx },
		} },
		{ QStringLiteral("chrome"), QJsonObject{
			{ QStringLiteral("railWidthPx"), tokens.chrome.railWidthPx },
			{ QStringLiteral("sidebarWidthPx"), tokens.chrome.sidebarWidthPx },
			{ QStringLiteral("assistantDockWidthPx"), tokens.chrome.assistantDockWidthPx },
			{ QStringLiteral("vimIndicatorPlacement"), tokens.chrome.vimIndicatorPlacement },
			{ QStringLiteral("headerIconStyle"), tokens.chrome.headerIconStyle },
		} },
	};
}

bool DesignFromJson(const QJsonObject &json, DesignTokens *out, QString *error) {
	if (!out) return false;
	auto base = DefaultDesign();
	if (!ApplyPatchIntoTokens(json, &base, error)) {
		return false;
	}
	*out = base;
	return true;
}

DesignTokens ActiveDesign() {
	auto &st = State();
	std::lock_guard lock(st.mutex);
	return st.active;
}

QJsonObject ActiveDesignJson() {
	return DesignToJson(ActiveDesign(), true);
}

DesignChangeResult ApplyDesignPatch(const QJsonObject &patch, const QString &reason) {
	Q_UNUSED(reason);
	DesignTokens updated;
	DesignChangeResult result;
	bool changed = false;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		auto candidate = st.active;
		QString err;
		if (!ApplyPatchIntoTokens(patch, &candidate, &err)) {
			result.ok = false;
			result.error = err;
			result.revision = st.revision;
			result.undoDepth = static_cast<int>(st.undoStack.size());
			result.snapshot = DesignToJson(st.active, true);
			return result;
		}
		const auto diff = ComputeDesignDiff(st.active, candidate);
		if (!diff.isEmpty()) {
			st.undoStack.push_back(st.active);
			while (st.undoStack.size() > kMaxUndoSnapshots) {
				st.undoStack.pop_front();
			}
			st.active = candidate;
			++st.revision;
			changed = true;
			if (!st.designPath.isEmpty()) {
				AtomicWriteJson(st.designPath, DesignToJson(st.active, false), &st.lastWrittenBytes);
			}
		}
		updated = st.active;
		result.ok = true;
		result.revision = st.revision;
		result.undoDepth = static_cast<int>(st.undoStack.size());
		result.appliedDiff = diff;
		result.snapshot = DesignToJson(st.active, true);
	}
	if (changed) {
		NotifyListeners(updated);
	}
	return result;
}

DesignChangeResult UndoLastDesignChange() {
	DesignTokens updated;
	DesignChangeResult result;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		if (st.undoStack.empty()) {
			result.ok = false;
			result.error = QStringLiteral("Undo stack is empty");
			result.revision = st.revision;
			result.undoDepth = 0;
			result.snapshot = DesignToJson(st.active, true);
			return result;
		}
		const auto previous = st.undoStack.back();
		st.undoStack.pop_back();
		const auto diff = ComputeDesignDiff(st.active, previous);
		st.active = previous;
		st.active.accent.resolved = ResolveAccentForTokens(st.active.accent);
		++st.revision;
		if (!st.designPath.isEmpty()) {
			AtomicWriteJson(st.designPath, DesignToJson(st.active, false), &st.lastWrittenBytes);
		}
		updated = st.active;
		result.ok = true;
		result.revision = st.revision;
		result.undoDepth = static_cast<int>(st.undoStack.size());
		result.appliedDiff = diff;
		result.snapshot = DesignToJson(st.active, true);
	}
	NotifyListeners(updated);
	return result;
}

int UndoStackDepth() {
	auto &st = State();
	std::lock_guard lock(st.mutex);
	return static_cast<int>(st.undoStack.size());
}

bool ReloadDesignFromDisk() {
	QString path;
	QByteArray lastWritten;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		path = st.designPath;
		lastWritten = st.lastWrittenBytes;
	}
	if (path.isEmpty()) return false;
	QFile file(ExpandHomePath(path));
	if (!file.open(QIODevice::ReadOnly)) {
		return false;
	}
	const auto raw = file.readAll();
	if (!raw.isEmpty() && raw == lastWritten) {
		// Same file we just wrote; still refresh live accent if rgb-accent changed.
		RefreshLiveAccent();
		return true;
	}
	QJsonParseError parseErr;
	const auto doc = QJsonDocument::fromJson(raw, &parseErr);
	if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
		return false;
	}
	DesignTokens parsed;
	if (!DesignFromJson(doc.object(), &parsed)) {
		return false;
	}
	bool changed = false;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		if (st.active != parsed) {
			if (st.initializedFromDisk) {
				st.undoStack.push_back(st.active);
				while (st.undoStack.size() > kMaxUndoSnapshots) {
					st.undoStack.pop_front();
				}
			}
			st.active = parsed;
			++st.revision;
			changed = true;
		}
		st.initializedFromDisk = true;
		st.lastWrittenBytes = raw;
	}
	if (changed) {
		NotifyListeners(parsed);
	}
	return true;
}

void RefreshLiveAccent() {
	DesignTokens updated;
	bool changed = false;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		const auto resolved = ResolveAccentForTokens(st.active.accent);
		if (resolved != st.active.accent.resolved) {
			st.active.accent.resolved = resolved;
			++st.revision;
			changed = true;
		}
		updated = st.active;
	}
	if (changed) {
		NotifyListeners(updated);
	}
}

void SetDesignFilePath(const QString &path) {
	QPointer<DesignFileWatcher> watcher;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		st.designPath = path;
		st.lastWrittenBytes.clear();
		st.initializedFromDisk = false;
		watcher = st.watcher;
	}
	if (watcher) {
		watcher->rewatch();
	}
}

QString DesignFilePath() {
	auto &st = State();
	std::lock_guard lock(st.mutex);
	return st.designPath;
}

void EnsureDesignWatcher(QObject *parent) {
	QPointer<DesignFileWatcher> watcher;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		if (!st.watcher) {
			st.watcher = new DesignFileWatcher(parent ? parent : QCoreApplication::instance());
		}
		watcher = st.watcher;
	}
	if (watcher) {
		watcher->rewatch();
	}
}

void StopDesignWatcher() {
	QPointer<DesignFileWatcher> watcher;
	{
		auto &st = State();
		std::lock_guard lock(st.mutex);
		watcher = st.watcher;
		st.watcher = nullptr;
	}
	if (watcher) {
		delete watcher.data();
	}
}

void ResetDesignForTests() {
	StopDesignWatcher();
	auto &st = State();
	std::lock_guard lock(st.mutex);
	st.active = DefaultDesign();
	st.undoStack.clear();
	st.revision = 0;
	st.designPath.clear();
	st.lastWrittenBytes.clear();
	st.initializedFromDisk = false;
	st.listeners.clear();
}

uint64_t AddDesignChangeListener(ChangeCallback callback) {
	auto &st = State();
	std::lock_guard lock(st.mutex);
	const auto id = st.nextListenerId++;
	st.listeners.emplace(id, std::move(callback));
	return id;
}

void RemoveDesignChangeListener(uint64_t token) {
	auto &st = State();
	std::lock_guard lock(st.mutex);
	st.listeners.erase(token);
}

} // namespace Ayu::Obsidian
