// OBSIDIAN STEALTH v1 design.json hot-reload, OKLCH accent sync, undo stack & theme audit.
#include "ayu/ui/obsidian_design.h"
#include "ayu/features/telegram_mcp_design_adapter.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <iostream>
#include <map>
#include <set>

namespace {

using namespace Ayu::Obsidian;

int Checks = 0;
int Failures = 0;

void Check(bool condition, const char *name) {
	++Checks;
	if (!condition) {
		++Failures;
		std::cerr << "FAILED [ObsidianDesign]: " << name << '\n';
	}
}

void WaitEvents(int ms = 120) {
	QEventLoop loop;
	QTimer::singleShot(ms, &loop, &QEventLoop::quit);
	loop.exec();
}

void CheckThemeResourceNoBlueLeaks(const QString &resourcePath) {
	QFile file(resourcePath);
	Check(file.open(QIODevice::ReadOnly | QIODevice::Text),
		"theme resource opens cleanly");
	if (!file.isOpen()) return;

	const auto content = QString::fromUtf8(file.readAll());
	const auto lines = content.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
	Check(lines.size() == 468, "theme contains all 468 canonical lines (header + 467 tokens)");

	static const auto tokenRe = QRegularExpression(
		QStringLiteral(R"(^([A-Za-z0-9_]+)\s*:\s*([^;]+);)"));

	static const std::set<QString> forbiddenTelegramBlues = {
		QStringLiteral("#17212B"), QStringLiteral("#1F2C39"), QStringLiteral("#223143"),
		QStringLiteral("#202B37"), QStringLiteral("#4F6276"), QStringLiteral("#364554"),
		QStringLiteral("#4A81BC"), QStringLiteral("#16222D"), QStringLiteral("#5598DB"),
		QStringLiteral("#559BE0"), QStringLiteral("#49A2F0"), QStringLiteral("#124A82"),
		QStringLiteral("#23659F"), QStringLiteral("#3B7CBD"), QStringLiteral("#73B9F5"),
		QStringLiteral("#6AB3F3"), QStringLiteral("#72BCFD"), QStringLiteral("#63B6FF"),
		QStringLiteral("#7AA3CA"), QStringLiteral("#2A5378"), QStringLiteral("#AADCFF"),
		QStringLiteral("#6BBFFF"), QStringLiteral("#70A4D2"), QStringLiteral("#182433"),
		QStringLiteral("#3585D4"), QStringLiteral("#2E7AB4"), QStringLiteral("#A3CDF7"),
		QStringLiteral("#6C9ECF"), QStringLiteral("#489ED7"), QStringLiteral("#3E7EBA"),
		QStringLiteral("#1D2B3A"), QStringLiteral("#3FA2E3"), QStringLiteral("#62A9E6"),
		QStringLiteral("#276899"), QStringLiteral("#185680"), QStringLiteral("#9DD1EF"),
		QStringLiteral("#70BAF5"), QStringLiteral("#488FC9"), QStringLiteral("#366693"),
		QStringLiteral("#65B6FC"), QStringLiteral("#242F3D"), QStringLiteral("#51A0E5"),
		QStringLiteral("#1E2733"), QStringLiteral("#5EB5F7"), QStringLiteral("#313D4C"),
		// Legacy wood/brass Frame02 colors must also be gone:
		QStringLiteral("#312422"), QStringLiteral("#603035"), QStringLiteral("#B99A60"),
		QStringLiteral("#21160F"), QStringLiteral("#20383D"), QStringLiteral("#304A55"),
	};

	std::map<QString, QString> parsedTokens;
	bool zeroBlueDominant = true;
	bool zeroForbiddenHex = true;

	for (const auto &line : lines) {
		const auto trimmed = line.trimmed();
		if (trimmed.isEmpty() || trimmed.startsWith(QStringLiteral("//"))) continue;
		const auto match = tokenRe.match(trimmed);
		if (!match.hasMatch()) continue;
		const auto key = match.captured(1);
		const auto rawVal = match.captured(2).trimmed();
		parsedTokens[key] = rawVal;

		if (rawVal.startsWith(QLatin1Char('#'))) {
			QColor color;
			Check(ParseHexColor(rawVal, &color), "every theme hex color is syntactically valid");
			const auto rgbHex = FormatHexColor(QColor(color.red(), color.green(), color.blue()));
			if (forbiddenTelegramBlues.count(rgbHex)) {
				zeroForbiddenHex = false;
				std::cerr << "Forbidden hex leak in " << resourcePath.toStdString()
					<< " key " << key.toStdString() << " = " << rawVal.toStdString() << '\n';
			}
			// No saturated/dominant Telegram blue anywhere across all 468 tokens.
			if (color.alpha() > 0 && color.blue() > color.red() + 30 && color.blue() > color.green() + 20) {
				zeroBlueDominant = false;
				std::cerr << "Blue-dominant leak in " << resourcePath.toStdString()
					<< " key " << key.toStdString() << " = " << rawVal.toStdString() << '\n';
			}
		}
	}

	Check(parsedTokens.size() == 467, "all 467 theme color tokens parsed");
	Check(zeroForbiddenHex, "zero forbidden Telegram blue or legacy wood/brass hex leaks");
	Check(zeroBlueDominant, "zero blue-dominant hex leaks across all 467 theme tokens");

	// Verify frozen OBSIDIAN STEALTH v1 core bindings.
	Check(parsedTokens[QStringLiteral("windowBg")].compare(QStringLiteral("#0e1014"), Qt::CaseInsensitive) == 0,
		"windowBg maps to bg.1 (#0E1014)");
	Check(parsedTokens[QStringLiteral("dialogsBg")].compare(QStringLiteral("#0e1014"), Qt::CaseInsensitive) == 0,
		"dialogsBg maps to bg.1 (#0E1014)");
	Check(parsedTokens[QStringLiteral("msgInBg")].compare(QStringLiteral("#14171d"), Qt::CaseInsensitive) == 0,
		"msgInBg maps to bg.2 (#14171D)");
	Check(parsedTokens[QStringLiteral("msgOutBg")].compare(QStringLiteral("#1b1f27"), Qt::CaseInsensitive) == 0,
		"msgOutBg maps to bg.3 (#1B1F27)");
	Check(parsedTokens[QStringLiteral("windowShadowFg")].compare(QStringLiteral("#1c1f26"), Qt::CaseInsensitive) == 0,
		"windowShadowFg maps to border.subtle (#1C1F26)");
	Check(parsedTokens[QStringLiteral("shadowFg")].compare(QStringLiteral("#00000000"), Qt::CaseInsensitive) == 0,
		"shadowFg disables drop shadows");
	Check(parsedTokens[QStringLiteral("inputBorderFg")].compare(QStringLiteral("#262a34"), Qt::CaseInsensitive) == 0,
		"inputBorderFg maps to border.default (#262A34)");
	Check(parsedTokens[QStringLiteral("windowFg")].compare(QStringLiteral("#f0f2f5"), Qt::CaseInsensitive) == 0,
		"windowFg maps to text.primary (#F0F2F5)");
	Check(parsedTokens[QStringLiteral("windowSubTextFg")].compare(QStringLiteral("#8b93a1"), Qt::CaseInsensitive) == 0,
		"windowSubTextFg maps to text.secondary (#8B93A1)");
	Check(parsedTokens[QStringLiteral("placeholderFg")].compare(QStringLiteral("#565e6b"), Qt::CaseInsensitive) == 0,
		"placeholderFg maps to text.muted (#565E6B)");
	Check(parsedTokens[QStringLiteral("windowBgActive")].compare(QStringLiteral("#e99ddb"), Qt::CaseInsensitive) == 0,
		"windowBgActive maps to accent.primary (#E99DDB)");
	Check(parsedTokens[QStringLiteral("msgInReplyBarColor")].compare(QStringLiteral("#e99ddb"), Qt::CaseInsensitive) == 0,
		"msgInReplyBarColor maps to accent.primary (#E99DDB)");
	Check(parsedTokens[QStringLiteral("dialogsDraftFg")].compare(QStringLiteral("#e5b567"), Qt::CaseInsensitive) == 0,
		"dialogsDraftFg maps to status.ask (#E5B567)");
	Check(parsedTokens[QStringLiteral("dialogsOnlineBadgeFg")].compare(QStringLiteral("#3fb97c"), Qt::CaseInsensitive) == 0,
		"dialogsOnlineBadgeFg maps to status.ok (#3FB97C)");
	Check(parsedTokens[QStringLiteral("attentionButtonFg")].compare(QStringLiteral("#e05d64"), Qt::CaseInsensitive) == 0,
		"attentionButtonFg maps to status.err (#E05D64)");
	Check(parsedTokens[QStringLiteral("msgInDateFg")].compare(QStringLiteral("#788190"), Qt::CaseInsensitive) == 0
		&& parsedTokens[QStringLiteral("dialogsDateFg")].compare(QStringLiteral("#788190"), Qt::CaseInsensitive) == 0,
		"message and dialog dates use WCAG-AA readable metadata tone (#788190)");
	Check(parsedTokens[QStringLiteral("msgInBgSelected")].compare(parsedTokens[QStringLiteral("msgOutBg")], Qt::CaseInsensitive) != 0,
		"selected incoming bubble is visually distinct from resting outgoing bubble");
	Check(parsedTokens[QStringLiteral("msgInMonoFg")].compare(parsedTokens[QStringLiteral("historyTextInFg")], Qt::CaseInsensitive) != 0,
		"inline monospace text is visually distinct from prose body text");
}

void CheckOklchAccentSync() {
	// Monochrome wallpaper fallback (C < 0.035 -> #E6E8EB).
	const auto monoExpected = QColor(0xE6, 0xE8, 0xEB);
	Check(ClampOklchDarkAccent(QColor(0x00, 0x00, 0x00)) == monoExpected,
		"black monochrome wallpaper resolves to #E6E8EB");
	Check(ClampOklchDarkAccent(QColor(0x80, 0x80, 0x80)) == monoExpected,
		"mid-gray monochrome wallpaper resolves to #E6E8EB");
	Check(ClampOklchDarkAccent(QColor(0xFF, 0xFF, 0xFF)) == monoExpected,
		"white monochrome wallpaper resolves to #E6E8EB");
	Check(ClampOklchDarkAccent(QColor(0x2B, 0x2E, 0x33)) == monoExpected,
		"low-chroma graphite wallpaper (C < 0.035) resolves to #E6E8EB");

	// Canonical default accent #E99DDB stays inside dark OKLCH bounds.
	const auto defaultClamped = ClampOklchDarkAccent(QColor(0xE9, 0x9D, 0xDB));
	const auto defaultOklch = RgbToOklch(defaultClamped);
	Check(defaultOklch.l >= 0.73 && defaultOklch.l <= 0.83
		&& defaultOklch.c >= 0.095 && defaultOklch.c <= 0.165,
		"canonical #E99DDB stays within OKLCH L in [0.74,0.82], C in [0.10,0.16]");

	// Very dark / oversaturated wallpaper accents clamp cleanly into dark-theme OKLCH range.
	for (const auto sample : {
		QColor(0x10, 0x30, 0x80),
		QColor(0xFF, 0x20, 0x20),
		QColor(0x10, 0x88, 0x22),
		QColor(0xD0, 0x80, 0x10),
	}) {
		const auto clamped = ClampOklchDarkAccent(sample);
		const auto oklch = RgbToOklch(clamped);
		Check(oklch.l >= 0.72 && oklch.l <= 0.84 && oklch.c <= 0.17 && oklch.c >= 0.05,
			"saturated/dark wallpaper accent clamps safely into dark OKLCH window");
	}

	// File-based ReadLiveAccent with missing file, valid hex, and monochrome file.
	QTemporaryDir tmp;
	Check(tmp.isValid(), "temp dir created for accent sync test");
	const auto missingPath = tmp.filePath(QStringLiteral("missing-rgb-accent"));
	Check(ReadLiveAccent(missingPath) == ClampOklchDarkAccent(QColor(0xE9, 0x9D, 0xDB)),
		"missing rgb-accent falls back to #E99DDB");

	const auto accentPath = tmp.filePath(QStringLiteral("rgb-accent"));
	{
		QFile f(accentPath);
		Check(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "write monochrome rgb-accent");
		f.write("#404245\n");
	}
	Check(ReadLiveAccent(accentPath) == monoExpected,
		"monochrome rgb-accent file resolves to #E6E8EB");

	{
		QFile f(accentPath);
		Check(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "write lavender rgb-accent");
		f.write("#e99ddb\n");
	}
	const auto live = ReadLiveAccent(accentPath);
	Check(std::abs(live.red() - 0xE9) <= 2 && std::abs(live.green() - 0x9D) <= 2
		&& std::abs(live.blue() - 0xDB) <= 2,
		"live rgb-accent #e99ddb parses and preserves canonical lavender");
}

void CheckPatchUndoAndHotReload() {
	ResetDesignForTests();
	QTemporaryDir tmp;
	Check(tmp.isValid(), "temp dir created for design.json tests");
	const auto designPath = tmp.filePath(QStringLiteral("design.json"));
	const auto accentPath = tmp.filePath(QStringLiteral("rgb-accent"));
	{
		QFile f(accentPath);
		Check(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "seed isolated rgb-accent");
		f.write("#e99ddb\n");
	}
	SetDesignFilePath(designPath);

	// Point accent source to isolated temp file so host state never interferes.
	const auto initRes = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("accent"), QJsonObject{
			{ QStringLiteral("sourcePath"), accentPath },
		} },
	});
	Check(initRes.ok, "initial design patch configures isolated accent sourcePath");
	Check(QFile::exists(designPath), "ApplyDesignPatch atomically persists design.json");

	// Default AI Assistant dock typography tokens (Maple Mono, 17px) + backward compatibility.
	Check(DefaultDesign().typography.assistantFamily == QStringLiteral("Maple Mono")
		&& DefaultDesign().typography.assistantSizePx == 17,
		"default typography sets assistantFamily='Maple Mono' and assistantSizePx=17");
	const auto activeJsonTypo = ActiveDesignJson().value(QStringLiteral("typography")).toObject();
	Check(activeJsonTypo.value(QStringLiteral("assistantFamily")).toString() == QStringLiteral("Maple Mono")
		&& activeJsonTypo.value(QStringLiteral("assistantSizePx")).toInt() == 17
		&& activeJsonTypo.value(QStringLiteral("uiFamily")).toString() == QStringLiteral("Inter")
		&& activeJsonTypo.value(QStringLiteral("monoFamily")).toString() == QStringLiteral("Maple Mono"),
		"DesignToJson serializes assistantFamily/assistantSizePx alongside uiFamily/monoFamily");
	const auto typoPatch = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("typography"), QJsonObject{
			{ QStringLiteral("assistantFamily"), QStringLiteral("Maple Mono NF") },
			{ QStringLiteral("assistantSizePx"), 19 },
		} },
	});
	Check(typoPatch.ok
		&& ActiveDesign().typography.assistantFamily == QStringLiteral("Maple Mono NF")
		&& ActiveDesign().typography.assistantSizePx == 19,
		"typography.assistantFamily and assistantSizePx patch cleanly");
	const auto badTypo = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("typography"), QJsonObject{
			{ QStringLiteral("assistantSizePx"), 99 },
		} },
	});
	Check(!badTypo.ok && ActiveDesign().typography.assistantSizePx == 19,
		"out-of-range typography.assistantSizePx is rejected without mutating state");
	const auto typoUndo = UndoLastDesignChange();
	Check(typoUndo.ok
		&& ActiveDesign().typography.assistantFamily == QStringLiteral("Maple Mono")
		&& ActiveDesign().typography.assistantSizePx == 17,
		"UndoLastDesignChange restores default Maple Mono 17px assistant typography");

	int listenerCalls = 0;
	DesignTokens lastNotified;
	const auto listenerId = AddDesignChangeListener([&](const DesignTokens &tokens) {
		++listenerCalls;
		lastNotified = tokens;
	});

	// Patch radii.card via nested JSON and convenience bubble_radius alias.
	const auto r1 = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("radii"), QJsonObject{ { QStringLiteral("card"), 10 } } },
	}, QStringLiteral("tighter bubbles"));
	Check(r1.ok && ActiveDesign().radii.card == 10,
		"nested radii.card patch updates ActiveDesign");
	Check(r1.appliedDiff.contains(QStringLiteral("radii.card")),
		"appliedDiff reports changed token path radii.card");
	Check(r1.appliedDiff.value(QStringLiteral("radii.card")).toObject().value(QStringLiteral("from")).toInt() == 12
		&& r1.appliedDiff.value(QStringLiteral("radii.card")).toObject().value(QStringLiteral("to")).toInt() == 10,
		"appliedDiff records exact from->to values");
	Check(listenerCalls == 1 && lastNotified.radii.card == 10,
		"ApplyDesignPatch notifies hot-reload listeners immediately");

	const auto r2 = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("bubble_radius"), 14 },
	});
	Check(r2.ok && ActiveDesign().radii.card == 14 && UndoStackDepth() == 3,
		"flat bubble_radius alias updates radii.card and pushes undo stack");

	// Security & invariant validation: reject invalid patches without mutating state.
	const auto badSem = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("semantics"), QJsonObject{
			{ QStringLiteral("err"), QStringLiteral("#3FB97C") },
		} },
	});
	Check(!badSem.ok && ActiveDesign().semantics.err == QColor(0xE0, 0x5D, 0x64),
		"attempting to recolor locked security semantics is rejected");

	const auto badVim = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("chrome"), QJsonObject{
			{ QStringLiteral("vimIndicatorPlacement"), QStringLiteral("titlebar") },
		} },
	});
	Check(!badVim.ok && ActiveDesign().chrome.vimIndicatorPlacement == QStringLiteral("rail-bottom"),
		"attempting to move Vim indicator off rail-bottom is rejected");

	const auto badIcon = ApplyDesignPatch(QJsonObject{
		{ QStringLiteral("chrome"), QJsonObject{
			{ QStringLiteral("headerIconStyle"), QStringLiteral("keycap-box") },
		} },
	});
	Check(!badIcon.ok && ActiveDesign().chrome.headerIconStyle == QStringLiteral("bare-stroke-1.5"),
		"attempting to reintroduce keycap header icon boxes is rejected");

	// Full canonical snapshot (with unchanged canonical semantics) must succeed cleanly.
	const auto snapRes = ApplyDesignPatch(ActiveDesignJson());
	Check(snapRes.ok && snapRes.appliedDiff.isEmpty() && UndoStackDepth() == 3,
		"no-op canonical snapshot succeeds without polluting undo stack");

	// Undo stack pops in LIFO order.
	const auto u1 = UndoLastDesignChange();
	Check(u1.ok && ActiveDesign().radii.card == 10 && UndoStackDepth() == 2,
		"first UndoLastDesignChange restores radii.card=10");
	const auto u2 = UndoLastDesignChange();
	Check(u2.ok && ActiveDesign().radii.card == 12 && UndoStackDepth() == 1,
		"second UndoLastDesignChange restores default radii.card=12");

	// Cross-boundary check with @ayu-mcp's DesignBridge adapter.
	const auto bridge = Ayu::Mcp::MakeObsidianDesignBridge();
	const auto mcpApply = bridge.applyPatch(
		QJsonObject{ { QStringLiteral("radii"), QJsonObject{ { QStringLiteral("chip"), 8 } } } },
		QStringLiteral("mcp-test"));
	Check(mcpApply.ok && ActiveDesign().radii.chip == 8,
		"telegram_mcp_design_adapter ApplyDesignPatch updates live tokens");
	const auto mcpUndo = bridge.undoLast();
	Check(mcpUndo.ok && ActiveDesign().radii.chip == 6,
		"telegram_mcp_design_adapter UndoLastDesignChange reverts live tokens");

	// Live QFileSystemWatcher hot-reload for external design.json & rgb-accent writes.
	EnsureDesignWatcher();
	const auto callsBeforeWatch = listenerCalls;
	{
		auto edited = DesignToJson(ActiveDesign(), false);
		auto radii = edited.value(QStringLiteral("radii")).toObject();
		radii.insert(QStringLiteral("card"), 16);
		edited.insert(QStringLiteral("radii"), radii);
		QSaveFile sf(designPath);
		Check(sf.open(QIODevice::WriteOnly | QIODevice::Truncate), "open design.json for atomic watch test");
		sf.write(QJsonDocument(edited).toJson(QJsonDocument::Indented));
		Check(sf.commit(), "commit design.json for atomic watch test");
	}
	WaitEvents(160);
	Check(ActiveDesign().radii.card == 16 && listenerCalls > callsBeforeWatch,
		"QFileSystemWatcher hot-reloads external atomic design.json edits");

	const auto callsBeforeAccent = listenerCalls;
	{
		QSaveFile sf(accentPath);
		Check(sf.open(QIODevice::WriteOnly | QIODevice::Truncate), "open rgb-accent for atomic watch test");
		sf.write("#606060\n");
		Check(sf.commit(), "commit rgb-accent for atomic watch test");
	}
	WaitEvents(160);
	Check(ActiveDesign().accent.resolved == QColor(0xE6, 0xE8, 0xEB)
		&& listenerCalls > callsBeforeAccent,
		"QFileSystemWatcher hot-reloads rgb-accent monochrome fallback to #E6E8EB");
	// Semantic colors remain frozen after wallpaper accent update.
	Check(ActiveDesign().semantics.ask == QColor(0xE5, 0xB5, 0x67)
		&& ActiveDesign().semantics.ok == QColor(0x3F, 0xB9, 0x7C)
		&& ActiveDesign().semantics.err == QColor(0xE0, 0x5D, 0x64),
		"semantic statuses never recolor from wallpaper accent sync");

	RemoveDesignChangeListener(listenerId);
	ResetDesignForTests();
}

} // namespace

bool CheckObsidianDesign() {
	CheckThemeResourceNoBlueLeaks(QStringLiteral(":/gui/frame02.tdesktop-theme"));
	CheckThemeResourceNoBlueLeaks(QStringLiteral(":/gui/obsidian_stealth.tdesktop-theme"));
	CheckOklchAccentSync();
	CheckPatchUndoAndHotReload();
	std::cout << "Obsidian design: " << Checks << " checks, " << Failures << " failures\n";
	return Failures == 0;
}
