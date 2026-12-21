#pragma once

#include "ayu/ui/frame02_paint.h"
#include "base/object_ptr.h"
#include "ui/effects/animations.h"
#include <QObject>

class QWidget;
namespace style { struct IconButton; }
namespace Ui { class AbstractButton; class IconButton; }

namespace Ayu::Frame02 {

// The real widget owns input, focus and accessibility. Only paint state moves.
class ButtonMotion final : public QObject {
public:
	explicit ButtonMotion(Ui::AbstractButton *button);
	[[nodiscard]] KeyState state();
protected:
	bool eventFilter(QObject *, QEvent *event) override;
private:
	void sync();
	Ui::AbstractButton *const _button;
	MotionValue _hover;
	MotionValue _press;
	Ui::Animations::Basic _animation;
};

[[nodiscard]] qreal MenuSelection(QWidget *widget, bool selected);

[[nodiscard]] object_ptr<Ui::IconButton> MakeKeyButton(
	QWidget *parent, const style::IconButton &st, Glyph glyph);

} // namespace Ayu::Frame02
