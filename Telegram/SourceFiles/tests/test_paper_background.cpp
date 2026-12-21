// OBSIDIAN STEALTH v1 zero-idle-GPU calm background tests.
#include "ayu/ui/paper_background.h"
#include "ayu/ui/frame02_paint.h"

#include <QApplication>
#include <QEventLoop>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPaintEvent>
#include <QRegion>
#include <QTimer>
#include <QWidget>

#include <iostream>

namespace {
using namespace Ayu::Frame02;
int Checks = 0;
int Failures = 0;

void Check(bool condition, const char *name) {
	++Checks;
	if (!condition) {
		++Failures;
		std::cerr << "FAILED [PaperBackground]: " << name << '\n';
	}
}

QImage Scene(qreal seconds, int dpr = 1, QRegion clip = QRect(0, 0, 640, 400)) {
	auto result = QImage(640 * dpr, 400 * dpr, QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(dpr);
	result.fill(QColor(255, 0, 255));
	auto p = QPainter(&result);
	if (clip.rectCount() == 1) {
		p.setClipRect(clip.boundingRect());
	} else {
		p.setClipRegion(clip);
	}
	PaintPaperBackground(p, QRect(0, 0, 640, 400), seconds);
	return result;
}

class Conversation final : public QWidget {
public:
	Conversation() : scene(this), incoming(this), outgoing(this), composer(this) {
		resize(1000, 680);
		incoming.setGeometry(300, 160, 320, 82);
		outgoing.setGeometry(650, 330, 310, 72);
		incoming.setText(QStringLiteral("Solid calm #0A0B0D reading field."));
		outgoing.setText(QStringLiteral("Zero idle GPU animation."));
		for (const auto label : { &incoming, &outgoing }) {
			auto colors = label->palette();
			colors.setColor(QPalette::Window, label == &outgoing
				? QColor(0x1B, 0x1F, 0x27) : QColor(0x14, 0x17, 0x1D));
			colors.setColor(QPalette::WindowText, Ivory());
			label->setPalette(colors);
			label->setAutoFillBackground(true);
			label->setMargin(8);
		}
		composer.setGeometry(270, 625, 680, 35);
		composer.setText(QStringLiteral("This unsent draft must not change."));
	}
	QImage capture() {
		auto result = QImage(size(), QImage::Format_ARGB32_Premultiplied);
		result.fill(Qt::transparent);
		render(&result);
		return result;
	}
	PaperBackground scene;
	QLabel incoming;
	QLabel outgoing;
	QLineEdit composer;
	bool enabled = true;
	bool paused = false;
	bool nativeDisabled = false;
protected:
	void paintEvent(QPaintEvent *event) override {
		auto p = QPainter(this);
		p.setClipRect(event->rect());
		p.fillRect(rect(), Ink());
		PaintTimber(p, QRect(0, 0, 1000, 52), Surface::Header);
		PaintTimber(p, QRect(0, 52, 280, 628), Surface::Sidebar);
		PaintTimber(p, QRect(280, 610, 720, 70), Surface::Sill);
		scene.paint(p, QRect(280, 52, 720, 558), enabled, paused, nativeDisabled);
	}
};

void Advance() {
	auto loop = QEventLoop();
	QTimer::singleShot(140, &loop, &QEventLoop::quit);
	loop.exec();
}

void CheckCalmSolidPainter() {
	// Even if legacy effects settings are enabled, Obsidian Stealth remains solid #0A0B0D.
	ConfigureEffects(true, 100, false);
	const auto t0 = Scene(0);
	const auto t7 = Scene(7);
	const auto t120 = Scene(120);
	Check(t0.pixelColor(320, 200) == QColor(0x0A, 0x0B, 0x0D),
		"chat canvas is solid canonical bg.0 (#0A0B0D)");
	Check(t0 == t7 && t0 == t120,
		"chat background is completely static across time (no animated rain/bamboo layers)");

	for (const auto dpr : { 1, 2 }) {
		const auto clip = QRect(110, 80, 240, 150);
		const auto clipped = Scene(7, dpr, clip);
		bool respected = true;
		for (auto y = 0; y < clipped.height(); ++y) {
			for (auto x = 0; x < clipped.width(); ++x) {
				const auto px = clipped.pixelColor(x, y);
				if (!clip.contains(x / dpr, y / dpr)) {
					if (px != QColor(255, 0, 255)) respected = false;
				} else if (px != QColor(0x0A, 0x0B, 0x0D)) {
					respected = false;
				}
			}
		}
		Check(respected, "solid calm background preserves paint clipping at DPR1/2");
	}

	// Painter state preservation.
	auto image = QImage(300, 200, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	p.setClipRect(QRect(20, 20, 100, 80));
	p.translate(3, 4);
	p.setPen(Qt::red);
	p.setBrush(Qt::blue);
	p.setOpacity(.7);
	const auto transform = p.transform();
	const auto clip = p.clipBoundingRect();
	PaintPaperBackground(p, QRect(0, 0, 300, 200), 7);
	Check(p.transform() == transform && p.clipBoundingRect() == clip
		&& p.pen() == QPen(Qt::red) && p.brush() == QBrush(Qt::blue) && p.opacity() == .7,
		"background preserves subsequent message painter state");
}

void CheckZeroIdleGpuTimer() {
	ConfigureEffects(true, 100, false);
	auto widget = Conversation();
	widget.show();
	widget.activateWindow();
	QApplication::processEvents();
	const auto first = widget.capture();
	const auto timer = widget.scene.findChild<QTimer*>();
	Check(timer != nullptr && !timer->isActive(),
		"50ms background timer is strictly inactive in Obsidian Stealth mode (0% idle GPU)");
	Advance();
	const auto second = widget.capture();
	Check(timer != nullptr && !timer->isActive(),
		"background timer remains strictly inactive after idle interval");
	const auto bgRegion = QRect(650, 80, 290, 170);
	Check(first.copy(bgRegion) == second.copy(bgRegion),
		"idle conversation background produces zero frame churn");
	Check(first.pixelColor(700, 120) == QColor(0x0A, 0x0B, 0x0D),
		"rendered conversation background is solid calm #0A0B0D");
	Check(widget.composer.text() == QStringLiteral("This unsent draft must not change."),
		"composer draft remains completely untouched");
}

} // namespace

bool CheckPaperBackground(const QString &directory) {
	Q_UNUSED(directory);
	CheckCalmSolidPainter();
	CheckZeroIdleGpuTimer();
	std::cout << "Paper background (Obsidian Stealth 0% idle GPU): "
		<< Checks << " checks, " << Failures << " failures\n";
	return Failures == 0;
}
