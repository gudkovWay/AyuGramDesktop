// OBSIDIAN STEALTH v1 native painter primitives (graphite surfaces, 1px hairlines, bare 1.5px stroke icons).
#pragma once

#include <QColor>
#include <QRect>
#include <QString>

class QPainter;

namespace Ayu::Frame02 {

enum class Surface { Header, Sidebar, Sill, Menu };
enum class ChipTone { Neutral, Ask, Ok, Err, Accent };
enum class Glyph {
	Search, Call, Menu, Attach, Emoji, Send, Microphone, Video,
	Play, Pause, Cancel, Save, Schedule, Stop, Settings,
	Minimize, Maximize, Restore, Close, Navigation, Back, Up, Pencil,
	User, Group, Channel, Folder, Shield, Bell, Palette, Chat,
	Star, Moon, Info, Pin, Delete, Spark, Count,
};

struct KeyState {
	qreal hovered = 0.;
	qreal pressed = 0.;
	bool disabled = false;
	bool focused = false;
	bool primary = false;
};

// A finite material transition (140-220ms event-driven); no timer, heap storage or wall-clock access.
class MotionValue final {
public:
	void retarget(qreal target, qint64 now, qint64 duration, bool instant = false);
	[[nodiscard]] qreal value(qint64 now) const;
	[[nodiscard]] bool animating(qint64 now) const;
	void finish();

private:
	qreal _from = 0.;
	qreal _target = 0.;
	qint64 _started = 0;
	qint64 _duration = 0;
};

[[nodiscard]] QColor Ink();
[[nodiscard]] QColor Ivory();
[[nodiscard]] QColor ChipBaseColor(ChipTone tone);
[[nodiscard]] bool MaterialsAvailable();
void ConfigureEffects(bool enabled, int intensity, bool reducedMotion);
[[nodiscard]] qreal EffectStrength();
[[nodiscard]] bool EffectsAnimate(bool visible, bool active, bool nativeDisabled);
[[nodiscard]] bool AmbientBackgroundAllowed();
void PaintTimber(QPainter &p, QRect rect, Surface surface, QPoint materialOffset = {});
void PaintMenuBackground(QPainter &p, QRect rect, qreal selected, QPoint materialOffset = {});
void PaintDivider(QPainter &p, QRect rect, QPoint materialOffset = {});
void PaintRecess(QPainter &p, QRect rect, bool focused);
void PaintComposeBar(QPainter &p, QRect wrapperRect, QRect pillRect, bool focused);
void PaintFolder(QPainter &p, QRect rect, qreal active);
void PaintKey(QPainter &p, QRect rect, Glyph glyph, KeyState state);
void PaintGlyph(QPainter &p, QRect rect, Glyph glyph, QColor color = Ivory());
void PaintRow(QPainter &p, QRect rect, KeyState state);
void PaintMenuFrame(QPainter &p, QRect rect);
void PaintKeyTransition(QPainter &p, QRect rect,
	Glyph from, Glyph to, qreal progress, KeyState state);
void PaintStatusChip(QPainter &p, QRect rect, const QString &label, ChipTone tone);
void PaintReplyQuoteBar(QPainter &p, QRect rect, QColor accent = {});
void PaintDecisionCardFrame(QPainter &p, QRect rect, QColor accent = {});

} // namespace Ayu::Frame02
