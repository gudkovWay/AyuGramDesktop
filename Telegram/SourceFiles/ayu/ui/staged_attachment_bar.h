#pragma once

#include <QtCore/QString>
#include <QtGui/QImage>
#include <QtWidgets/QWidget>
#include <functional>

class QPushButton;

namespace Ayu {

// Clean local pending-draft attachment bar rendered above the composer field
// when MCP `stage_reply_draft` supplies an optional local image/file.
// Explicitly requires user click on "Прикрепить" (opens SendFilesBox — ZERO auto-send)
// or "✕" (dismisses staged attachment).
class StagedAttachmentBar final : public QWidget {
public:
	explicit StagedAttachmentBar(QWidget *parent = nullptr);

	void setAttachment(const QString &filePath, const QString &fileName, qint64 bytes);
	[[nodiscard]] QString filePath() const { return _filePath; }

	void setOnAttach(std::function<void(const QString &)> callback);
	void setOnDismiss(std::function<void()> callback);

	static constexpr int kBarHeight = 48;

protected:
	void paintEvent(QPaintEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;

private:
	void layoutButtons();

	QString _filePath;
	QString _fileName;
	QString _subtitle;
	QImage _thumbnail;
	QPushButton *_attachButton = nullptr;
	QPushButton *_dismissButton = nullptr;
	std::function<void(const QString &)> _onAttach;
	std::function<void()> _onDismiss;
};

} // namespace Ayu
