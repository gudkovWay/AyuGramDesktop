#include "ayu/ui/paper_background.h"
#include "ayu/ui/frame02_paint.h"

#include <QEvent>
#include <QPainter>
#include <QWidget>

namespace Ayu::Frame02 {

void PaintPaperBackground(QPainter &p, QRect area, qreal seconds) {
	Q_UNUSED(seconds);
	if (area.isEmpty()) return;
	// OBSIDIAN STEALTH v1: solid calm bg.0 (#0A0B0D) chat canvas, zero animated
	// rain/bamboo layers, zero idle GPU work, preserving caller painter state.
	p.save();
	p.setClipRect(area, Qt::IntersectClip);
	p.fillRect(area, Ink());
	p.restore();
}

PaperBackground::PaperBackground(QWidget *widget)
: QObject(widget), _widget(widget), _timer(this) {
	_timer.setInterval(50);
	_timer.setTimerType(Qt::CoarseTimer);
	widget->installEventFilter(this);
	if (widget->window() != widget) widget->window()->installEventFilter(this);
	connect(&_timer, &QTimer::timeout, this, [this] {
		// Safety guard: never allow background animation timer to stay active in Obsidian Stealth.
		if (!canAnimate()) {
			stop();
			return;
		}
		stop();
	});
}

bool PaperBackground::canAnimate() const {
	// Zero idle GPU invariant: continuous 50ms background timer is strictly disabled.
	return AmbientBackgroundAllowed()
		&& _enabled && !_paused && !_area.isEmpty()
		&& !_widget->window()->isMinimized()
		&& EffectsAnimate(_widget->isVisible(), _widget->window()->isActiveWindow(), _nativeDisabled);
}

void PaperBackground::stop() {
	if (_timer.isActive()) {
		_timer.stop();
	}
	_elapsed.invalidate();
}

void PaperBackground::sync() {
	if (!canAnimate()) {
		stop();
	}
}

void PaperBackground::pause() {
	_paused = true;
	stop();
}

void PaperBackground::paint(QPainter &p, QRect area, bool enabled, bool paused, bool nativeDisabled) {
	Q_UNUSED(p);
	_area = area;
	_enabled = enabled;
	_paused = paused;
	_nativeDisabled = nativeDisabled;
	// Always ensure timer is stopped (0% idle GPU).
	// SectionWidget already paints solid Ink() (#0A0B0D) behind the chat stream.
	sync();
}

bool PaperBackground::eventFilter(QObject *, QEvent *event) {
	switch (event->type()) {
	case QEvent::Hide:
	case QEvent::WindowDeactivate:
		stop();
		break;
	case QEvent::WindowStateChange:
		if (_widget->window()->isMinimized()) stop();
		break;
	default:
		break;
	}
	return false;
}

} // namespace Ayu::Frame02
