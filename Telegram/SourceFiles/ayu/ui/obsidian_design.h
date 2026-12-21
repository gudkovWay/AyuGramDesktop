#pragma once

#include <QColor>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <functional>

class QObject;

namespace Ayu::Obsidian {

inline constexpr auto kSchemaVersion = "obsidian-stealth/v1";

struct Surfaces {
	QColor bg0 = QColor(0x0A, 0x0B, 0x0D);
	QColor bg1 = QColor(0x0E, 0x10, 0x14);
	QColor bg2 = QColor(0x14, 0x17, 0x1D);
	QColor bg3 = QColor(0x1B, 0x1F, 0x27);
	[[nodiscard]] bool operator==(const Surfaces &) const = default;
};

struct Borders {
	QColor subtle = QColor(0x1C, 0x1F, 0x26);
	QColor def = QColor(0x26, 0x2A, 0x34);
	int widthPx = 1;
	[[nodiscard]] bool operator==(const Borders &) const = default;
};

struct TextColors {
	QColor primary = QColor(0xF0, 0xF2, 0xF5);
	QColor secondary = QColor(0x8B, 0x93, 0xA1);
	QColor muted = QColor(0x56, 0x5E, 0x6B);
	[[nodiscard]] bool operator==(const TextColors &) const = default;
};

struct AccentConfig {
	QString mode = QStringLiteral("quickshell-oklch");
	QString sourcePath = QStringLiteral("~/.local/state/quickshell/rgb-accent");
	QColor fallback = QColor(0xE9, 0x9D, 0xDB);
	double washAlpha = 0.12;
	QColor resolved = QColor(0xE9, 0x9D, 0xDB);
	[[nodiscard]] bool operator==(const AccentConfig &) const = default;
};

struct Semantics {
	QColor ask = QColor(0xE5, 0xB5, 0x67);
	QColor ok = QColor(0x3F, 0xB9, 0x7C);
	QColor err = QColor(0xE0, 0x5D, 0x64);
	QColor neutral = QColor(0x7C, 0x85, 0x94);
	[[nodiscard]] bool operator==(const Semantics &) const = default;
};

struct Radii {
	int chip = 6;
	int control = 8;
	int card = 12;
	int sheetTop = 20;
	[[nodiscard]] bool operator==(const Radii &) const = default;
};

struct Typography {
	QString uiFamily = QStringLiteral("Inter");
	QString monoFamily = QStringLiteral("Maple Mono");
	QString assistantFamily = QStringLiteral("Maple Mono");
	int uiSizePx = 14;
	int monoSizePx = 12;
	int assistantSizePx = 17;
	[[nodiscard]] bool operator==(const Typography &) const = default;
};

struct ChromeConfig {
	int railWidthPx = 52;
	int sidebarWidthPx = 280;
	int assistantDockWidthPx = 360;
	QString vimIndicatorPlacement = QStringLiteral("rail-bottom");
	QString headerIconStyle = QStringLiteral("bare-stroke-1.5");
	[[nodiscard]] bool operator==(const ChromeConfig &) const = default;
};

struct DesignTokens {
	QString schema = QString::fromLatin1(kSchemaVersion);
	Surfaces surfaces;
	Borders borders;
	TextColors text;
	AccentConfig accent;
	Semantics semantics;
	Radii radii;
	Typography typography;
	ChromeConfig chrome;

	[[nodiscard]] QColor accentWash(double alphaOverride = -1.0) const;
	[[nodiscard]] QColor composerBg() const;
	[[nodiscard]] bool operator==(const DesignTokens &other) const = default;
};

struct DesignChangeResult {
	bool ok = false;
	QString error;
	int revision = 0;
	int undoDepth = 0;
	QJsonObject appliedDiff;
	QJsonObject snapshot;
};

struct OklchColor {
	double l = 0.0;
	double c = 0.0;
	double hRad = 0.0;
};

[[nodiscard]] QString DefaultDesignPath();
[[nodiscard]] QString DefaultAccentSourcePath();
[[nodiscard]] QString ExpandHomePath(const QString &path);
[[nodiscard]] QString FormatHexColor(const QColor &color);
[[nodiscard]] bool ParseHexColor(const QString &text, QColor *out);

[[nodiscard]] OklchColor RgbToOklch(const QColor &color);
[[nodiscard]] QColor OklchToRgb(const OklchColor &oklch);
[[nodiscard]] QColor ClampOklchDarkAccent(
	const QColor &input,
	const QColor &monochromeFallback = QColor(0xE6, 0xE8, 0xEB));
[[nodiscard]] QColor ReadLiveAccent(
	const QString &sourcePath,
	const QColor &fallback = QColor(0xE9, 0x9D, 0xDB));

[[nodiscard]] DesignTokens DefaultDesign();
[[nodiscard]] QJsonObject DesignToJson(const DesignTokens &tokens, bool includeResolved = true);
[[nodiscard]] bool DesignFromJson(
	const QJsonObject &json,
	DesignTokens *out,
	QString *error = nullptr);

[[nodiscard]] DesignTokens ActiveDesign();
[[nodiscard]] QJsonObject ActiveDesignJson();
[[nodiscard]] DesignChangeResult ApplyDesignPatch(
	const QJsonObject &patch,
	const QString &reason = {});
[[nodiscard]] DesignChangeResult UndoLastDesignChange();
[[nodiscard]] int UndoStackDepth();
[[nodiscard]] bool ReloadDesignFromDisk();
void RefreshLiveAccent();

void SetDesignFilePath(const QString &path);
[[nodiscard]] QString DesignFilePath();
void EnsureDesignWatcher(QObject *parent = nullptr);
void StopDesignWatcher();
void ResetDesignForTests();

using ChangeCallback = std::function<void(const DesignTokens &)>;
uint64_t AddDesignChangeListener(ChangeCallback callback);
void RemoveDesignChangeListener(uint64_t token);

} // namespace Ayu::Obsidian
