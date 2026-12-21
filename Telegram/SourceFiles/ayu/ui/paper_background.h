#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QRect>
#include <QTimer>

class QPainter;
class QWidget;

namespace Ayu::Frame02 {

// Deterministic background only. The caller paints message/media children above it.
void PaintPaperBackground(QPainter &p, QRect area, qreal seconds);

class PaperBackground final : public QObject {
public:
	explicit PaperBackground(QWidget *widget);
	// Overlay the scene on the caller's existing Ink background.
	void paint(QPainter &p, QRect area, bool enabled,
		bool paused = false, bool nativeDisabled = false);
	void pause();

protected:
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	bool canAnimate() const;
	void sync();
	void stop();

	QWidget *const _widget;
	QTimer _timer;
	QElapsedTimer _elapsed;
	QRect _area;
	qreal _seconds = 0.;
	bool _enabled = false;
	bool _paused = false;
	bool _nativeDisabled = false;
};

} // namespace Ayu::Frame02
