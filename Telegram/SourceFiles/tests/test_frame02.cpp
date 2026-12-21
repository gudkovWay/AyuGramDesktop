// OBSIDIAN STEALTH v1 painter regressions. No account, network, compositor or personal profile.
#include "ayu/ui/frame02_paint.h"
#include "ayu/ui/obsidian_design.h"
#include "ui/widgets/popup_menu_geometry.h"

#include <QApplication>
#include <QDir>
#include <QImage>
#include <QPainter>

#include <cmath>
#include <iostream>

bool CheckObsidianDesign();
bool CheckVimNavigation();
bool CheckPaperBackground(const QString &directory);

namespace {
using namespace Ayu::Frame02;
int Checks = 0;
int Failures = 0;

void Check(bool condition, const char *name) {
	++Checks;
	if (!condition) {
		++Failures;
		std::cerr << "FAILED: " << name << '\n';
	}
}

QImage KeyImage(Glyph glyph, KeyState state, int size = 44, int dpr = 1) {
	auto image = QImage(size * dpr, size * dpr, QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(dpr);
	image.fill(Qt::transparent);
	QPainter p(&image);
	PaintKey(p, QRect(0, 0, size, size), glyph, state);
	return image;
}

void CheckClip(int dpr) {
	auto image = QImage(160 * dpr, 120 * dpr, QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(dpr);
	const auto sentinel = QColor(255, 0, 255);
	const auto area = QRect(20, 20, 100, 70);
	const auto clip = QRect(40, 30, 50, 40);
	image.fill(sentinel);
	{
		QPainter p(&image);
		p.setClipRect(clip);
		p.setPen(QColor(0x91, 0x32, 0x65));
		p.setBrush(QColor(0x21, 0x87, 0x94));
		p.setOpacity(.75);
		const auto pen = p.pen();
		const auto brush = p.brush();
		const auto transform = p.transform();
		PaintTimber(p, area, Surface::Header);
		PaintTimber(p, area, Surface::Sidebar);
		PaintMenuBackground(p, area, 1.0);
		PaintDivider(p, area);
		PaintRecess(p, area, true);
		PaintFolder(p, area, 1.0);
		PaintKey(p, area, Glyph::Send, { .primary = true });
		PaintStatusChip(p, area, QStringLiteral("NORMAL"), ChipTone::Neutral);
		PaintReplyQuoteBar(p, area);
		PaintDecisionCardFrame(p, area);
		Check(p.pen() == pen && p.brush() == brush && p.opacity() == .75
			&& p.transform() == transform && p.clipBoundingRect() == QRectF(clip),
			"Obsidian Stealth primitives preserve caller painter state and clip");
	}
	bool respected = true;
	for (auto y = 0; y < image.height(); ++y) {
		for (auto x = 0; x < image.width(); ++x) {
			if (!clip.contains(x / dpr, y / dpr)
				&& image.pixelColor(x, y) != sentinel) {
				respected = false;
			}
		}
	}
	Check(respected, "all Obsidian Stealth surfaces and controls preserve caller clip at DPR1/2");
	Check(image.pixelColor(55 * dpr, 45 * dpr) != sentinel,
		"visible Obsidian Stealth primitive is actually painted");
}

void CheckBareHeaderIconsAndStates() {
	// Resting chrome icons MUST be bare 1.5px stroke with NO keycap box fill around them.
	const auto bareSearch = KeyImage(Glyph::Search, {});
	Check(bareSearch.pixelColor(5, 5).alpha() == 0
		&& bareSearch.pixelColor(38, 5).alpha() == 0
		&& bareSearch.pixelColor(5, 38).alpha() == 0,
		"resting chrome icons render bare 1.5px strokes with zero keycap box background");
	Check(bareSearch != KeyImage(Glyph::Search, { .hovered = 1. }),
		"hovered chrome icon acquires subtle bg.3 interaction pill");
	Check(bareSearch != KeyImage(Glyph::Search, { .focused = true }),
		"focused chrome icon renders 1px accent hairline ring");

	const auto restingPrimary = KeyImage(Glyph::Send, { .primary = true });
	Check(restingPrimary != KeyImage(Glyph::Send, { .hovered = 1., .primary = true }),
		"primary hover is visibly distinct from rest");
	Check(restingPrimary != KeyImage(Glyph::Send, { .pressed = 1., .primary = true }),
		"pressed primary control has distinct appearance");
	Check(restingPrimary != KeyImage(Glyph::Send, { .disabled = true, .primary = true }),
		"disabled primary send cannot look actionable");
	Check(restingPrimary != KeyImage(Glyph::Send, { .focused = true, .primary = true }),
		"primary keyboard focus is visible independently of hover");
	Check(KeyImage(Glyph::Close, {}) != KeyImage(Glyph::Close, { .hovered = 1. }),
		"destructive close only acquires crimson attention on hover");
	Check(KeyImage(Glyph::Microphone, {}) != restingPrimary,
		"empty and nonempty composer states have distinguishable actions");
	Check(KeyImage(Glyph::Play, {}) != KeyImage(Glyph::Pause, {}),
		"voice playback state is distinguishable");
}

void CheckObsidianSurfacesAndHairlines() {
	Check(Ink() == QColor(0x0A, 0x0B, 0x0D), "Ink() is canonical bg.0 (#0A0B0D)");
	Check(Ivory() == QColor(0xF0, 0xF2, 0xF5), "Ivory() is canonical text.primary (#F0F2F5)");
	Check(!AmbientBackgroundAllowed(), "Obsidian Stealth disables ambient background animation (0% idle GPU)");

	// Header surface: bg.1 (#0E1014) + 1px bottom subtle hairline (#1C1F26).
	auto header = QImage(200, 52, QImage::Format_ARGB32_Premultiplied);
	header.fill(Qt::magenta);
	{
		QPainter p(&header);
		PaintTimber(p, header.rect(), Surface::Header);
	}
	Check(header.pixelColor(100, 20) == QColor(0x0E, 0x10, 0x14),
		"TopChromeBar fills with canonical bg.1 (#0E1014)");
	Check(header.pixelColor(100, 51) == QColor(0x1C, 0x1F, 0x26),
		"TopChromeBar renders 1px bottom hairline border.subtle (#1C1F26)");

	// Divider: crisp 1px border.subtle hairline (zero wood grain or brass joints).
	auto divider = QImage(1, 100, QImage::Format_ARGB32_Premultiplied);
	divider.fill(Qt::magenta);
	{
		QPainter p(&divider);
		PaintDivider(p, divider.rect());
	}
	Check(divider.pixelColor(0, 0) == QColor(0x1C, 0x1F, 0x26)
		&& divider.pixelColor(0, 50) == QColor(0x1C, 0x1F, 0x26)
		&& divider.pixelColor(0, 99) == QColor(0x1C, 0x1F, 0x26),
		"structural divider is a uniform 1px #1C1F26 hairline");

	// Sidebar: flat uniform bg.1 (#0E1014).
	for (const auto dpr : { 1, 2 }) {
		auto sidebar = QImage(280 * dpr, 120 * dpr, QImage::Format_ARGB32_Premultiplied);
		sidebar.setDevicePixelRatio(dpr);
		sidebar.fill(Qt::magenta);
		{
			QPainter p(&sidebar);
			PaintTimber(p, QRect(0, 0, 280, 120), Surface::Sidebar, QPoint(40, 20));
		}
		Check(sidebar.pixelColor(0, 0) == QColor(0x0E, 0x10, 0x14)
			&& sidebar.pixelColor(140 * dpr, 60 * dpr) == QColor(0x0E, 0x10, 0x14),
			"sidebar is uniform flat bg.1 (#0E1014) without wood grain at DPR1/2");
	}
}

void CheckRecessAndReplyQuoteAndChips() {
	// UnifiedComposer recess: #121419 fill + 1px border.default (focused -> accent.primary).
	auto resting = QImage(160, 44, QImage::Format_ARGB32_Premultiplied);
	resting.fill(Qt::transparent);
	{
		QPainter p(&resting);
		PaintRecess(p, resting.rect(), false);
	}
	auto focused = resting.copy();
	focused.fill(Qt::transparent);
	{
		QPainter p(&focused);
		PaintRecess(p, focused.rect(), true);
	}
	Check(resting.pixelColor(80, 22) == QColor(0x12, 0x14, 0x19),
		"UnifiedComposer interior is canonical #121419");
	const auto focusedBorder = focused.pixelColor(80, 0);
	Check(resting.pixelColor(80, 0) != focusedBorder
		&& focusedBorder != Ayu::Obsidian::ActiveDesign().accent.resolved,
		"focused composer transitions to softened 45% blended accent hairline (never glaring 100% pink)");

	// Full UnifiedComposer bar: calm bg.0 wrapper + single 1px top hairline + cohesive pill.
	auto composeBar = QImage(400, 64, QImage::Format_ARGB32_Premultiplied);
	composeBar.fill(Qt::magenta);
	{
		QPainter p(&composeBar);
		PaintComposeBar(p, composeBar.rect(), QRect(12, 8, 376, 48), true);
	}
	Check(composeBar.pixelColor(200, 0) == QColor(0x1C, 0x1F, 0x26),
		"compose wrapper renders single 1px subtle top hairline");
	Check(composeBar.pixelColor(4, 32) == QColor(0x0A, 0x0B, 0x0D)
		&& composeBar.pixelColor(200, 4) == QColor(0x0A, 0x0B, 0x0D)
		&& composeBar.pixelColor(200, 60) == QColor(0x0A, 0x0B, 0x0D),
		"compose wrapper provides calm #0A0B0D outer breathing room around the floating pill");
	Check(composeBar.pixelColor(200, 32) == QColor(0x12, 0x14, 0x19),
		"unified floating pill fills smoothly with #121419");

	// 2px accent left-bar reply quote.
	auto quote = QImage(180, 40, QImage::Format_ARGB32_Premultiplied);
	quote.fill(QColor(0x14, 0x17, 0x1D));
	const auto accent = Ayu::Obsidian::ActiveDesign().accent.resolved;
	{
		QPainter p(&quote);
		PaintReplyQuoteBar(p, quote.rect(), accent);
	}
	Check(quote.pixelColor(0, 20) == accent && quote.pixelColor(1, 20) == accent,
		"reply quote renders crisp 2px accent.primary left bar");
	Check(quote.pixelColor(20, 20) != QColor(0x14, 0x17, 0x1D)
		&& quote.pixelColor(20, 20) != accent,
		"reply quote interior uses subtle accent wash tint");

	// StatusChip outline styling (22px height, 6px radius, 1px hairline border, 8% fill).
	auto chipAsk = QImage(72, 22, QImage::Format_ARGB32_Premultiplied);
	chipAsk.fill(QColor(0x0E, 0x10, 0x14));
	{
		QPainter p(&chipAsk);
		PaintStatusChip(p, chipAsk.rect(), QStringLiteral("ASK"), ChipTone::Ask);
	}
	auto chipOk = QImage(72, 22, QImage::Format_ARGB32_Premultiplied);
	chipOk.fill(QColor(0x0E, 0x10, 0x14));
	{
		QPainter p(&chipOk);
		PaintStatusChip(p, chipOk.rect(), QStringLiteral("ALLOW"), ChipTone::Ok);
	}
	Check(chipAsk != chipOk, "StatusChip tones render distinct semantic colors");
	Check(chipAsk.pixelColor(36, 0) != QColor(0x0E, 0x10, 0x14),
		"StatusChip renders visible 1px outline hairline border");

	// DecisionCard frame with 2px amber left stripe.
	auto card = QImage(280, 120, QImage::Format_ARGB32_Premultiplied);
	card.fill(QColor(0x0A, 0x0B, 0x0D));
	{
		QPainter p(&card);
		PaintDecisionCardFrame(p, card.rect());
	}
	Check(card.pixelColor(140, 60) == QColor(0x14, 0x17, 0x1D),
		"DecisionCard surface is canonical bg.2 (#14171D)");
	Check(card.pixelColor(1, 60) == QColor(0xE5, 0xB5, 0x67)
		&& card.pixelColor(2, 60) == QColor(0xE5, 0xB5, 0x67),
		"DecisionCard renders canonical 2px amber (#E5B567) left stripe");
}

void CheckMotion() {
	auto motion = MotionValue();
	Check(!motion.animating(0) && motion.value(0) == 0.,
		"resting furniture has no running animation");
	motion.retarget(1., 100, 160);
	Check(motion.value(100) == 0. && motion.animating(100),
		"hover starts from the currently displayed state");
	Check(std::abs(motion.value(180) - .875) < .0001,
		"hover approaches its target without spring overshoot");
	motion.retarget(0., 180, 160);
	Check(std::abs(motion.value(180) - .875) < .0001,
		"rapid leave does not jump to an unrelated endpoint");
	Check(std::abs(motion.value(260) - .109375) < .0001,
		"interrupted hover reverses continuously from the visible state");
	Check(motion.value(340) == 0. && !motion.animating(340),
		"finished leave stops scheduling frames");
	motion.retarget(0., 570, 160, true);
	Check(motion.value(570) == 0. && !motion.animating(570),
		"reduced motion immediately displays requested endpoint");
	motion.finish();
	Check(!motion.animating(610), "finish clears running state");
}

void CheckTransitionsAndMenu() {
	const auto resting = KeyImage(Glyph::Search, {});
	const auto hover = KeyImage(Glyph::Search, { .hovered = 1. });
	const auto halfway = KeyImage(Glyph::Search, { .hovered = .5 });
	Check(halfway != resting && halfway != hover,
		"hover renders smooth intermediate states");
	for (const auto dpr : { 1, 2 }) {
		const auto transition = [&](qreal progress) {
			auto image = QImage(44 * dpr, 44 * dpr, QImage::Format_ARGB32_Premultiplied);
			image.setDevicePixelRatio(dpr);
			image.fill(Qt::transparent);
			auto p = QPainter(&image);
			PaintKeyTransition(p, QRect(0, 0, 44, 44),
				Glyph::Microphone, Glyph::Send, progress, { .primary = true });
			return image;
		};
		Check(transition(0.) == KeyImage(Glyph::Microphone, { .primary = true }, 44, dpr),
			"action transition starts at previous symbol");
		Check(transition(1.) == KeyImage(Glyph::Send, { .primary = true }, 44, dpr),
			"action transition finishes at current symbol");
		Check(transition(.5) != transition(0.) && transition(.5) != transition(1.),
			"action transition renders real intermediate frame at DPR1/2");
	}

	auto menuRest = QImage(220, 40, QImage::Format_ARGB32_Premultiplied);
	menuRest.fill(Qt::transparent);
	{
		QPainter p(&menuRest);
		PaintMenuBackground(p, menuRest.rect(), 0.0);
	}
	auto menuSel = QImage(220, 40, QImage::Format_ARGB32_Premultiplied);
	menuSel.fill(Qt::transparent);
	{
		QPainter p(&menuSel);
		PaintMenuBackground(p, menuSel.rect(), 1.0);
	}
	Check(menuRest.pixelColor(110, 20) == QColor(0x0E, 0x10, 0x14),
		"resting menu background is bg.1 (#0E1014)");
	Check(menuSel.pixelColor(110, 20) == QColor(0x1B, 0x1F, 0x27),
		"selected menu background is bg.3 (#1B1F27)");
	Check(menuSel.pixelColor(0, 20) == Ayu::Obsidian::ActiveDesign().accent.resolved,
		"selected menu item shows 2px live accent left indicator");
}

void CheckPopupBounds() {
	const auto bounds = QRect(100, 200, 800, 600);
	Check(Ui::ConstrainPopupGeometry(QRect(820, 710, 240, 300), bounds)
			== QRect(660, 500, 240, 300),
		"lower-right menus stay confined inside client bounds");
	Check(Ui::ConstrainPopupGeometry(QRect(-20, 30, 240, 300), bounds)
			== QRect(100, 200, 240, 300),
		"upper-left menus fit nonzero-origin client bounds");
	Check(Ui::ConstrainPopupGeometry(QRect(300, 400, 1000, 1000), bounds)
			== bounds,
		"oversized popup fits without extending outside client");
}

void CheckSizes() {
	for (const auto dpr : { 1, 2 }) {
		for (const auto size : { 16, 36, 64 }) {
			for (auto index = 0; index < int(Glyph::Count); ++index) {
				const auto image = KeyImage(Glyph(index), {}, size, dpr);
				Check(image.pixelColor(0, 0).alpha() == 0,
					"scaled bare 1.5px glyphs stay cleanly inside control bounds");
			}
		}
	}
}

} // namespace

int main(int argc, char **argv) {
	QApplication app(argc, argv);
	Ayu::Obsidian::ResetDesignForTests();
	ConfigureEffects(false, 0, false);
	Check(MaterialsAvailable(), "Obsidian Stealth v1 theme resources are registered and loadable");
	CheckClip(1);
	CheckClip(2);
	CheckBareHeaderIconsAndStates();
	CheckObsidianSurfacesAndHairlines();
	CheckRecessAndReplyQuoteAndChips();
	CheckMotion();
	CheckTransitionsAndMenu();
	CheckPopupBounds();
	CheckSizes();
	Check(CheckObsidianDesign(), "Obsidian Stealth design.json hot-reload, OKLCH sync, undo stack & theme audit pass");
	Check(CheckVimNavigation(), "native Vim focus/text/modal/rail-bottom scenarios pass");
	Check(CheckPaperBackground(qEnvironmentVariable("FRAME02_PROOF_DIR")),
		"Obsidian Stealth zero-idle-GPU calm background scenarios pass");
	std::cout << "Frame02/ObsidianStealth: " << Checks << " checks, " << Failures << " failures\n";
	return Failures ? 1 : 0;
}
