#include "ayu/ui/frame02.h"
#include "ayu/ui/frame02_controls.h"
#include "ayu/ui/obsidian_design.h"
#include "ayu/ayu_settings.h"

#include "ui/abstract_button.h"
#include "ui/chat/chat_style_radius.h"
#include "ui/widgets/buttons.h"
#include "ui/platform/ui_platform_window_title.h"
#include "ui/style/style_core_palette.h"
#include "window/themes/window_theme.h"
#include "styles/style_widgets.h"
#include "styles/style_dialogs.h"

#include <QApplication>
#include <QEvent>
#include <QMetaObject>
#include <QPaintEvent>
#include <QPainter>
#include <QVariant>
#include <QWidget>

#include <algorithm>
#include <array>
#include <atomic>
#include <utility>

namespace Ayu::Frame02 {
namespace {

std::atomic<bool> Active = false;
std::atomic<bool> ListenerInstalled = false;

QColor WithAlpha(QColor c, qreal alpha) {
	c.setAlphaF(std::clamp(alpha, 0., 1.));
	return c;
}

QColor BlendColor(const QColor &from, const QColor &to, qreal progress) {
	progress = std::clamp(progress, 0., 1.);
	return QColor(
		qRound(from.red() + (to.red() - from.red()) * progress),
		qRound(from.green() + (to.green() - from.green()) * progress),
		qRound(from.blue() + (to.blue() - from.blue()) * progress),
		qRound(from.alpha() + (to.alpha() - from.alpha()) * progress));
}

void ApplyObsidianMainPalette(const Obsidian::DesignTokens &d) {
	const auto wash = d.accentWash();
	const auto accent = d.accent.resolved;
	// WCAG AA readable metadata tone (timestamps, chat dates, media captions) on bg1/bg2/bg3.
	const auto metaFg = BlendColor(d.text.muted, d.text.secondary, 0.65);
	const auto mutedBadgeOver = BlendColor(d.borders.def, d.text.secondary, 0.25);
	const auto buttonCountFg = BlendColor(d.text.secondary, d.text.primary, 0.45);
	const auto msgOutBg = BlendColor(d.surfaces.bg3, accent, 0.06);
	const auto msgInSelected = BlendColor(d.surfaces.bg2, accent, 0.16);
	const auto msgOutSelected = BlendColor(d.surfaces.bg3, accent, 0.20);
	const auto monoFg = BlendColor(d.text.primary, accent, 0.35);
	const auto colors = std::array{
		std::pair{ "windowBg", d.surfaces.bg1 },
		std::pair{ "windowFg", d.text.primary },
		std::pair{ "windowBgOver", d.surfaces.bg2 },
		std::pair{ "windowBgRipple", d.surfaces.bg3 },
		std::pair{ "windowSubTextFg", d.text.secondary },
		std::pair{ "windowBgActive", accent },
		std::pair{ "windowFgActive", d.surfaces.bg0 },
		std::pair{ "windowActiveTextFg", accent },
		std::pair{ "windowShadowFg", d.borders.subtle },
		std::pair{ "windowShadowFgFallback", d.borders.subtle },
		std::pair{ "shadowFg", QColor(0, 0, 0, 0) },
		std::pair{ "activeButtonBg", d.surfaces.bg3 },
		std::pair{ "activeButtonBgOver", d.borders.def },
		std::pair{ "activeButtonBgRipple", wash },
		std::pair{ "activeButtonFg", d.text.primary },
		std::pair{ "activeButtonFgOver", d.text.primary },
		std::pair{ "activeButtonSecondaryFg", buttonCountFg },
		std::pair{ "activeButtonSecondaryFgOver", d.text.primary },
		std::pair{ "lightButtonFgOver", accent },
		std::pair{ "activeLineFg", accent },
		std::pair{ "activeLineFgError", d.semantics.err },
		std::pair{ "filterInputInactiveBg", d.surfaces.bg2 },
		std::pair{ "filterInputActiveBg", d.surfaces.bg2 },
		std::pair{ "filterInputBorderFg", d.borders.def },
		std::pair{ "inputBorderFg", d.borders.def },
		std::pair{ "historyComposeAreaBg", d.composerBg() },
		std::pair{ "historyComposeAreaFg", d.text.primary },
		std::pair{ "historySendIconFg", accent },
		std::pair{ "historyReplyIconFg", accent },
		std::pair{ "historyUnreadBarFg", accent },
		std::pair{ "menuBg", d.surfaces.bg1 },
		std::pair{ "menuBgOver", d.surfaces.bg3 },
		std::pair{ "menuBgRipple", d.borders.def },
		std::pair{ "menuIconFg", d.text.secondary },
		std::pair{ "menuIconFgOver", d.text.primary },
		std::pair{ "menuSubmenuArrowFg", d.text.secondary },
		std::pair{ "menuFgDisabled", d.text.muted },
		std::pair{ "menuSeparatorFg", d.borders.subtle },
		std::pair{ "searchedBarBg", d.surfaces.bg1 },
		std::pair{ "searchedBarFg", d.text.secondary },
		std::pair{ "dialogsBg", d.surfaces.bg1 },
		std::pair{ "dialogsBgOver", d.surfaces.bg2 },
		std::pair{ "dialogsBgActive", d.surfaces.bg3 },
		std::pair{ "dialogsNameFg", d.text.primary },
		std::pair{ "dialogsTextFg", d.text.secondary },
		std::pair{ "dialogsDateFg", metaFg },
		std::pair{ "dialogsDateFgOver", d.text.secondary },
		std::pair{ "dialogsDateFgActive", d.text.secondary },
		std::pair{ "dialogsTextFgService", accent },
		std::pair{ "dialogsTextFgServiceOver", accent },
		std::pair{ "dialogsTextFgServiceActive", accent },
		std::pair{ "dialogsDraftFg", d.semantics.ask },
		std::pair{ "dialogsUnreadBg", accent },
		std::pair{ "dialogsUnreadBgOver", accent },
		std::pair{ "dialogsUnreadBgActive", accent },
		std::pair{ "dialogsUnreadFg", d.surfaces.bg0 },
		std::pair{ "dialogsUnreadFgOver", d.surfaces.bg0 },
		std::pair{ "dialogsUnreadFgActive", d.surfaces.bg0 },
		std::pair{ "dialogsUnreadBgMuted", d.borders.def },
		std::pair{ "dialogsUnreadBgMutedOver", mutedBadgeOver },
		std::pair{ "dialogsUnreadBgMutedActive", d.borders.def },
		std::pair{ "dialogsOnlineBadgeFg", d.semantics.ok },
		std::pair{ "dialogsSentIconFg", d.semantics.ok },
		std::pair{ "dialogsRippleBgActive", wash },
		std::pair{ "sideBarBg", d.surfaces.bg1 },
		std::pair{ "sideBarBgActive", d.surfaces.bg3 },
		std::pair{ "sideBarTextFg", d.text.secondary },
		std::pair{ "sideBarTextFgActive", d.text.primary },
		std::pair{ "sideBarIconFg", d.text.secondary },
		std::pair{ "sideBarIconFgActive", accent },
		std::pair{ "sideBarBadgeBg", accent },
		std::pair{ "sideBarBadgeBgMuted", d.borders.def },
		std::pair{ "topBarBg", d.surfaces.bg1 },
		std::pair{ "titleBg", d.surfaces.bg1 },
		std::pair{ "titleBgActive", d.surfaces.bg1 },
		std::pair{ "titleShadow", d.borders.subtle },
		std::pair{ "boxBg", d.surfaces.bg1 },
		std::pair{ "boxTextFgGood", d.semantics.ok },
		std::pair{ "boxTextFgError", d.semantics.err },
		std::pair{ "sliderBgActive", accent },
		std::pair{ "sliderBgInactive", d.borders.def },
		std::pair{ "radialFg", accent },
		std::pair{ "emojiIconFgActive", accent },
		std::pair{ "msgInBg", d.surfaces.bg2 },
		std::pair{ "msgOutBg", msgOutBg },
		std::pair{ "msgInBgSelected", msgInSelected },
		std::pair{ "msgOutBgSelected", msgOutSelected },
		std::pair{ "msgInShadow", d.borders.subtle },
		std::pair{ "msgInShadowSelected", WithAlpha(accent, 0.55) },
		std::pair{ "msgOutShadow", d.borders.def },
		std::pair{ "msgOutShadowSelected", WithAlpha(accent, 0.65) },
		std::pair{ "historyLinkInFg", accent },
		std::pair{ "historyLinkOutFg", accent },
		std::pair{ "msgInReplyBarColor", accent },
		std::pair{ "msgOutReplyBarColor", accent },
		std::pair{ "msgImgReplyBarColor", accent },
		std::pair{ "msgInDateFg", metaFg },
		std::pair{ "msgOutDateFg", metaFg },
		std::pair{ "msgInDateFgSelected", d.text.secondary },
		std::pair{ "msgOutDateFgSelected", d.text.secondary },
		std::pair{ "msgInMonoFg", monoFg },
		std::pair{ "msgOutMonoFg", monoFg },
		std::pair{ "msgInMonoFgSelected", accent },
		std::pair{ "msgOutMonoFgSelected", accent },
		std::pair{ "mediaInFg", metaFg },
		std::pair{ "mediaOutFg", metaFg },
		std::pair{ "msgFileThumbLinkInFg", accent },
		std::pair{ "msgFileThumbLinkOutFg", accent },
		std::pair{ "historyFileInRadialFg", accent },
		std::pair{ "historyFileOutRadialFg", accent },
		std::pair{ "historyFileThumbRadialFg", accent },
		std::pair{ "historyVideoMessageProgressFg", accent },
		std::pair{ "msgWaveformInActive", accent },
		std::pair{ "msgWaveformOutActive", accent },
		std::pair{ "mediaPlayerActiveFg", accent },
		std::pair{ "mediaviewTextLinkFg", accent },
		std::pair{ "mediaviewPlaybackActive", accent },
		std::pair{ "mediaviewPlaybackIconFgOver", accent },
		std::pair{ "importantTooltipFgLink", accent },
		std::pair{ "statisticsChartActive", WithAlpha(accent, 0.85) },
		std::pair{ "msgSelectOverlay", WithAlpha(accent, 0.22) },
		std::pair{ "msgStickerOverlay", WithAlpha(accent, 0.28) },
	};
	for (const auto &[name, color] : colors) {
		style::main_palette::setColor(QLatin1String(name),
			color.red(), color.green(), color.blue(), color.alpha());
	}
	Ui::SetBubbleRadiusOverride(d.radii.card);
}

void EnsureHotReloadListener() {
	if (ListenerInstalled.exchange(true, std::memory_order_acq_rel)) {
		return;
	}
	(void)Obsidian::ReloadDesignFromDisk();
	Obsidian::EnsureDesignWatcher();
	Obsidian::AddDesignChangeListener([](const Obsidian::DesignTokens &tokens) {
		if (!Enabled()) return;
		if (const auto app = QCoreApplication::instance()) {
			QMetaObject::invokeMethod(app, [tokens] {
				if (!Enabled()) return;
				ApplyObsidianMainPalette(tokens);
				style::NotifyPaletteChanged();
				for (auto *w : QApplication::topLevelWidgets()) {
					if (w) {
						w->update();
						for (auto *child : w->findChildren<QWidget*>()) {
							if (child && child->isVisible()) {
								child->update();
							}
						}
					}
				}
			}, Qt::QueuedConnection);
		}
	});
}

class KeyPaint final : public QObject {
public:
	KeyPaint(Ui::AbstractButton *button, Glyph glyph)
	: QObject(button), _button(button), _glyph(glyph), _motion(button) {
		button->installEventFilter(this);
	}

protected:
	bool eventFilter(QObject *, QEvent *event) override {
		if (!Enabled()) {
			return false;
		}
		if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
			_button->update();
		}
		if (event->type() != QEvent::Paint) {
			return false; // Never consume keyboard, mouse or accessible actions.
		}
		auto p = QPainter(_button);
		p.setClipRect(static_cast<QPaintEvent*>(event)->rect());
		PaintKey(p, _button->rect(),
			(_glyph == Glyph::Maximize && _button->window()->isMaximized())
				? Glyph::Restore : _glyph,
			_motion.state());
		return true;
	}

private:
	Ui::AbstractButton *const _button;
	const Glyph _glyph;
	ButtonMotion _motion;
};

class TitlePaint final : public QObject {
public:
	explicit TitlePaint(Ui::RpWidget *title, bool divider = false)
	: QObject(title), _title(title), _divider(divider) {
		title->installEventFilter(this);
	}
protected:
	bool eventFilter(QObject *, QEvent *event) override {
		if (event->type() != QEvent::Paint || !Enabled()) return false;
		auto p = QPainter(_title);
		p.setClipRect(static_cast<QPaintEvent*>(event)->rect());
		if (_divider) {
			PaintDivider(p, _title->rect(), MaterialOffset(p));
		} else {
			// OBSIDIAN STEALTH v1: clean bg.1 TopChromeBar + 1px subtle hairline.
			// Vim NORMAL/INSERT indicator lives strictly at rail-bottom (no titlebar duplicate).
			PaintTimber(p, _title->rect(), Surface::Header, MaterialOffset(p));
		}
		return true;
	}
private:
	Ui::RpWidget *const _title;
	const bool _divider;
};

} // namespace

const QString &ThemePath() {
	static const auto result = QStringLiteral(":/gui/frame02.tdesktop-theme");
	return result;
}

const QString &ObsidianThemePath() {
	static const auto result = QStringLiteral(":/gui/obsidian_stealth.tdesktop-theme");
	return result;
}

bool Enabled() { return Active.load(std::memory_order_relaxed); }

void RefreshEnabled() {
	const auto path = Window::Theme::Background()->themeObject().pathAbsolute;
	const auto active = (path == ThemePath() || path == ObsidianThemePath());
	Active.store(active, std::memory_order_relaxed);
	RefreshEffects();
	if (!active) {
		Ui::ClearBubbleRadiusOverride();
		return;
	}
	EnsureHotReloadListener();
	Obsidian::RefreshLiveAccent();
	ApplyObsidianMainPalette(Obsidian::ActiveDesign());
}

void RefreshEffects() {
	const auto &settings = AyuSettings::getInstance();
	// Zero idle GPU: ambient background animation is disabled in Obsidian Stealth;
	// only reducedMotion controls finite event-driven transitions.
	ConfigureEffects(false, 0, settings.rainlitReducedMotion());
}

void ApplyChatPalette(style::palette &palette) {
	if (!Enabled()) return;
	const auto d = Obsidian::ActiveDesign();
	const auto accent = d.accent.resolved;
	const auto metaFg = BlendColor(d.text.muted, d.text.secondary, 0.65);
	const auto msgOutBg = BlendColor(d.surfaces.bg3, accent, 0.06);
	const auto msgInSelected = BlendColor(d.surfaces.bg2, accent, 0.16);
	const auto msgOutSelected = BlendColor(d.surfaces.bg3, accent, 0.20);
	const auto monoFg = BlendColor(d.text.primary, accent, 0.35);
	const auto colors = std::array{
		std::pair{ "msgInBg", d.surfaces.bg2 },
		std::pair{ "msgOutBg", msgOutBg },
		std::pair{ "msgInBgSelected", msgInSelected },
		std::pair{ "msgOutBgSelected", msgOutSelected },
		std::pair{ "msgInShadow", d.borders.subtle },
		std::pair{ "msgInShadowSelected", WithAlpha(accent, 0.55) },
		std::pair{ "msgOutShadow", d.borders.def },
		std::pair{ "msgOutShadowSelected", WithAlpha(accent, 0.65) },
		std::pair{ "historyTextInFg", d.text.primary },
		std::pair{ "historyTextOutFg", d.text.primary },
		std::pair{ "historyTextInFgSelected", d.text.primary },
		std::pair{ "historyTextOutFgSelected", d.text.primary },
		std::pair{ "historyLinkInFg", accent },
		std::pair{ "historyLinkOutFg", accent },
		std::pair{ "historyLinkInFgSelected", d.text.primary },
		std::pair{ "historyLinkOutFgSelected", d.text.primary },
		std::pair{ "msgInDateFg", metaFg },
		std::pair{ "msgOutDateFg", metaFg },
		std::pair{ "msgInDateFgSelected", d.text.secondary },
		std::pair{ "msgOutDateFgSelected", d.text.secondary },
		std::pair{ "historyFileNameInFg", d.text.primary },
		std::pair{ "historyFileNameOutFg", d.text.primary },
		std::pair{ "historyFileNameInFgSelected", d.text.primary },
		std::pair{ "historyFileNameOutFgSelected", d.text.primary },
		std::pair{ "msgInMonoFg", monoFg },
		std::pair{ "msgOutMonoFg", monoFg },
		std::pair{ "msgInMonoFgSelected", accent },
		std::pair{ "msgOutMonoFgSelected", accent },
		std::pair{ "msgInServiceFg", d.text.secondary },
		std::pair{ "msgOutServiceFg", d.text.secondary },
		std::pair{ "msgInServiceFgSelected", d.text.primary },
		std::pair{ "msgOutServiceFgSelected", d.text.primary },
		std::pair{ "msgInReplyBarColor", accent },
		std::pair{ "msgOutReplyBarColor", accent },
		std::pair{ "msgInReplyBarSelColor", d.text.primary },
		std::pair{ "msgOutReplyBarSelColor", d.text.primary },
		std::pair{ "mediaInFg", metaFg },
		std::pair{ "mediaOutFg", metaFg },
		std::pair{ "mediaInFgSelected", d.text.secondary },
		std::pair{ "mediaOutFgSelected", d.text.secondary },
		std::pair{ "msgWaveformInActive", accent },
		std::pair{ "msgWaveformOutActive", accent },
		std::pair{ "msgWaveformInInactive", metaFg },
		std::pair{ "msgWaveformOutInactive", metaFg },
		std::pair{ "historyOutIconFg", d.semantics.ok },
		std::pair{ "historySendingOutIconFg", metaFg },
		std::pair{ "historySendingInIconFg", metaFg },
		std::pair{ "msgServiceBg", d.surfaces.bg2 },
		std::pair{ "msgServiceFg", d.text.secondary },
		std::pair{ "msgSelectOverlay", WithAlpha(accent, 0.22) },
		std::pair{ "msgStickerOverlay", WithAlpha(accent, 0.28) },
	};
	for (const auto &[name, color] : colors) {
		palette.setColor(QLatin1String(name), color);
	}
}

QPoint MaterialOffset(const QPainter &p) {
	const auto widget = dynamic_cast<QWidget*>(p.device());
	return widget ? widget->mapTo(widget->window(), QPoint()) : QPoint();
}

void InstallKey(Ui::AbstractButton *button, Glyph glyph) {
	if (!button || button->property("ayu-frame02-key").toBool()) return;
	button->setProperty("ayu-frame02-key", true);
	new KeyPaint(button, glyph); // Owned by the real button, not a global registry.
}

void InstallTitle(Ui::RpWidget *title) {
	if (!title) return; // Native compositor titlebars are not owned client widgets.
	if (!title->property("ayu-frame02-title").toBool()) {
		title->setProperty("ayu-frame02-title", true);
		new TitlePaint(title);
	}
	const auto standard = dynamic_cast<Ui::Platform::DefaultTitleWidget*>(title);
	if (!standard) return;
	for (const auto child : title->children()) {
		const auto button = dynamic_cast<Ui::IconButton*>(child);
		if (!button) continue;
		const auto st = standard->st();
		if (&button->st() == &st->minimize) {
			InstallKey(button, Glyph::Minimize);
		} else if (&button->st() == &st->maximize) {
			InstallKey(button, Glyph::Maximize);
		} else if (&button->st() == &st->close) {
			InstallKey(button, Glyph::Close);
		}
	}
}

void InstallDivider(Ui::RpWidget *divider) {
	if (!divider || divider->property("ayu-frame02-divider").toBool()) return;
	divider->setProperty("ayu-frame02-divider", true);
	new TitlePaint(divider, true);
}

const style::InputField &SearchStyle() {
	if (!Enabled()) return st::dialogsFilter;
	static const auto result = [] {
		const auto d = Obsidian::ActiveDesign();
		auto style = st::dialogsFilter;
		style.borderRadius = style::ConvertScale(d.radii.control);
		style.border = style::ConvertScale(d.borders.widthPx);
		style.borderActive = style::ConvertScale(d.borders.widthPx);
		return style;
	}();
	return result;
}

} // namespace Ayu::Frame02
