#include "ayu/ui/staged_attachment_bar.h"

#include <QtCore/QFileInfo>
#include <QtGui/QFontMetrics>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtWidgets/QPushButton>

namespace Ayu {
namespace {

QString FormatBytesCompact(qint64 bytes) {
	if (bytes >= 1024 * 1024) {
		return QStringLiteral("%1 МБ").arg(QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 1));
	}
	if (bytes >= 1024) {
		return QStringLiteral("%1 КБ").arg(std::max<qint64>(1, bytes / 1024));
	}
	return QStringLiteral("%1 Б").arg(std::max<qint64>(0, bytes));
}

} // namespace

StagedAttachmentBar::StagedAttachmentBar(QWidget *parent)
: QWidget(parent) {
	setFixedHeight(kBarHeight);
	setAttribute(Qt::WA_StyledBackground, false);

	_attachButton = new QPushButton(QString::fromUtf8("Прикрепить"), this);
	_attachButton->setCursor(Qt::PointingHandCursor);
	_attachButton->setFocusPolicy(Qt::NoFocus);
	_attachButton->setStyleSheet(QStringLiteral(
		"QPushButton {"
		"  background-color: #1F2937;"
		"  color: #E6EDF3;"
		"  border: 1px solid #3B82F6;"
		"  border-radius: 6px;"
		"  padding: 4px 12px;"
		"  font-size: 12px;"
		"  font-weight: 600;"
		"}"
		"QPushButton:hover {"
		"  background-color: #2563EB;"
		"  color: #FFFFFF;"
		"}"));
	QObject::connect(_attachButton, &QPushButton::clicked, this, [this] {
		if (_onAttach && !_filePath.isEmpty()) {
			_onAttach(_filePath);
		}
	});

	_dismissButton = new QPushButton(QString::fromUtf8("✕"), this);
	_dismissButton->setCursor(Qt::PointingHandCursor);
	_dismissButton->setFocusPolicy(Qt::NoFocus);
	_dismissButton->setToolTip(QString::fromUtf8("Убрать вложение"));
	_dismissButton->setFixedSize(28, 28);
	_dismissButton->setStyleSheet(QStringLiteral(
		"QPushButton {"
		"  background-color: transparent;"
		"  color: #8B949E;"
		"  border: 1px solid #262A34;"
		"  border-radius: 6px;"
		"  font-size: 12px;"
		"}"
		"QPushButton:hover {"
		"  background-color: #262A34;"
		"  color: #E6EDF3;"
		"}"));
	QObject::connect(_dismissButton, &QPushButton::clicked, this, [this] {
		if (_onDismiss) {
			_onDismiss();
		}
	});
}

void StagedAttachmentBar::setAttachment(
		const QString &filePath,
		const QString &fileName,
		qint64 bytes) {
	_filePath = filePath;
	_fileName = fileName.trimmed().isEmpty()
		? QFileInfo(filePath).fileName()
		: fileName.trimmed();
	_subtitle = QString::fromUtf8("Локальный черновик · %1 · нажмите «Прикрепить» для отправки")
		.arg(FormatBytesCompact(bytes));

	QImage loaded(filePath);
	if (!loaded.isNull()) {
		_thumbnail = loaded.scaled(
			68,
			68,
			Qt::KeepAspectRatioByExpanding,
			Qt::SmoothTransformation);
	} else {
		_thumbnail = {};
	}
	layoutButtons();
	update();
}

void StagedAttachmentBar::setOnAttach(std::function<void(const QString &)> callback) {
	_onAttach = std::move(callback);
}

void StagedAttachmentBar::setOnDismiss(std::function<void()> callback) {
	_onDismiss = std::move(callback);
}

void StagedAttachmentBar::resizeEvent(QResizeEvent *event) {
	QWidget::resizeEvent(event);
	layoutButtons();
}

void StagedAttachmentBar::layoutButtons() {
	if (!_attachButton || !_dismissButton) {
		return;
	}
	const int padRight = 12;
	const int gap = 8;
	const int dismissX = std::max(0, width() - padRight - _dismissButton->width());
	const int dismissY = (height() - _dismissButton->height()) / 2;
	_dismissButton->move(dismissX, dismissY);

	_attachButton->adjustSize();
	const int attachH = 28;
	const int attachW = std::max(92, _attachButton->sizeHint().width());
	_attachButton->setGeometry(
		std::max(0, dismissX - gap - attachW),
		(height() - attachH) / 2,
		attachW,
		attachH);
}

void StagedAttachmentBar::paintEvent(QPaintEvent *) {
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	// Obsidian Stealth dark surface + 1px top/bottom separator.
	p.fillRect(rect(), QColor(0x12, 0x15, 0x1C));
	p.fillRect(0, 0, width(), 1, QColor(0x26, 0x2A, 0x34));
	p.fillRect(0, height() - 1, width(), 1, QColor(0x1C, 0x1F, 0x26));

	const int thumbSize = 34;
	const int leftPad = 14;
	const QRect thumbRect(leftPad, (height() - thumbSize) / 2, thumbSize, thumbSize);

	QPainterPath clipPath;
	clipPath.addRoundedRect(thumbRect, 6, 6);
	p.save();
	p.setClipPath(clipPath);
	if (!_thumbnail.isNull()) {
		const QRect src(
			std::max(0, (_thumbnail.width() - thumbSize * 2) / 2),
			std::max(0, (_thumbnail.height() - thumbSize * 2) / 2),
			std::min(_thumbnail.width(), thumbSize * 2),
			std::min(_thumbnail.height(), thumbSize * 2));
		p.drawImage(thumbRect, _thumbnail, src);
	} else {
		p.fillRect(thumbRect, QColor(0x1E, 0x24, 0x30));
		p.setPen(QColor(0x60, 0xA5, 0xFA));
		p.drawText(thumbRect, Qt::AlignCenter, QStringLiteral("IMG"));
	}
	p.restore();
	p.setPen(QPen(QColor(0x30, 0x36, 0x45), 1.0));
	p.drawRoundedRect(thumbRect, 6, 6);

	const int textLeft = thumbRect.right() + 12;
	const int textRight = (_attachButton ? _attachButton->x() : width()) - 12;
	const int textWidth = std::max(40, textRight - textLeft);

	QFont titleFont = font();
	titleFont.setPointSize(10);
	titleFont.setWeight(QFont::DemiBold);
	p.setFont(titleFont);
	p.setPen(QColor(0xE6, 0xED, 0xF3));
	const QFontMetrics titleFm(titleFont);
	p.drawText(
		QRect(textLeft, 6, textWidth, 18),
		Qt::AlignLeft | Qt::AlignVCenter,
		titleFm.elidedText(_fileName, Qt::ElideMiddle, textWidth));

	QFont subFont = font();
	subFont.setPointSize(9);
	p.setFont(subFont);
	p.setPen(QColor(0x8B, 0x94, 0x9E));
	const QFontMetrics subFm(subFont);
	p.drawText(
		QRect(textLeft, 24, textWidth, 18),
		Qt::AlignLeft | Qt::AlignVCenter,
		subFm.elidedText(_subtitle, Qt::ElideRight, textWidth));
}

} // namespace Ayu
