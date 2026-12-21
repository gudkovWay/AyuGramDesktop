#include "ayu/ui/frame02_controls.h"
#include "ayu/ui/frame02.h"
#include "ui/widgets/buttons.h"
#include "ui/painter.h"
#include <QEvent>
#include <QPaintEvent>

namespace Ayu::Frame02 {
namespace {
class KeyButton final : public Ui::IconButton {
public:
	KeyButton(QWidget *parent, const style::IconButton &st, Glyph glyph)
	: Ui::IconButton(parent, st), _glyph(glyph), _motion(this) {
	}
protected:
	void onStateChanged(State was, StateChangeSource source) override {
		if (!Enabled()) {
			Ui::IconButton::onStateChanged(was, source);
		} else {
			Ui::AbstractButton::onStateChanged(was, source);
			update();
		}
	}
	void paintEvent(QPaintEvent *event) override {
		if (!Enabled()) return Ui::IconButton::paintEvent(event);
		auto p = QPainter(this);
		p.setClipRect(event->rect());
		PaintKey(p, rect(), _glyph, _motion.state());
	}
private:
	const Glyph _glyph;
	ButtonMotion _motion;
};

class MenuMotion final : public QObject {
public:
	explicit MenuMotion(QWidget *widget)
	: QObject(widget), _widget(widget), _animation([this](crl::time now) {
		if (!EffectsAnimate(_widget->isVisible(), _widget->window()->isActiveWindow(),
			anim::Disabled())) {
			_selection.finish();
			_widget->update();
			return false;
		}
		_widget->update();
		return _selection.animating(now);
	}) {
		widget->installEventFilter(this);
	}
	qreal value(bool selected) {
		const auto now = crl::now();
		const auto instant = !EffectsAnimate(_widget->isVisible(),
			_widget->window()->isActiveWindow(), anim::Disabled());
		_selection.retarget(selected, now, 120, instant);
		if (!instant && _selection.animating(now)) {
			if (!_animation.animating()) _animation.start();
		} else {
			_animation.stop();
		}
		return _selection.value(now);
	}
protected:
	bool eventFilter(QObject *, QEvent *event) override {
		if (event->type() == QEvent::Hide || event->type() == QEvent::WindowDeactivate) {
			_selection.finish();
			_animation.stop();
		}
		return false;
	}
private:
	QWidget *const _widget;
	MotionValue _selection;
	Ui::Animations::Basic _animation;
};
} // namespace

ButtonMotion::ButtonMotion(Ui::AbstractButton *button)
: QObject(button), _button(button), _animation([this](crl::time now) {
	if (!Enabled() || _button->isDisabled()
		|| !EffectsAnimate(_button->isVisible(),
			_button->window()->isActiveWindow(), anim::Disabled())) {
		_hover.finish();
		_press.finish();
		_button->update();
		return false;
	}
	_button->update();
	return _hover.animating(now) || _press.animating(now);
}) {
	button->installEventFilter(this);
}

void ButtonMotion::sync() {
	const auto now = crl::now();
	const auto instant = !Enabled() || _button->isDisabled()
		|| !EffectsAnimate(_button->isVisible(),
			_button->window()->isActiveWindow(), anim::Disabled());
	_hover.retarget(_button->isOver() && !_button->isDisabled(), now, 140, instant);
	_press.retarget(_button->isDown() && !_button->isDisabled(), now, 80, instant);
	if (!instant && (_hover.animating(now) || _press.animating(now))) {
		if (!_animation.animating()) _animation.start();
	} else {
		_animation.stop();
	}
}

KeyState ButtonMotion::state() {
	sync();
	const auto now = crl::now();
	return { .hovered = _hover.value(now), .pressed = _press.value(now),
		.disabled = _button->isDisabled(), .focused = _button->hasFocus() };
}

bool ButtonMotion::eventFilter(QObject *, QEvent *event) {
	if (event->type() == QEvent::Hide || event->type() == QEvent::WindowDeactivate) {
		_hover.finish();
		_press.finish();
		_animation.stop();
	} else if (event->type() == QEvent::FocusIn
		|| event->type() == QEvent::FocusOut) {
		_button->update();
	}
	return false;
}

qreal MenuSelection(QWidget *widget, bool selected) {
	for (const auto child : widget->children()) {
		if (const auto motion = dynamic_cast<MenuMotion*>(child)) {
			return motion->value(selected);
		}
	}
	return selected ? (new MenuMotion(widget))->value(true) : 0.;
}

object_ptr<Ui::IconButton> MakeKeyButton(
		QWidget *parent, const style::IconButton &st, Glyph glyph) {
	return object_ptr<KeyButton>(parent, st, glyph);
}
} // namespace Ayu::Frame02
