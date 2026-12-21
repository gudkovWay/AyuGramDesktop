#include "ayu/ui/frame02_paint.h"
#include "ayu/ui/obsidian_design.h"

#include <QFile>
#include <QFont>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace Ayu::Frame02 {
namespace {

std::atomic<int> EffectsIntensity = 0;
std::atomic<bool> ReduceMotion = false;

// Built once; drawing a button never creates a new path or decodes an image.
const std::array<QPainterPath, int(Glyph::Count)> &Glyphs() {
	static const auto result = [] {
		auto paths = std::array<QPainterPath, int(Glyph::Count)>();
		const auto line = [](QPainterPath &p, qreal x1, qreal y1, qreal x2, qreal y2) {
			p.moveTo(x1, y1);
			p.lineTo(x2, y2);
		};
		auto &search = paths[int(Glyph::Search)];
		search.addEllipse(QRectF(3, 3, 12, 12));
		line(search, 13, 13, 19, 19);
		auto &call = paths[int(Glyph::Call)];
		call.moveTo(4, 3);
		call.lineTo(7, 3);
		call.lineTo(9, 7);
		call.lineTo(7, 9);
		call.quadTo(10, 14, 14, 15);
		call.lineTo(16, 12);
		call.lineTo(20, 14);
		call.lineTo(20, 18);
		call.quadTo(11, 23, 3, 9);
		call.closeSubpath();
		auto &menu = paths[int(Glyph::Menu)];
		for (const auto y : { 5, 11, 17 }) {
			menu.addEllipse(QPointF(11, y), 1.0, 1.0);
		}
		auto &attach = paths[int(Glyph::Attach)];
		attach.moveTo(8, 11);
		attach.lineTo(14, 5);
		attach.quadTo(19, 2, 20, 7);
		attach.lineTo(9, 19);
		attach.quadTo(3, 23, 2, 16);
		attach.lineTo(13, 4);
		attach.quadTo(16, 1, 18, 4);
		attach.lineTo(18, 6);
		attach.lineTo(8, 17);
		attach.quadTo(5, 19, 5, 16);
		attach.lineTo(14, 7);
		auto &emoji = paths[int(Glyph::Emoji)];
		emoji.addRoundedRect(QRectF(2, 2, 18, 18), 9, 9);
		line(emoji, 7, 8, 7, 9);
		line(emoji, 15, 8, 15, 9);
		emoji.moveTo(6, 13);
		emoji.quadTo(11, 18, 16, 13);
		auto &send = paths[int(Glyph::Send)];
		send.moveTo(2, 10);
		send.lineTo(20, 2);
		send.lineTo(14, 20);
		send.lineTo(10, 13);
		send.closeSubpath();
		line(send, 10, 13, 20, 2);
		auto &mic = paths[int(Glyph::Microphone)];
		mic.addRoundedRect(QRectF(8, 2, 6, 11), 3, 3);
		mic.moveTo(5, 9);
		mic.lineTo(5, 11);
		mic.quadTo(11, 20, 17, 11);
		mic.lineTo(17, 9);
		line(mic, 11, 16, 11, 20);
		line(mic, 7, 20, 15, 20);
		auto &video = paths[int(Glyph::Video)];
		video.addRoundedRect(QRectF(2, 5, 12, 12), 2, 2);
		video.moveTo(14, 9);
		video.lineTo(20, 6);
		video.lineTo(20, 16);
		video.lineTo(14, 13);
		auto &play = paths[int(Glyph::Play)];
		play.moveTo(6, 3);
		play.lineTo(19, 11);
		play.lineTo(6, 19);
		play.closeSubpath();
		auto &pause = paths[int(Glyph::Pause)];
		pause.addRoundedRect(QRectF(5, 3, 3.5, 16), 1, 1);
		pause.addRoundedRect(QRectF(13.5, 3, 3.5, 16), 1, 1);
		auto &cancel = paths[int(Glyph::Cancel)];
		line(cancel, 5, 5, 17, 17);
		line(cancel, 17, 5, 5, 17);
		auto &save = paths[int(Glyph::Save)];
		save.moveTo(3, 12);
		save.lineTo(9, 18);
		save.lineTo(19, 5);
		auto &schedule = paths[int(Glyph::Schedule)];
		schedule.addEllipse(QRectF(2, 2, 18, 18));
		line(schedule, 11, 5, 11, 11);
		line(schedule, 11, 11, 16, 14);
		paths[int(Glyph::Stop)].addRoundedRect(QRectF(5, 5, 12, 12), 2, 2);
		auto &settings = paths[int(Glyph::Settings)];
		for (const auto x : { 5, 11, 17 }) {
			line(settings, x, 3, x, 19);
		}
		settings.addRoundedRect(QRectF(3, 6, 4, 3), 1, 1);
		settings.addRoundedRect(QRectF(9, 13, 4, 3), 1, 1);
		settings.addRoundedRect(QRectF(15, 8, 4, 3), 1, 1);
		line(paths[int(Glyph::Minimize)], 4, 14, 18, 14);
		paths[int(Glyph::Maximize)].addRoundedRect(QRectF(4, 4, 14, 14), 2, 2);
		auto &restore = paths[int(Glyph::Restore)];
		restore.addRoundedRect(QRectF(3, 7, 12, 12), 2, 2);
		restore.moveTo(7, 7);
		restore.lineTo(7, 3);
		restore.lineTo(19, 3);
		restore.lineTo(19, 15);
		restore.lineTo(15, 15);
		paths[int(Glyph::Close)] = cancel;
		for (const auto y : { 5, 11, 17 }) {
			line(paths[int(Glyph::Navigation)], 3, y, 19, y);
		}
		auto &back = paths[int(Glyph::Back)];
		back.moveTo(14, 4); back.lineTo(6, 11); back.lineTo(14, 18);
		auto &up = paths[int(Glyph::Up)];
		up.moveTo(4, 14); up.lineTo(11, 6); up.lineTo(18, 14);
		auto &pencil = paths[int(Glyph::Pencil)];
		pencil.moveTo(4, 14); pencil.lineTo(15, 3); pencil.lineTo(19, 7);
		pencil.lineTo(8, 18); pencil.lineTo(3, 19); pencil.closeSubpath();
		line(pencil, 13, 5, 17, 9);
		auto &user = paths[int(Glyph::User)];
		user.addEllipse(QRectF(7, 2, 8, 8));
		user.moveTo(3, 20); user.lineTo(3, 17);
		user.quadTo(11, 9, 19, 17); user.lineTo(19, 20);
		auto &group = paths[int(Glyph::Group)];
		group.addEllipse(QRectF(8, 3, 6, 6));
		group.addEllipse(QRectF(1, 7, 5, 5));
		group.addEllipse(QRectF(16, 7, 5, 5));
		group.moveTo(5, 20); group.quadTo(11, 9, 17, 20);
		line(group, 1, 20, 1, 16); line(group, 21, 20, 21, 16);
		auto &channel = paths[int(Glyph::Channel)];
		channel.moveTo(3, 8); channel.lineTo(9, 8); channel.lineTo(19, 3);
		channel.lineTo(19, 19); channel.lineTo(9, 14); channel.lineTo(3, 14);
		channel.closeSubpath();
		line(channel, 7, 14, 9, 20);
		auto &folder = paths[int(Glyph::Folder)];
		folder.moveTo(2, 6); folder.lineTo(2, 19); folder.lineTo(20, 19);
		folder.lineTo(20, 7); folder.lineTo(11, 7); folder.lineTo(8, 3);
		folder.lineTo(2, 3); folder.closeSubpath();
		auto &shield = paths[int(Glyph::Shield)];
		shield.moveTo(11, 2); shield.lineTo(19, 5); shield.lineTo(18, 14);
		shield.quadTo(15, 19, 11, 21); shield.quadTo(7, 19, 4, 14);
		shield.lineTo(3, 5); shield.closeSubpath();
		line(shield, 7, 11, 10, 14); line(shield, 10, 14, 15, 8);
		auto &bell = paths[int(Glyph::Bell)];
		bell.moveTo(4, 17); bell.lineTo(6, 14); bell.lineTo(6, 8);
		bell.quadTo(11, 1, 16, 8); bell.lineTo(16, 14);
		bell.lineTo(18, 17); bell.closeSubpath();
		line(bell, 9, 20, 13, 20);
		auto &palette = paths[int(Glyph::Palette)];
		palette.moveTo(11, 2); palette.cubicTo(21, 2, 23, 15, 15, 16);
		palette.lineTo(13, 16); palette.lineTo(13, 20);
		palette.cubicTo(2, 22, -1, 3, 11, 2); palette.closeSubpath();
		for (const auto point : { QPointF(6, 7), QPointF(12, 5), QPointF(17, 9) }) {
			palette.addEllipse(point, .8, .8);
		}
		auto &chat = paths[int(Glyph::Chat)];
		chat.moveTo(3, 3); chat.lineTo(19, 3); chat.lineTo(19, 16);
		chat.lineTo(9, 16); chat.lineTo(3, 20); chat.closeSubpath();
		line(chat, 7, 8, 15, 8); line(chat, 7, 12, 13, 12);
		auto &star = paths[int(Glyph::Star)];
		star.moveTo(11, 2); star.lineTo(14, 8); star.lineTo(20, 9);
		star.lineTo(16, 14); star.lineTo(17, 20); star.lineTo(11, 17);
		star.lineTo(5, 20); star.lineTo(6, 14); star.lineTo(2, 9);
		star.lineTo(8, 8); star.closeSubpath();
		auto &moon = paths[int(Glyph::Moon)];
		moon.moveTo(14, 2); moon.cubicTo(2, 0, -1, 18, 11, 20);
		moon.quadTo(18, 20, 20, 14); moon.cubicTo(8, 17, 6, 5, 14, 2);
		moon.closeSubpath();
		auto &info = paths[int(Glyph::Info)];
		info.addEllipse(QRectF(2, 2, 18, 18));
		line(info, 11, 10, 11, 16); line(info, 11, 6, 11, 6.5);
		auto &pin = paths[int(Glyph::Pin)];
		pin.moveTo(6, 3); pin.lineTo(16, 3); pin.lineTo(15, 10);
		pin.lineTo(19, 14); pin.lineTo(3, 14); pin.lineTo(7, 10);
		pin.closeSubpath(); line(pin, 11, 14, 11, 20);
		auto &remove = paths[int(Glyph::Delete)];
		line(remove, 3, 5, 19, 5); line(remove, 8, 2, 14, 2);
		remove.moveTo(5, 5); remove.lineTo(6, 19); remove.lineTo(16, 19);
		remove.lineTo(17, 5);
		line(remove, 9, 9, 9, 15); line(remove, 13, 9, 13, 15);
		auto &spark = paths[int(Glyph::Spark)];
		// Clean 4-point AI sparkle star (1.5px stroke, bare header icon).
		spark.moveTo(11, 2);
		spark.quadTo(11, 11, 20, 11);
		spark.quadTo(11, 11, 11, 20);
		spark.quadTo(11, 11, 2, 11);
		spark.quadTo(11, 11, 11, 2);
		spark.closeSubpath();
		return paths;
	}();
	return result;
}

void Begin(QPainter &p, QRect rect) {
	p.save();
	p.setClipRect(rect, Qt::IntersectClip);
}

QColor Blend(QColor from, QColor to, qreal progress) {
	progress = std::clamp(progress, 0., 1.);
	return QColor(
		qRound(from.red() + (to.red() - from.red()) * progress),
		qRound(from.green() + (to.green() - from.green()) * progress),
		qRound(from.blue() + (to.blue() - from.blue()) * progress),
		qRound(from.alpha() + (to.alpha() - from.alpha()) * progress));
}

QColor WithAlpha(QColor c, qreal alpha) {
	c.setAlphaF(std::clamp(alpha, 0., 1.));
	return c;
}

// Bare 1.5px stroke icon geometry — NO resting keycap box for chrome icons.
QRectF KeyFace(QPainter &p, QRect rect, Glyph glyph, KeyState state) {
	const auto d = Obsidian::ActiveDesign();
	const auto hover = state.disabled ? 0. : std::clamp(state.hovered, 0., 1.);
	const auto press = state.disabled ? 0. : std::clamp(state.pressed, 0., 1.);
	const auto margin = std::max(2., std::min(rect.width(), rect.height()) / 10.);
	const auto face = QRectF(rect).adjusted(margin, margin, -margin, -margin);
	const auto radius = std::min<qreal>(d.radii.control, std::min(face.width(), face.height()) / 2.);
	const auto dangerous = (glyph == Glyph::Close || glyph == Glyph::Delete);

	if (state.primary) {
		// Primary composer action (Send / Microphone): subtle hairline accent pill.
		QColor fill;
		QColor border;
		if (state.disabled) {
			fill = d.surfaces.bg2;
			border = d.borders.subtle;
		} else {
			const auto wash = d.accent.washAlpha + 0.08 * hover + 0.06 * press;
			fill = WithAlpha(d.accent.resolved, wash);
			border = Blend(WithAlpha(d.accent.resolved, 0.55), d.accent.resolved, std::max(hover, press));
		}
		p.setPen(QPen(border, d.borders.widthPx));
		p.setBrush(fill);
		p.drawRoundedRect(face.adjusted(.5, .5, -.5, -.5), radius, radius);
	} else {
		// Bare chrome icon: zero box/border at rest; subtle hover/press pill only on interaction.
		const auto interaction = std::max(hover, press);
		if (interaction > 0.0) {
			const auto tint = dangerous
				? WithAlpha(d.semantics.err, 0.14 * hover + 0.10 * press)
				: WithAlpha(d.surfaces.bg3, 0.72 * hover + 0.28 * press);
			p.setPen(press > 0.0
				? QPen(dangerous ? WithAlpha(d.semantics.err, 0.45) : d.borders.def, d.borders.widthPx)
				: Qt::NoPen);
			p.setBrush(tint);
			p.drawRoundedRect(face.adjusted(.5, .5, -.5, -.5), radius, radius);
		}
	}

	if (state.focused && !state.disabled) {
		p.setPen(QPen(d.accent.resolved, d.borders.widthPx));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(face.adjusted(.5, .5, -.5, -.5), radius, radius);
	}
	return face;
}

void DrawGlyph(QPainter &p, QRectF rect, Glyph glyph, QColor color) {
	const auto scale = std::min(rect.width(), rect.height()) / 22.;
	if (scale <= 0.) return;
	p.save();
	p.translate(rect.center().x() - 11. * scale, rect.center().y() - 11. * scale);
	p.scale(scale, scale);
	// Canonical 1.5px stroke (Lucide / Material Symbols Rounded style), cosmetic-scaled cleanly.
	p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.setBrush((glyph == Glyph::Play || glyph == Glyph::Pause || glyph == Glyph::Stop || glyph == Glyph::Menu)
		? QBrush(color) : QBrush(Qt::NoBrush));
	p.drawPath(Glyphs()[int(glyph)]);
	p.restore();
}

QColor KeyInk(Glyph glyph, KeyState state) {
	const auto d = Obsidian::ActiveDesign();
	if (state.disabled) {
		return d.text.muted;
	}
	const auto dangerous = (glyph == Glyph::Close || glyph == Glyph::Delete);
	if (state.primary) {
		return Blend(d.accent.resolved, d.text.primary, std::clamp(state.hovered, 0., 1.) * 0.6);
	}
	if (dangerous && state.hovered > 0.) {
		return Blend(d.text.secondary, d.semantics.err, std::clamp(state.hovered, 0., 1.));
	}
	return Blend(d.text.secondary, d.text.primary,
		std::max(std::clamp(state.hovered, 0., 1.), state.focused ? 0.8 : 0.0));
}

QRectF KeyGlyphRect(QRectF face) {
	const auto size = std::min(face.width(), face.height()) * .58;
	return QRectF(face.center() - QPointF(size / 2., size / 2.), QSizeF(size, size));
}

} // namespace

QColor Ink() { return Obsidian::ActiveDesign().surfaces.bg0; }
QColor Ivory() { return Obsidian::ActiveDesign().text.primary; }

QColor ChipBaseColor(ChipTone tone) {
	const auto d = Obsidian::ActiveDesign();
	switch (tone) {
	case ChipTone::Ask: return d.semantics.ask;
	case ChipTone::Ok: return d.semantics.ok;
	case ChipTone::Err: return d.semantics.err;
	case ChipTone::Accent: return d.accent.resolved;
	case ChipTone::Neutral:
	default: return d.semantics.neutral;
	}
}

bool MaterialsAvailable() {
	return QFile::exists(QStringLiteral(":/gui/frame02.tdesktop-theme"))
		&& QFile::exists(QStringLiteral(":/gui/obsidian_stealth.tdesktop-theme"));
}

void ConfigureEffects(bool enabled, int intensity, bool reducedMotion) {
	EffectsIntensity.store(enabled ? std::clamp(intensity, 0, 100) : 0, std::memory_order_relaxed);
	ReduceMotion.store(reducedMotion, std::memory_order_relaxed);
}

qreal EffectStrength() {
	return EffectsIntensity.load(std::memory_order_relaxed) / 100.;
}

bool EffectsAnimate(bool visible, bool active, bool nativeDisabled) {
	// Event-driven finite micro-transitions only (140-220ms); stops immediately when idle.
	return visible && active && !nativeDisabled
		&& !ReduceMotion.load(std::memory_order_relaxed);
}

bool AmbientBackgroundAllowed() {
	// OBSIDIAN STEALTH v1 invariant #5: 0% idle GPU — never run a continuous background timer.
	return false;
}

void MotionValue::retarget(qreal target, qint64 now, qint64 duration, bool instant) {
	target = std::clamp(target, 0., 1.);
	if (instant || duration <= 0) {
		_from = _target = target;
		_started = now;
		_duration = 0;
	} else if (target != _target) {
		_from = value(now);
		_target = target;
		_started = now;
		_duration = (_from != _target) ? duration : 0;
	}
}

qreal MotionValue::value(qint64 now) const {
	if (_duration <= 0 || now - _started >= _duration) return _target;
	const auto progress = std::clamp(qreal(now - _started) / _duration, 0., 1.);
	const auto remaining = 1. - progress;
	return _from + (_target - _from) * (1. - remaining * remaining * remaining);
}

bool MotionValue::animating(qint64 now) const {
	return _duration > 0 && now >= _started && now - _started < _duration;
}

void MotionValue::finish() {
	_from = _target;
	_duration = 0;
}

void PaintTimber(QPainter &p, QRect rect, Surface surface, QPoint materialOffset) {
	Q_UNUSED(materialOffset);
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	Begin(p, rect);
	p.fillRect(rect, d.surfaces.bg1);
	if (surface == Surface::Header) {
		p.setPen(QPen(d.borders.subtle, d.borders.widthPx));
		p.drawLine(rect.bottomLeft(), rect.bottomRight());
	} else if (surface == Surface::Sill) {
		p.setPen(QPen(d.borders.subtle, d.borders.widthPx));
		p.drawLine(rect.topLeft(), rect.topRight());
	}
	p.restore();
}

void PaintMenuBackground(QPainter &p, QRect rect, qreal selected, QPoint materialOffset) {
	Q_UNUSED(materialOffset);
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	const auto sel = std::clamp(selected, 0., 1.);
	Begin(p, rect);
	p.fillRect(rect, Blend(d.surfaces.bg1, d.surfaces.bg3, sel));
	if (sel > 0.0) {
		p.fillRect(QRect(rect.left(), rect.top() + 4, 2, std::max(0, rect.height() - 8)),
			WithAlpha(d.accent.resolved, sel));
	}
	p.restore();
}

void PaintDivider(QPainter &p, QRect rect, QPoint materialOffset) {
	Q_UNUSED(materialOffset);
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	Begin(p, rect);
	if (rect.width() > d.borders.widthPx) {
		p.fillRect(rect, d.surfaces.bg0);
	}
	p.fillRect(QRect(rect.left(), rect.top(), std::min(rect.width(), d.borders.widthPx), rect.height()),
		d.borders.subtle);
	p.restore();
}

void PaintRecess(QPainter &p, QRect rect, bool focused) {
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto r = std::min<qreal>(d.radii.card, std::min(rect.width(), rect.height()) / 2.);
	// Softened 45% accent blend on focus — crisp signal without glaring neon pink.
	const auto borderColor = focused
		? Blend(d.borders.def, d.accent.resolved, 0.45)
		: d.borders.def;
	p.setBrush(d.composerBg());
	p.setPen(QPen(borderColor, d.borders.widthPx));
	p.drawRoundedRect(QRectF(rect).adjusted(.5, .5, -.5, -.5), r, r);
	p.restore();
}

void PaintComposeBar(QPainter &p, QRect wrapperRect, QRect pillRect, bool focused) {
	if (wrapperRect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	Begin(p, wrapperRect);
	// Calm bg.0 (#0A0B0D) wrapper + single crisp 1px subtle top hairline (no double seam).
	p.fillRect(wrapperRect, d.surfaces.bg0);
	p.setPen(QPen(d.borders.subtle, d.borders.widthPx));
	p.drawLine(wrapperRect.topLeft(), wrapperRect.topRight());
	if (!pillRect.isEmpty()) {
		PaintRecess(p, pillRect, focused);
	}
	p.restore();
}

void PaintFolder(QPainter &p, QRect rect, qreal active) {
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	active = std::clamp(active, 0., 1.);
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto r = std::min<qreal>(d.radii.control, std::min(rect.width(), rect.height()) / 2.);
	p.setBrush(Blend(d.surfaces.bg1, d.surfaces.bg3, active));
	p.setPen(QPen(Blend(d.borders.subtle, d.borders.def, active), d.borders.widthPx));
	p.drawRoundedRect(QRectF(rect).adjusted(.5, .5, -.5, -.5), r, r);
	if (active > 0.0) {
		p.setPen(Qt::NoPen);
		p.setBrush(WithAlpha(d.accent.resolved, active));
		p.drawRoundedRect(QRectF(rect.left() + 8, rect.bottom() - 2.5, std::max(0, rect.width() - 16), 2.0), 1., 1.);
	}
	p.restore();
}

void PaintGlyph(QPainter &p, QRect rect, Glyph glyph, QColor color) {
	if (rect.isEmpty() || glyph == Glyph::Count) return;
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	DrawGlyph(p, QRectF(rect), glyph, color);
	p.restore();
}

void PaintRow(QPainter &p, QRect rect, KeyState state) {
	const auto hover = state.disabled ? 0. : std::clamp(state.hovered, 0., 1.);
	const auto press = state.disabled ? 0. : std::clamp(state.pressed, 0., 1.);
	if (rect.isEmpty() || (!hover && !press && !state.focused)) return;
	const auto d = Obsidian::ActiveDesign();
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto r = std::min<qreal>(d.radii.control, std::min(rect.width(), rect.height()) / 2.);
	const auto fillAlpha = std::clamp(0.55 * hover + 0.45 * press, 0., 1.);
	if (fillAlpha > 0.0) {
		p.setPen(Qt::NoPen);
		p.setBrush(WithAlpha(d.surfaces.bg3, fillAlpha));
		p.drawRoundedRect(QRectF(rect).adjusted(2., 1., -2., -1.), r, r);
	}
	if (hover > 0.0 || press > 0.0) {
		p.fillRect(QRect(rect.left(), rect.top() + 8, 2, std::max(0, rect.height() - 16)),
			WithAlpha(d.accent.resolved, std::max(hover * 0.7, press)));
	}
	if (state.focused && !state.disabled) {
		p.setPen(QPen(d.accent.resolved, d.borders.widthPx));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(QRectF(rect).adjusted(2.5, 1.5, -2.5, -1.5), r, r);
	}
	p.restore();
}

void PaintMenuFrame(QPainter &p, QRect rect) {
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	Begin(p, rect);
	p.setPen(QPen(d.borders.def, d.borders.widthPx));
	p.setBrush(Qt::NoBrush);
	p.drawRect(rect.adjusted(0, 0, -1, -1));
	p.restore();
}

void PaintKey(QPainter &p, QRect rect, Glyph glyph, KeyState state) {
	if (rect.isEmpty() || glyph == Glyph::Count) return;
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto face = KeyFace(p, rect, glyph, state);
	DrawGlyph(p, KeyGlyphRect(face), glyph, KeyInk(glyph, state));
	p.restore();
}

void PaintKeyTransition(QPainter &p, QRect rect,
		Glyph from, Glyph to, qreal progress, KeyState state) {
	if (rect.isEmpty() || from == Glyph::Count || to == Glyph::Count) return;
	progress = std::clamp(progress, 0., 1.);
	if (from == to || progress == 1.) {
		PaintKey(p, rect, to, state);
		return;
	} else if (progress == 0.) {
		PaintKey(p, rect, from, state);
		return;
	}
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto glyphRect = KeyGlyphRect(KeyFace(p, rect, to, state));
	const auto opacity = p.opacity();
	p.setOpacity(opacity * (1. - progress));
	DrawGlyph(p, glyphRect, from, KeyInk(from, state));
	p.setOpacity(opacity * progress);
	DrawGlyph(p, glyphRect, to, KeyInk(to, state));
	p.restore();
}

void PaintStatusChip(QPainter &p, QRect rect, const QString &label, ChipTone tone) {
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	const auto base = ChipBaseColor(tone);
	const auto fillAlpha = (tone == ChipTone::Accent) ? d.accent.washAlpha : 0.08;
	const auto borderAlpha = (tone == ChipTone::Neutral) ? 0.30 : 0.40;
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto r = std::min<qreal>(d.radii.chip, std::min(rect.width(), rect.height()) / 2.);
	p.setBrush(WithAlpha(base, fillAlpha));
	p.setPen(QPen(WithAlpha(base, borderAlpha), d.borders.widthPx));
	p.drawRoundedRect(QRectF(rect).adjusted(.5, .5, -.5, -.5), r, r);

	auto font = QFont(d.typography.monoFamily);
	font.setStyleHint(QFont::Monospace);
	font.setPixelSize(11);
	font.setWeight(QFont::DemiBold);
	font.setLetterSpacing(QFont::PercentageSpacing, 104.0);
	p.setFont(font);
	p.setPen(base);
	p.drawText(rect, Qt::AlignCenter, label.toUpper());
	p.restore();
}

void PaintReplyQuoteBar(QPainter &p, QRect rect, QColor accent) {
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	const auto barColor = accent.isValid() ? accent : d.accent.resolved;
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto r = std::min<qreal>(d.radii.chip, std::min(rect.width(), rect.height()) / 2.);
	p.setPen(Qt::NoPen);
	p.setBrush(WithAlpha(barColor, 0.08));
	p.drawRoundedRect(QRectF(rect), r, r);
	// Crisp 2px accent left vertical bar.
	QPainterPath clipPath;
	clipPath.addRoundedRect(QRectF(rect), r, r);
	p.setClipPath(clipPath, Qt::IntersectClip);
	p.fillRect(QRect(rect.left(), rect.top(), 2, rect.height()), barColor);
	p.restore();
}

void PaintDecisionCardFrame(QPainter &p, QRect rect, QColor accent) {
	if (rect.isEmpty()) return;
	const auto d = Obsidian::ActiveDesign();
	const auto barColor = accent.isValid() ? accent : d.semantics.ask;
	Begin(p, rect);
	p.setRenderHint(QPainter::Antialiasing);
	const auto r = std::min<qreal>(d.radii.card, std::min(rect.width(), rect.height()) / 2.);
	p.setBrush(d.surfaces.bg2);
	p.setPen(QPen(WithAlpha(barColor, 0.40), d.borders.widthPx));
	p.drawRoundedRect(QRectF(rect).adjusted(.5, .5, -.5, -.5), r, r);
	// Canonical 2px left amber accent stripe inside the card.
	p.fillRect(QRect(rect.left() + 1, rect.top() + 8, 2, std::max(0, rect.height() - 16)), barColor);
	p.restore();
}

} // namespace Ayu::Frame02
