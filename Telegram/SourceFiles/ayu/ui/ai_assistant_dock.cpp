#include "ayu/ui/ai_assistant_dock.h"

#include "ayu/features/telegram_mcp_runtime.h"
#include "ayu/ui/frame02_paint.h"
#include "ayu/ui/obsidian_design.h"
#include "ui/style/style_core_scale.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QMetaObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QClipboard>
#include <QtGui/QDesktopServices>
#include <QtGui/QFont>
#include <QtGui/QFontMetrics>
#include <QtGui/QGuiApplication>
#include <QtGui/QImage>
#include <QtGui/QKeyEvent>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtGui/QWheelEvent>
#include <QtWidgets/QFrame>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QInputDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace Ayu::Obsidian {
namespace {

QString RgbaCss(const QColor &c, double alpha) {
	return QStringLiteral("rgba(%1, %2, %3, %4)")
		.arg(c.red())
		.arg(c.green())
		.arg(c.blue())
		.arg(std::clamp(alpha, 0.0, 1.0), 0, 'f', 3);
}

QColor BlendColors(const QColor &a, const QColor &b, double t) {
	t = std::clamp(t, 0.0, 1.0);
	return QColor(
		qRound(a.red() + (b.red() - a.red()) * t),
		qRound(a.green() + (b.green() - a.green()) * t),
		qRound(a.blue() + (b.blue() - a.blue()) * t),
		qRound(a.alpha() + (b.alpha() - a.alpha()) * t));
}

QString FormatTokenCount(qint64 tokens) {
	if (tokens <= 0) return QStringLiteral("0");
	if (tokens >= 1000000) {
		const auto m = double(tokens) / 1000000.0;
		return (std::abs(m - std::round(m)) < 0.05)
			? QStringLiteral("%1M").arg(qRound(m))
			: QStringLiteral("%1M").arg(m, 0, 'f', 1);
	}
	if (tokens >= 1000) {
		return QStringLiteral("%1K").arg(qRound(double(tokens) / 1000.0));
	}
	return QString::number(tokens);
}

QString FormatDuration(qint64 ms) {
	if (ms <= 0) return {};
	if (ms < 1000) return QStringLiteral("%1ms").arg(ms);
	return QStringLiteral("%1s").arg(double(ms) / 1000.0, 0, 'f', 1);
}

QString ElideText(const QString &s, int maxLen) {
	const auto clean = s.simplified();
	if (clean.size() <= maxLen) return clean;
	return clean.left(std::max(1, maxLen - 1)) + QStringLiteral("…");
}

struct DockMetrics {
	QString fontFamily;
	int basePx = 17;      // Chat bubbles, streaming text, composer, header title
	int h1Px = 19;        // Markdown #
	int h2Px = 18;        // Markdown ##
	int h3Px = 17;        // Markdown ###
	int codePx = 15;      // Fenced & inline code, buttons, tabs, approvals, policy titles
	int metaPx = 13;      // Chips, telemetry, timestamps, tool traces, citations, footer actions
	int microPx = 12;     // Compact badges & dropdown meta
	int padXs = 4;
	int padSm = 6;
	int padMd = 10;
	int padLg = 12;
	int headerH = 52;
	int composerH = 60;
	int iconBtn = 28;
	int newBtn = 28;
	int sendBtn = 34;
	int swatch = 16;
	int policyRowMinH = 48;
	int thumbW = 110;
	int thumbH = 68;
	int chipRadius = 6;
	int controlRadius = 8;
	int cardRadius = 12;
	int threadPickerMaxW = 152;
};

int ScalePx(int px) {
	return std::max(1, style::ConvertScale(px));
}

DockMetrics ComputeDockMetrics(const DesignTokens &d) {
	const auto rawBase = std::clamp(
		d.typography.assistantSizePx > 0 ? d.typography.assistantSizePx : 17,
		10,
		32);
	const auto family = !d.typography.assistantFamily.trimmed().isEmpty()
		? d.typography.assistantFamily.trimmed()
		: (!d.typography.monoFamily.trimmed().isEmpty()
			? d.typography.monoFamily.trimmed()
			: QStringLiteral("Maple Mono"));

	DockMetrics m;
	m.fontFamily = family;
	m.basePx = ScalePx(rawBase);
	m.h1Px = ScalePx(rawBase + 2);
	m.h2Px = ScalePx(rawBase + 1);
	m.h3Px = ScalePx(rawBase);
	m.codePx = ScalePx(std::max(10, rawBase - 2));
	m.metaPx = ScalePx(std::max(9, rawBase - 4));
	m.microPx = ScalePx(std::max(9, rawBase - 5));
	m.padXs = ScalePx(4);
	m.padSm = ScalePx(6);
	m.padMd = ScalePx(10);
	m.padLg = ScalePx(12);
	m.headerH = ScalePx(std::max(50, rawBase * 3));
	m.composerH = ScalePx(std::max(56, rawBase * 3 + 12));
	m.iconBtn = ScalePx(28);
	m.newBtn = ScalePx(28);
	m.sendBtn = ScalePx(34);
	m.swatch = ScalePx(16);
	m.policyRowMinH = ScalePx(std::max(44, rawBase * 3));
	m.thumbW = ScalePx(110);
	m.thumbH = ScalePx(68);
	m.chipRadius = ScalePx(d.radii.chip);
	m.controlRadius = ScalePx(d.radii.control);
	m.cardRadius = ScalePx(d.radii.card);
	m.threadPickerMaxW = ScalePx(148);
	return m;
}

QString ChipStyleSheet(const DesignTokens &d, const QColor &base, double fillAlpha, double borderAlpha) {
	const auto m = ComputeDockMetrics(d);
	return QStringLiteral(
		"QLabel, QPushButton {"
		" background: %1;"
		" color: %2;"
		" border: %3px solid %4;"
		" border-radius: %5px;"
		" font-family: '%6', 'Maple Mono', monospace;"
		" font-size: %7px;"
		" font-weight: 600;"
		" letter-spacing: 0.2px;"
		" padding: %8px %9px;"
		" min-height: %10px;"
		"}"
		"QPushButton:hover { background: %11; }"
		"QPushButton:disabled { opacity: 0.9; }")
		.arg(RgbaCss(base, fillAlpha))
		.arg(FormatHexColor(base))
		.arg(d.borders.widthPx)
		.arg(RgbaCss(base, borderAlpha))
		.arg(m.chipRadius)
		.arg(m.fontFamily)
		.arg(m.metaPx)
		.arg(ScalePx(2))
		.arg(ScalePx(7))
		.arg(ScalePx(20))
		.arg(RgbaCss(base, std::min(0.24, fillAlpha + 0.08)));
}

QString CompactModelName(const QString &name) {
	auto s = name.trimmed();
	if (s.compare(QStringLiteral("DeepSeek-V4.1-Flash"), Qt::CaseInsensitive) == 0) {
		return QStringLiteral("DeepSeek 4.1F");
	}
	if (s.compare(QStringLiteral("DeepSeek-V4.1"), Qt::CaseInsensitive) == 0) {
		return QStringLiteral("DeepSeek 4.1");
	}
	if (s.startsWith(QStringLiteral("Claude "), Qt::CaseInsensitive)) {
		return s.mid(7);
	}
	if (s.compare(QStringLiteral("Gemini 3 Flash"), Qt::CaseInsensitive) == 0) {
		return QStringLiteral("Gemini 3F");
	}
	return s;
}

void ClearLayout(QVBoxLayout *layout) {
	if (!layout) return;
	while (auto *item = layout->takeAt(0)) {
		if (auto *w = item->widget()) {
			w->hide();
			w->setParent(nullptr);
			w->deleteLater();
		}
		delete item;
	}
}

QString FormatDiffSummary(const QJsonObject &diff, int revision) {
	QStringList parts;
	for (auto it = diff.begin(); it != diff.end(); ++it) {
		const auto obj = it.value().toObject();
		const auto fromVal = obj.value(QStringLiteral("from")).toVariant().toString();
		const auto toVal = obj.value(QStringLiteral("to")).toVariant().toString();
		parts.push_back(QStringLiteral("%1: %2 → %3").arg(it.key(), fromVal, toVal));
		if (parts.size() >= 2) break;
	}
	if (parts.isEmpty()) {
		return QStringLiteral("change_design · r%1 · design.json").arg(revision);
	}
	return QStringLiteral("change_design · r%1 · %2").arg(revision).arg(parts.join(QStringLiteral(", ")));
}

// Convert prose Markdown (excluding fenced code blocks) into safe Obsidian Stealth HTML
// with clickable Telegram citations: [<chatTitle> · #<messageId>].
QString ProseMarkdownToHtml(const QString &raw, const DesignTokens &d) {
	const auto m = ComputeDockMetrics(d);
	const auto accentHex = FormatHexColor(d.accent.resolved);
	const auto bg3Hex = FormatHexColor(d.surfaces.bg3);
	const auto textPrimary = FormatHexColor(d.text.primary);
	const auto dockFont = m.fontFamily;

	const auto formatInline = [&](const QString &line) -> QString {
		auto s = line.toHtmlEscaped();

		// Clickable Telegram citations: [chatTitle · #12491] or [chatTitle #12491]
		static const QRegularExpression citeRe(
			QStringLiteral(R"(\[([^\[\]]+?)\s*(?:·|\||-)\s*#(\d+)\])"));
		QString out;
		int lastPos = 0;
		auto it = citeRe.globalMatch(s);
		while (it.hasNext()) {
			const auto match = it.next();
			out += s.mid(lastPos, match.capturedStart() - lastPos);
			const auto title = match.captured(1).trimmed();
			const auto msgId = match.captured(2);
			const auto encodedTitle = QString::fromUtf8(QUrl::toPercentEncoding(title));
			out += QStringLiteral(
				"<a href=\"tgcite://%1/%2\" style=\"color:%3; background:%4; text-decoration:none; font-family:'%5','Maple Mono',monospace; font-size:%6px;\">&nbsp;[%7 · #%2]&nbsp;</a>")
				.arg(encodedTitle, msgId, accentHex, RgbaCss(d.accent.resolved, 0.14), dockFont)
				.arg(m.metaPx)
				.arg(title);
			lastPos = match.capturedEnd();
		}
		out += s.mid(lastPos);
		s = out;

		// Inline code `code`
		static const QRegularExpression codeRe(QStringLiteral(R"(`([^`]+)`)"));
		s.replace(codeRe, QStringLiteral(
			"<code style=\"background:%1; color:%2; font-family:'%3','Maple Mono',monospace; font-size:%4px;\">&nbsp;\\1&nbsp;</code>")
			.arg(bg3Hex, textPrimary, dockFont).arg(m.codePx));

		// **bold**
		static const QRegularExpression boldRe(QStringLiteral(R"(\*\*([^*]+)\*\*)"));
		s.replace(boldRe, QStringLiteral("<b>\\1</b>"));

		// *italic*
		static const QRegularExpression italicRe(QStringLiteral(R"((?<!\*)\*([^*]+)\*(?!\*))"));
		s.replace(italicRe, QStringLiteral("<i>\\1</i>"));

		// Markdown links [label](https://...)
		static const QRegularExpression linkRe(QStringLiteral(R"(\[([^\]]+)\]\((https?://[^\s)]+)\))"));
		s.replace(linkRe, QStringLiteral(
			"<a href=\"\\2\" style=\"color:%1; text-decoration:underline;\">\\1</a>").arg(accentHex));
		return s;
	};

	const auto lines = raw.split(QLatin1Char('\n'));
	QStringList htmlLines;
	for (const auto &line : lines) {
		const auto trimmed = line.trimmed();
		if (trimmed.startsWith(QStringLiteral("### "))) {
			htmlLines.push_back(QStringLiteral("<div style=\"font-size:%1px;font-weight:600;margin-top:%2px;margin-bottom:%3px;\">%4</div>")
				.arg(m.h3Px).arg(m.padXs).arg(ScalePx(2)).arg(formatInline(trimmed.mid(4))));
		} else if (trimmed.startsWith(QStringLiteral("## "))) {
			htmlLines.push_back(QStringLiteral("<div style=\"font-size:%1px;font-weight:600;margin-top:%2px;margin-bottom:%3px;\">%4</div>")
				.arg(m.h2Px).arg(m.padXs).arg(ScalePx(2)).arg(formatInline(trimmed.mid(3))));
		} else if (trimmed.startsWith(QStringLiteral("# "))) {
			htmlLines.push_back(QStringLiteral("<div style=\"font-size:%1px;font-weight:600;margin-top:%2px;margin-bottom:%3px;\">%4</div>")
				.arg(m.h1Px).arg(m.padXs).arg(ScalePx(3)).arg(formatInline(trimmed.mid(2))));
		} else if (trimmed.startsWith(QStringLiteral("- ")) || trimmed.startsWith(QStringLiteral("* "))
			|| trimmed.startsWith(QStringLiteral("• "))) {
			htmlLines.push_back(QStringLiteral("<div style=\"margin-left:%1px;margin-top:%2px;\">• %3</div>")
				.arg(m.padSm).arg(ScalePx(2)).arg(formatInline(trimmed.mid(2))));
		} else if (trimmed.isEmpty()) {
			htmlLines.push_back(QStringLiteral("<div style=\"height:%1px;\"></div>").arg(m.padXs));
		} else {
			htmlLines.push_back(QStringLiteral("<div>%1</div>").arg(formatInline(line)));
		}
	}
	return htmlLines.join(QString());
}

struct MarkdownSegment {
	bool isCode = false;
	QString language;
	QString content;
};

std::vector<MarkdownSegment> SplitMarkdownSegments(const QString &text) {
	std::vector<MarkdownSegment> result;
	const auto lines = text.split(QLatin1Char('\n'));
	bool inCode = false;
	QString codeLang;
	QStringList buf;
	for (const auto &line : lines) {
		const auto trimmed = line.trimmed();
		if (trimmed.startsWith(QStringLiteral("```"))) {
			if (!inCode) {
				if (!buf.isEmpty()) {
					result.push_back({ false, {}, buf.join(QLatin1Char('\n')) });
					buf.clear();
				}
				inCode = true;
				codeLang = trimmed.mid(3).trimmed();
			} else {
				result.push_back({ true, codeLang, buf.join(QLatin1Char('\n')) });
				buf.clear();
				codeLang.clear();
				inCode = false;
			}
		} else {
			buf.push_back(line);
		}
	}
	if (!buf.isEmpty()) {
		result.push_back({ inCode, codeLang, buf.join(QLatin1Char('\n')) });
	}
	return result;
}

class BareGlyphButton final : public QPushButton {
public:
	BareGlyphButton(Frame02::Glyph glyph, QWidget *parent = nullptr)
	: QPushButton(parent)
	, _glyph(glyph) {
		setCursor(Qt::PointingHandCursor);
		setFlat(true);
		setAttribute(Qt::WA_Hover, true);
		setFixedSize(28, 28);
	}

	void setGlyph(Frame02::Glyph glyph) {
		if (_glyph != glyph) {
			_glyph = glyph;
			update();
		}
	}

	void setPrimary(bool primary) {
		if (_primary != primary) {
			_primary = primary;
			update();
		}
	}

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter p(this);
		Frame02::KeyState st;
		st.hovered = underMouse() ? 1.0 : 0.0;
		st.pressed = isDown() ? 1.0 : 0.0;
		st.disabled = !isEnabled();
		st.focused = hasFocus();
		st.primary = _primary;
		Frame02::PaintKey(p, rect(), _glyph, st);
	}

private:
	Frame02::Glyph _glyph;
	bool _primary = false;
};

class DecisionCardWidget final : public QWidget {
public:
	explicit DecisionCardWidget(QWidget *parent = nullptr)
	: QWidget(parent) {
		setAttribute(Qt::WA_StyledBackground, false);
	}

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter p(this);
		Frame02::PaintDecisionCardFrame(p, rect());
	}
};

class RichToolTraceWidget final : public QWidget {
public:
	RichToolTraceWidget(
			const std::vector<Mcp::AssistantToolTrace> &traces,
			const DesignTokens &d,
			QWidget *parent = nullptr)
	: QWidget(parent) {
		const auto m = ComputeDockMetrics(d);
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(m.padMd, ScalePx(7), m.padMd, ScalePx(7));
		root->setSpacing(ScalePx(5));

		qint64 totalMs = 0;
		bool hasArtifact = false;
		for (const auto &tr : traces) {
			totalMs += std::max<qint64>(0, tr.durationMs);
			if (!tr.artifactPath.isEmpty()) hasArtifact = true;
		}

		auto *toggle = new QPushButton(this);
		toggle->setFlat(true);
		toggle->setCursor(Qt::PointingHandCursor);
		toggle->setStyleSheet(QStringLiteral(
			"QPushButton {"
			" text-align: left;"
			" border: none;"
			" background: transparent;"
			" color: %1;"
			" font-family: '%2', 'Maple Mono', monospace;"
			" font-size: %3px;"
			" padding: 0px;"
			"}"
			"QPushButton:hover { color: %4; }")
			.arg(FormatHexColor(d.text.secondary))
			.arg(m.fontFamily)
			.arg(m.metaPx)
			.arg(FormatHexColor(d.text.primary)));

		const auto countStr = (traces.size() == 1)
			? QStringLiteral("1 tool")
			: QStringLiteral("%1 tools").arg(traces.size());
		const auto durStr = FormatDuration(totalMs);
		const auto summaryText = durStr.isEmpty()
			? countStr
			: QStringLiteral("%1 · %2").arg(countStr, durStr);

		// Expand automatically when a visual artifact thumbnail is present.
		const auto initiallyOpen = hasArtifact;
		toggle->setText(QStringLiteral("%1 %2")
			.arg(initiallyOpen ? QStringLiteral("▾") : QStringLiteral("▸"), summaryText));
		root->addWidget(toggle);

		auto *details = new QWidget(this);
		details->setVisible(initiallyOpen);
		auto *detLayout = new QVBoxLayout(details);
		detLayout->setContentsMargins(m.padXs, ScalePx(2), 0, 0);
		detLayout->setSpacing(ScalePx(5));

		for (const auto &tr : traces) {
			auto *row = new QLabel(details);
			row->setWordWrap(true);
			row->setTextInteractionFlags(Qt::TextSelectableByMouse);
			const auto mark = tr.ok ? QStringLiteral("✓") : QStringLiteral("✕");
			const auto color = tr.ok ? FormatHexColor(d.semantics.ok) : FormatHexColor(d.semantics.err);
			auto line = QStringLiteral("%1 %2").arg(mark, tr.label.isEmpty() ? tr.name : tr.label);
			if (!tr.detail.isEmpty()) {
				line += QStringLiteral(" · %1").arg(ElideText(tr.detail, 72));
			}
			if (tr.durationMs > 0) {
				line += QStringLiteral(" (%1)").arg(FormatDuration(tr.durationMs));
			}
			row->setText(line);
			row->setStyleSheet(QStringLiteral(
				"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
				.arg(color, m.fontFamily).arg(m.metaPx));
			detLayout->addWidget(row);

			if (!tr.artifactPath.isEmpty()) {
				const QFileInfo fi(tr.artifactPath);
				if (fi.exists() && fi.isFile()) {
					auto *artWrap = new QHBoxLayout();
					artWrap->setContentsMargins(ScalePx(14), ScalePx(2), 0, ScalePx(2));
					artWrap->setSpacing(ScalePx(8));

					QImage img(tr.artifactPath);
					if (!img.isNull()) {
						auto *thumb = new QLabel(details);
						const auto scaled = QPixmap::fromImage(img).scaled(
							m.thumbW, m.thumbH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
						thumb->setPixmap(scaled);
						thumb->setStyleSheet(QStringLiteral(
							"background: %1; border: 1px solid %2; border-radius: %3px; padding: 1px;")
							.arg(FormatHexColor(d.surfaces.bg0), FormatHexColor(d.borders.def))
							.arg(m.chipRadius));
						artWrap->addWidget(thumb);
					}

					const auto btnCss = QStringLiteral(
						"QPushButton {"
						" background: %1;"
						" color: %2;"
						" border: 1px solid %3;"
						" border-radius: %4px;"
						" font-family: '%5', 'Maple Mono', monospace;"
						" font-size: %6px;"
						" padding: %7px %8px;"
						"}"
						"QPushButton:hover { color: %9; border-color: %10; }")
						.arg(FormatHexColor(d.surfaces.bg2))
						.arg(FormatHexColor(d.text.secondary))
						.arg(FormatHexColor(d.borders.def))
						.arg(m.chipRadius)
						.arg(m.fontFamily)
						.arg(m.metaPx)
						.arg(ScalePx(3))
						.arg(ScalePx(9))
						.arg(FormatHexColor(d.text.primary))
						.arg(FormatHexColor(d.accent.resolved));

					auto *openBtn = new QPushButton(QStringLiteral("Open"), details);
					openBtn->setCursor(Qt::PointingHandCursor);
					openBtn->setStyleSheet(btnCss);
					const auto filePath = tr.artifactPath;
					QObject::connect(openBtn, &QPushButton::clicked, openBtn, [filePath] {
						QDesktopServices::openUrl(QUrl::fromLocalFile(filePath));
					});

					auto *folderBtn = new QPushButton(QStringLiteral("Folder"), details);
					folderBtn->setCursor(Qt::PointingHandCursor);
					folderBtn->setStyleSheet(btnCss);
					const auto dirPath = fi.absolutePath();
					QObject::connect(folderBtn, &QPushButton::clicked, folderBtn, [dirPath] {
						QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
					});

					artWrap->addWidget(openBtn, 0, Qt::AlignBottom);
					artWrap->addWidget(folderBtn, 0, Qt::AlignBottom);
					artWrap->addStretch(1);
					detLayout->addLayout(artWrap);
				}
			}
		}
		root->addWidget(details);

		QObject::connect(toggle, &QPushButton::clicked, this, [toggle, details, summaryText] {
			const auto open = !details->isVisible();
			details->setVisible(open);
			toggle->setText(QStringLiteral("%1 %2")
				.arg(open ? QStringLiteral("▾") : QStringLiteral("▸"), summaryText));
		});

		setStyleSheet(QStringLiteral(
			"background: %1; border: %2px solid %3; border-radius: %4px;")
			.arg(FormatHexColor(d.surfaces.bg1))
			.arg(d.borders.widthPx)
			.arg(FormatHexColor(d.borders.subtle))
			.arg(m.controlRadius));
	}
};

} // namespace

AiAssistantDock::AiAssistantDock(QWidget *parent)
: QWidget(parent) {
	setAttribute(Qt::WA_OpaquePaintEvent, true);
	setAutoFillBackground(false);

	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(1, 0, 0, 0); // 1px left hairline border
	root->setSpacing(0);

	// 1. Header Row (52px, bg.1, 1px bottom subtle hairline):
	//    [▾ Active Thread] [+]   [Assistant | Policy] [×]
	_header = new QWidget(this);
	_header->setFixedHeight(50);
	auto *headerLayout = new QHBoxLayout(_header);
	headerLayout->setContentsMargins(10, 6, 8, 6);
	headerLayout->setSpacing(6);

	_threadPickerBtn = new QPushButton(QStringLiteral("▾ General"), _header);
	_threadPickerBtn->setCursor(Qt::PointingHandCursor);
	_threadPickerBtn->setMaximumWidth(152);
	_threadPickerBtn->setToolTip(QStringLiteral("Switch or manage AI threads"));

	_newThreadBtn = new QPushButton(QStringLiteral("+"), _header);
	_newThreadBtn->setCursor(Qt::PointingHandCursor);
	_newThreadBtn->setFixedSize(26, 26);
	_newThreadBtn->setToolTip(QStringLiteral("New AI thread"));

	_assistantTabBtn = new QPushButton(QStringLiteral("Assistant"), _header);
	_assistantTabBtn->setCursor(Qt::PointingHandCursor);
	_assistantTabBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	_policyTabBtn = new QPushButton(QStringLiteral("Policy"), _header);
	_policyTabBtn->setCursor(Qt::PointingHandCursor);
	_policyTabBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

	auto *closeBtn = new BareGlyphButton(Frame02::Glyph::Close, _header);
	closeBtn->setToolTip(QStringLiteral("Close AI Assistant (Ctrl+Shift+A)"));
	_closeBtn = closeBtn;

	headerLayout->addWidget(_threadPickerBtn);
	headerLayout->addWidget(_newThreadBtn);
	headerLayout->addStretch(1);
	headerLayout->addWidget(_assistantTabBtn);
	headerLayout->addWidget(_policyTabBtn);
	headerLayout->addWidget(_closeBtn);
	root->addWidget(_header);

	// 2. Stacked tabs (Assistant | Policy)
	_stack = new QStackedWidget(this);
	root->addWidget(_stack, 1);

	// --- Tab 0: Assistant ---
	auto *assistantPage = new QWidget(_stack);
	auto *assistantLayout = new QVBoxLayout(assistantPage);
	assistantLayout->setContentsMargins(0, 0, 0, 0);
	assistantLayout->setSpacing(0);

	// 2A. Telemetry & Controls Strip: [24% · 31K/128K + bar] [Compact] [DeepSeek-V4.1-Flash · low ▾]
	_telemetryStrip = new QWidget(assistantPage);
	auto *teleLayout = new QHBoxLayout(_telemetryStrip);
	teleLayout->setContentsMargins(12, 8, 10, 8);
	teleLayout->setSpacing(6);

	auto *meterCol = new QVBoxLayout();
	meterCol->setContentsMargins(0, 0, 0, 0);
	meterCol->setSpacing(4);
	_contextLabel = new QLabel(QStringLiteral("0% · 0/1M"), _telemetryStrip);
	_contextTrack = new QWidget(_telemetryStrip);
	_contextTrack->setFixedHeight(3);
	_contextFill = new QWidget(_contextTrack);
	_contextFill->setGeometry(0, 0, 0, 3);
	meterCol->addWidget(_contextLabel);
	meterCol->addWidget(_contextTrack);

	_compactBtn = new QPushButton(QStringLiteral("Compact"), _telemetryStrip);
	_compactBtn->setCursor(Qt::PointingHandCursor);
	_compactBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	_compactBtn->setToolTip(QStringLiteral("Compact current AI thread context (/compact)"));

	_modelBtn = new QPushButton(QStringLiteral("DeepSeek 4.1F · low ▾"), _telemetryStrip);
	_modelBtn->setCursor(Qt::PointingHandCursor);
	_modelBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	_modelBtn->setToolTip(QStringLiteral("Switch AI model and thinking effort"));

	teleLayout->addLayout(meterCol, 1);
	teleLayout->addWidget(_compactBtn);
	teleLayout->addWidget(_modelBtn);
	assistantLayout->addWidget(_telemetryStrip);

	// 2B. Pending DecisionCards section
	_approvalsSection = new QWidget(assistantPage);
	_approvalsLayout = new QVBoxLayout(_approvalsSection);
	_approvalsLayout->setContentsMargins(12, 8, 12, 4);
	_approvalsLayout->setSpacing(8);
	_approvalsSection->setVisible(false);
	assistantLayout->addWidget(_approvalsSection);

	// 2C. Compact change_design · design.json undo bar
	_designBar = new QWidget(assistantPage);
	auto *designBarLayout = new QHBoxLayout(_designBar);
	designBarLayout->setContentsMargins(10, 5, 10, 5);
	designBarLayout->setSpacing(8);
	_designBarLabel = new QLabel(_designBar);
	_designUndoBtn = new QPushButton(QStringLiteral("Undo"), _designBar);
	_designUndoBtn->setCursor(Qt::PointingHandCursor);
	designBarLayout->addWidget(_designBarLabel, 1);
	designBarLayout->addWidget(_designUndoBtn);
	auto *designWrap = new QWidget(assistantPage);
	auto *designWrapLayout = new QVBoxLayout(designWrap);
	designWrapLayout->setContentsMargins(12, 4, 12, 2);
	designWrapLayout->addWidget(_designBar);
	_designBar->setVisible(false);
	assistantLayout->addWidget(designWrap);

	// 2D. Scrollable local chat stream + floating "↓ New output" pill
	_chatScroll = new QScrollArea(assistantPage);
	_chatScroll->setWidgetResizable(true);
	_chatScroll->setFrameShape(QFrame::NoFrame);
	_chatScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	_chatContainer = new QWidget(_chatScroll);
	_chatLayout = new QVBoxLayout(_chatContainer);
	_chatLayout->setContentsMargins(12, 10, 12, 12);
	_chatLayout->setSpacing(10);
	_chatLayout->addStretch(1);
	_chatScroll->setWidget(_chatContainer);
	assistantLayout->addWidget(_chatScroll, 1);

	_jumpBottomPill = new QPushButton(QStringLiteral("↓ New output"), _chatScroll->viewport());
	_jumpBottomPill->setCursor(Qt::PointingHandCursor);
	_jumpBottomPill->setVisible(false);
	connect(_jumpBottomPill, &QPushButton::clicked, this, [this] {
		pinScrollToBottom();
	});
	auto *chatScrollBar = _chatScroll->verticalScrollBar();
	connect(chatScrollBar, &QScrollBar::rangeChanged, this, [this](int, int max) {
		if (_rebuildingStream) {
			return;
		}
		if (_stickToBottom) {
			applyScrollValue(max);
			_hasUnseenStreamOutput = false;
		} else if (_pendingScrollRestore >= 0) {
			applyScrollValue(std::min(_pendingScrollRestore, max));
			if (max >= _pendingScrollRestore) {
				_pendingScrollRestore = -1;
			}
		}
		updateJumpToBottomPill();
	});
	connect(chatScrollBar, &QScrollBar::valueChanged, this, [this](int val) {
		if (_programmaticScroll || _rebuildingStream) {
			return;
		}
		const auto *sb = _chatScroll->verticalScrollBar();
		const auto nearBottom = (sb->maximum() - val) <= ScalePx(48);
		_stickToBottom = nearBottom;
		_pendingScrollRestore = -1;
		if (nearBottom) {
			_hasUnseenStreamOutput = false;
		}
		updateJumpToBottomPill();
	});

	// 2E. Bottom Composer Area: Horizontally-scrollable Chip Strip + Unified #121419 Pill
	auto *composerWrap = new QWidget(assistantPage);
	auto *composerWrapLayout = new QVBoxLayout(composerWrap);
	composerWrapLayout->setContentsMargins(12, 8, 12, 12);
	composerWrapLayout->setSpacing(7);

	_contextScroll = new QScrollArea(composerWrap);
	_contextScroll->setFrameShape(QFrame::NoFrame);
	_contextScroll->setWidgetResizable(true);
	_contextScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	_contextScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	_contextScroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	_contextScroll->viewport()->installEventFilter(this);

	_contextRowWidget = new QWidget(_contextScroll);
	auto *ctxRow = new QHBoxLayout(_contextRowWidget);
	ctxRow->setContentsMargins(0, 0, 0, 0);
	ctxRow->setSpacing(ScalePx(6));

	_pinnedChatChip = new QPushButton(_contextRowWidget);
	_pinnedChatChip->setCursor(Qt::PointingHandCursor);
	_pinnedChatChip->setVisible(false);
	_pinnedChatChip->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	_pinnedChatChip->setToolTip(QStringLiteral("Pinned Telegram chat context (click to remove for this turn)"));

	_quotedChip = new QPushButton(_contextRowWidget);
	_quotedChip->setCursor(Qt::PointingHandCursor);
	_quotedChip->setVisible(false);
	_quotedChip->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	_quotedChip->setToolTip(QStringLiteral("Quoted Telegram message (click to clear)"));

	_loopsChip = new QPushButton(_contextRowWidget);
	_loopsChip->setCursor(Qt::PointingHandCursor);
	_loopsChip->setVisible(false);
	_loopsChip->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	_loopsChip->setToolTip(QStringLiteral("Manage active local /loop schedules"));

	_quickDigestBtn = new QPushButton(QStringLiteral("Digest"), _contextRowWidget);
	_quickUnreadBtn = new QPushButton(QStringLiteral("Unread"), _contextRowWidget);
	_quickMentionsBtn = new QPushButton(QStringLiteral("Mentions"), _contextRowWidget);
	_quickSaveMediaBtn = new QPushButton(QStringLiteral("Save media"), _contextRowWidget);
	for (auto *btn : { _quickDigestBtn, _quickUnreadBtn, _quickMentionsBtn, _quickSaveMediaBtn }) {
		btn->setCursor(Qt::PointingHandCursor);
		btn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	}

	ctxRow->addWidget(_pinnedChatChip);
	ctxRow->addWidget(_quotedChip);
	ctxRow->addWidget(_quickDigestBtn);
	ctxRow->addWidget(_quickUnreadBtn);
	ctxRow->addWidget(_quickMentionsBtn);
	ctxRow->addWidget(_quickSaveMediaBtn);
	ctxRow->addWidget(_loopsChip);
	ctxRow->addStretch(1);
	_contextScroll->setWidget(_contextRowWidget);
	composerWrapLayout->addWidget(_contextScroll);

	_composerFrame = new QWidget(composerWrap);
	auto *composerRow = new QHBoxLayout(_composerFrame);
	composerRow->setContentsMargins(10, 6, 6, 6);
	composerRow->setSpacing(6);
	_composerEdit = new QPlainTextEdit(_composerFrame);
	_composerEdit->setPlaceholderText(QStringLiteral("Ask AI or /clear, /compact, /design..."));
	_composerEdit->setFixedHeight(50);
	_composerEdit->setFrameShape(QFrame::NoFrame);
	_composerEdit->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	_composerEdit->installEventFilter(this);

	auto *sendBtn = new BareGlyphButton(Frame02::Glyph::Send, _composerFrame);
	sendBtn->setPrimary(true);
	sendBtn->setFixedSize(32, 32);
	sendBtn->setToolTip(QStringLiteral("Send (Enter)"));
	_sendStopBtn = sendBtn;

	composerRow->addWidget(_composerEdit, 1);
	composerRow->addWidget(_sendStopBtn, 0, Qt::AlignBottom);
	composerWrapLayout->addWidget(_composerFrame);
	assistantLayout->addWidget(composerWrap);

	_stack->addWidget(assistantPage);

	// --- Tab 1: Policy ---
	auto *policyPage = new QWidget(_stack);
	auto *policyPageLayout = new QVBoxLayout(policyPage);
	policyPageLayout->setContentsMargins(12, 10, 12, 12);
	policyPageLayout->setSpacing(10);

	_guardCard = new QWidget(policyPage);
	auto *guardLayout = new QVBoxLayout(_guardCard);
	guardLayout->setContentsMargins(12, 10, 12, 10);
	guardLayout->setSpacing(6);
	auto *guardTop = new QHBoxLayout();
	guardTop->setContentsMargins(0, 0, 0, 0);
	guardTop->setSpacing(6);
	_guardTitle = new QLabel(QStringLiteral("INJECTION GUARD"), _guardCard);
	_guardChip = new QLabel(QStringLiteral("ON"), _guardCard);
	_guardResetBtn = new QPushButton(QStringLiteral("Reset"), _guardCard);
	_guardResetBtn->setCursor(Qt::PointingHandCursor);
	_guardResetBtn->setVisible(false);
	guardTop->addWidget(_guardTitle);
	guardTop->addStretch(1);
	guardTop->addWidget(_guardResetBtn);
	guardTop->addWidget(_guardChip);
	_socketInfoLabel = new QLabel(_guardCard);
	_socketInfoLabel->setWordWrap(true);
	_socketInfoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
	guardLayout->addLayout(guardTop);
	guardLayout->addWidget(_socketInfoLabel);
	policyPageLayout->addWidget(_guardCard);

	_policyScroll = new QScrollArea(policyPage);
	_policyScroll->setWidgetResizable(true);
	_policyScroll->setFrameShape(QFrame::NoFrame);
	_policyScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	_policyContainer = new QWidget(_policyScroll);
	_policyLayout = new QVBoxLayout(_policyContainer);
	_policyLayout->setContentsMargins(0, 0, 0, 0);
	_policyLayout->setSpacing(0);
	_policyScroll->setWidget(_policyContainer);
	policyPageLayout->addWidget(_policyScroll, 1);

	_accentCard = new QWidget(policyPage);
	auto *accentLayout = new QHBoxLayout(_accentCard);
	accentLayout->setContentsMargins(12, 10, 12, 10);
	accentLayout->setSpacing(10);
	_accentSwatch = new QWidget(_accentCard);
	_accentSwatch->setFixedSize(16, 16);
	auto *accentCol = new QVBoxLayout();
	accentCol->setContentsMargins(0, 0, 0, 0);
	accentCol->setSpacing(2);
	_accentTitle = new QLabel(QStringLiteral("Live OKLCH Accent"), _accentCard);
	_accentHexLabel = new QLabel(_accentCard);
	accentCol->addWidget(_accentTitle);
	accentCol->addWidget(_accentHexLabel);
	_reloadDesignBtn = new QPushButton(QStringLiteral("Reload design.json"), _accentCard);
	_reloadDesignBtn->setCursor(Qt::PointingHandCursor);
	accentLayout->addWidget(_accentSwatch);
	accentLayout->addLayout(accentCol, 1);
	accentLayout->addWidget(_reloadDesignBtn);
	policyPageLayout->addWidget(_accentCard);

	_stack->addWidget(policyPage);

	// Wire UI interactions
	connect(_threadPickerBtn, &QPushButton::clicked, this, [this] { showThreadDropdown(); });
	connect(_newThreadBtn, &QPushButton::clicked, this, [this] {
		(void)Mcp::Runtime::Instance().createThread();
		focusComposer();
	});
	connect(_assistantTabBtn, &QPushButton::clicked, this, [this] { setActiveTab(0); });
	connect(_policyTabBtn, &QPushButton::clicked, this, [this] { setActiveTab(1); });
	connect(_closeBtn, &QPushButton::clicked, this, [this] { Q_EMIT closeRequested(); });
	connect(_compactBtn, &QPushButton::clicked, this, [] {
		Mcp::Runtime::Instance().compactActiveThread();
	});
	connect(_modelBtn, &QPushButton::clicked, this, [this] { showModelMenu(); });
	connect(_designUndoBtn, &QPushButton::clicked, this, [this] {
		(void)Mcp::Runtime::Instance().undoLastDesign();
		rebuildDesignUndoBar();
	});
	connect(_sendStopBtn, &QPushButton::clicked, this, [this] {
		auto &rt = Mcp::Runtime::Instance();
		if (rt.isAssistantBusy()) {
			rt.stopAssistant();
		} else {
			submitPrompt();
		}
	});
	connect(_pinnedChatChip, &QPushButton::clicked, this, [this] {
		_chatPinDismissed = true;
		rebuildContextChipRow();
	});
	connect(_quotedChip, &QPushButton::clicked, this, [this] {
		_quotedContext = {};
		rebuildContextChipRow();
	});
	connect(_loopsChip, &QPushButton::clicked, this, [this] { showLoopsMenu(); });
	connect(_quickDigestBtn, &QPushButton::clicked, this, [this] {
		submitPrompt(QStringLiteral("Summarize the recent messages in the pinned chat with key decisions and citations."));
	});
	connect(_quickUnreadBtn, &QPushButton::clicked, this, [this] {
		submitPrompt(QStringLiteral("Give me a concise digest of my unread chats with message citations."));
	});
	connect(_quickMentionsBtn, &QPushButton::clicked, this, [this] {
		submitPrompt(QStringLiteral("Find recent messages in the pinned chat that need my attention or reply, with citations."));
	});
	connect(_quickSaveMediaBtn, &QPushButton::clicked, this, [this] {
		submitPrompt(QStringLiteral("Find the latest image or media attachment in the pinned chat and save it to ~/Desktop."));
	});
	connect(_guardResetBtn, &QPushButton::clicked, this, [] {
		Mcp::Runtime::Instance().resetInjectionGuardTaint();
	});
	connect(_reloadDesignBtn, &QPushButton::clicked, this, [this] {
		(void)ReloadDesignFromDisk();
		RefreshLiveAccent();
		applyDesignStyles();
	});

	// Wire live runtime signals
	auto &rt = Mcp::Runtime::Instance();
	connect(&rt, &Mcp::Runtime::socketStateChanged, this, [this] {
		rebuildHeaderState();
		rebuildPolicyList();
	});
	connect(&rt, &Mcp::Runtime::approvalsChanged, this, [this] {
		rebuildApprovals();
		rebuildHeaderState();
	});
	connect(&rt, &Mcp::Runtime::policyChanged, this, [this] {
		rebuildPolicyList();
	});
	connect(&rt, &Mcp::Runtime::designChanged, this, [this] {
		applyDesignStyles();
		rebuildDesignUndoBar();
	});
	connect(&rt, &Mcp::Runtime::threadsChanged, this, [this] {
		const auto activeId = Mcp::Runtime::Instance().activeThreadId();
		if (activeId != _lastRenderedThreadId) {
			_stickToBottom = true;
			_pendingScrollRestore = -1;
			_hasUnseenStreamOutput = false;
		}
		rebuildHeaderState();
		rebuildTelemetryStrip();
		rebuildChatStream();
		updateComposerButton();
	});
	connect(&rt, &Mcp::Runtime::contextChanged, this, [this] {
		rebuildTelemetryStrip();
	});
	connect(&rt, &Mcp::Runtime::loopsChanged, this, [this] {
		rebuildContextChipRow();
	});
	connect(&rt, &Mcp::Runtime::assistantDelta, this,
		[this](const QString &threadId, const QString &messageId, const QString &fullText) {
			handleAssistantDelta(threadId, messageId, fullText);
		});
	connect(&rt, &Mcp::Runtime::assistantUpdated, this, [this] {
		const auto shouldStick = _stickToBottom;
		rebuildHeaderState();
		rebuildTelemetryStrip();
		rebuildChatStream();
		updateComposerButton();
		if (!shouldStick) {
			_hasUnseenStreamOutput = true;
			updateJumpToBottomPill();
		}
	});

	const QPointer<AiAssistantDock> guard(this);
	_designListenerId = AddDesignChangeListener([guard](const DesignTokens &) {
		if (!guard) return;
		QMetaObject::invokeMethod(guard, [guard] {
			if (!guard) return;
			guard->applyDesignStyles();
			guard->rebuildTelemetryStrip();
			guard->rebuildDesignUndoBar();
			guard->rebuildChatStream();
			guard->rebuildApprovals();
			guard->rebuildContextChipRow();
			guard->rebuildPolicyList();
		}, Qt::QueuedConnection);
	});

	setActiveTab(0);
	applyDesignStyles();
	rebuildHeaderState();
	rebuildTelemetryStrip();
	rebuildApprovals();
	rebuildDesignUndoBar();
	rebuildChatStream();
	rebuildContextChipRow();
	rebuildPolicyList();
	updateComposerButton();
}

AiAssistantDock::~AiAssistantDock() {
	if (_designListenerId) {
		RemoveDesignChangeListener(_designListenerId);
		_designListenerId = 0;
	}
	if (_threadPopover) {
		_threadPopover->close();
	}
}

void AiAssistantDock::setActiveChatContextProvider(std::function<QString()> provider) {
	_contextProvider = std::move(provider);
}

void AiAssistantDock::setActiveChatInfoProvider(std::function<ActiveChatInfo()> provider) {
	_chatInfoProvider = std::move(provider);
	rebuildContextChipRow();
}

void AiAssistantDock::setJumpToMessageHandler(
		std::function<void(const QString &chatHint, qint64 messageId)> handler) {
	_jumpToMessageHandler = std::move(handler);
}

void AiAssistantDock::setInsertIntoChatHandler(std::function<void(const QString &text)> handler) {
	_insertIntoChatHandler = std::move(handler);
}

void AiAssistantDock::notifyActiveChatChanged(const QString &chatId, const QString &chatTitle) {
	if (chatId != _pinnedChatId || chatTitle != _pinnedChatTitle) {
		_pinnedChatId = chatId;
		_pinnedChatTitle = chatTitle;
		_chatPinDismissed = false;
		rebuildContextChipRow();
	}
}

void AiAssistantDock::openWithQuotedMessage(
		const QuotedMessageContext &ctx,
		bool draftReplyMode,
		bool summarizeFromHere) {
	setActiveTab(0);
	_pinnedChatId = ctx.chatId;
	_pinnedChatTitle = ctx.chatTitle;
	_chatPinDismissed = false;
	_quotedContext = ctx;
	rebuildContextChipRow();

	if (draftReplyMode) {
		submitPrompt(
			QStringLiteral("Draft a concise, natural reply to message #%1.").arg(ctx.messageId),
			true,
			false);
	} else if (summarizeFromHere) {
		submitPrompt(
			QStringLiteral("Summarize the conversation in this chat starting from message #%1 with citations.")
				.arg(ctx.messageId),
			false,
			true);
	} else {
		focusComposer();
	}
}

void AiAssistantDock::focusComposer() {
	setActiveTab(0);
	if (_composerEdit) {
		_composerEdit->setFocus(Qt::OtherFocusReason);
	}
}

void AiAssistantDock::showAssistantTab() {
	setActiveTab(0);
}

void AiAssistantDock::showPolicyTab() {
	setActiveTab(1);
}

void AiAssistantDock::paintEvent(QPaintEvent *event) {
	Q_UNUSED(event);
	const auto d = ActiveDesign();
	QPainter p(this);
	p.fillRect(rect(), d.surfaces.bg1);
	p.fillRect(QRect(0, 0, d.borders.widthPx, height()), d.borders.subtle);
}

void AiAssistantDock::resizeEvent(QResizeEvent *event) {
	QWidget::resizeEvent(event);
	refreshIfScaleChanged();
	rebuildTelemetryStrip();
	positionJumpToBottomPill();
}

void AiAssistantDock::showEvent(QShowEvent *event) {
	QWidget::showEvent(event);
	refreshIfScaleChanged();
}

void AiAssistantDock::refreshIfScaleChanged() {
	const auto curScale = style::Scale();
	if (curScale == _lastScale) {
		return;
	}
	applyDesignStyles();
	rebuildTelemetryStrip();
	rebuildApprovals();
	rebuildChatStream();
	rebuildContextChipRow();
	rebuildPolicyList();
}

bool AiAssistantDock::eventFilter(QObject *watched, QEvent *event) {
	if (_contextScroll && watched == _contextScroll->viewport() && event->type() == QEvent::Wheel) {
		auto *we = static_cast<QWheelEvent*>(event);
		if (auto *hsb = _contextScroll->horizontalScrollBar()) {
			const auto delta = (we->angleDelta().x() != 0)
				? we->angleDelta().x()
				: we->angleDelta().y();
			if (delta != 0) {
				hsb->setValue(hsb->value() - delta / 2);
				return true;
			}
		}
	}
	if (watched == _composerEdit) {
		if (event->type() == QEvent::FocusIn) {
			_composerFocused = true;
			applyDesignStyles();
		} else if (event->type() == QEvent::FocusOut) {
			_composerFocused = false;
			applyDesignStyles();
		} else if (event->type() == QEvent::KeyPress) {
			auto *ke = static_cast<QKeyEvent*>(event);
			if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
				&& !(ke->modifiers() & Qt::ShiftModifier)) {
				submitPrompt();
				return true;
			}
		}
	}
	return QWidget::eventFilter(watched, event);
}

void AiAssistantDock::setActiveTab(int index) {
	_activeTab = std::clamp(index, 0, 1);
	if (_stack) {
		_stack->setCurrentIndex(_activeTab);
	}
	applyDesignStyles();
}

AiAssistantDock::ActiveChatInfo AiAssistantDock::effectivePinnedChat() const {
	if (_chatPinDismissed) {
		return {};
	}
	if (!_pinnedChatId.isEmpty()) {
		return { _pinnedChatId, _pinnedChatTitle };
	}
	if (_chatInfoProvider) {
		return _chatInfoProvider();
	}
	return {};
}

bool AiAssistantDock::isScrollNearBottom() const {
	if (!_chatScroll || !_chatScroll->verticalScrollBar()) return true;
	const auto *sb = _chatScroll->verticalScrollBar();
	return (sb->maximum() - sb->value()) <= ScalePx(48);
}

void AiAssistantDock::applyScrollValue(int value) {
	if (!_chatScroll || !_chatScroll->verticalScrollBar()) return;
	auto *sb = _chatScroll->verticalScrollBar();
	_programmaticScroll = true;
	sb->setValue(std::clamp(value, sb->minimum(), sb->maximum()));
	_programmaticScroll = false;
}

void AiAssistantDock::pinScrollToBottom() {
	_stickToBottom = true;
	_pendingScrollRestore = -1;
	_hasUnseenStreamOutput = false;
	if (_chatScroll && _chatScroll->verticalScrollBar()) {
		applyScrollValue(_chatScroll->verticalScrollBar()->maximum());
	}
	updateJumpToBottomPill();
	scrollToBottom();
}

void AiAssistantDock::scrollToBottom() {
	QTimer::singleShot(0, this, [this] {
		if (!_stickToBottom || _rebuildingStream) return;
		if (_chatScroll && _chatScroll->verticalScrollBar()) {
			applyScrollValue(_chatScroll->verticalScrollBar()->maximum());
		}
		updateJumpToBottomPill();
	});
}

void AiAssistantDock::updateContextScrollHeight() {
	if (!_contextScroll) return;
	int maxH = ScalePx(28);
	for (auto *btn : {
			_pinnedChatChip, _quotedChip, _quickDigestBtn,
			_quickUnreadBtn, _quickMentionsBtn, _quickSaveMediaBtn, _loopsChip }) {
		if (btn && btn->isVisible()) {
			btn->ensurePolished();
			maxH = std::max(maxH, btn->sizeHint().height());
		}
	}
	_contextScroll->setFixedHeight(maxH + ScalePx(4));
}

void AiAssistantDock::positionJumpToBottomPill() {
	if (!_jumpBottomPill || !_chatScroll || !_chatScroll->viewport()) return;
	_jumpBottomPill->adjustSize();
	const auto vp = _chatScroll->viewport()->rect();
	const auto x = std::max(ScalePx(8), (vp.width() - _jumpBottomPill->width()) / 2);
	const auto y = std::max(ScalePx(8), vp.height() - _jumpBottomPill->height() - ScalePx(10));
	_jumpBottomPill->move(x, y);
}

void AiAssistantDock::updateJumpToBottomPill() {
	if (!_jumpBottomPill) return;
	const auto show = _hasUnseenStreamOutput && !_stickToBottom && !isScrollNearBottom();
	_jumpBottomPill->setVisible(show);
	if (show) {
		positionJumpToBottomPill();
		_jumpBottomPill->raise();
	}
}

void AiAssistantDock::handleAssistantDelta(
		const QString &threadId,
		const QString &messageId,
		const QString &fullText) {
	if (threadId != Mcp::Runtime::Instance().activeThreadId()) {
		return;
	}
	if (_streamingLabel && _streamingMessageId == messageId) {
		_streamingLabel->setText(fullText.isEmpty() ? QStringLiteral("Thinking…") : fullText);
		if (_stickToBottom) {
			if (_chatScroll && _chatScroll->verticalScrollBar()) {
				applyScrollValue(_chatScroll->verticalScrollBar()->maximum());
			}
		} else {
			_hasUnseenStreamOutput = true;
			updateJumpToBottomPill();
		}
		return;
	}
	const auto shouldStick = _stickToBottom;
	rebuildChatStream();
	if (!shouldStick) {
		_hasUnseenStreamOutput = true;
		updateJumpToBottomPill();
	}
}

void AiAssistantDock::submitPrompt(
		const QString &overridePrompt,
		bool draftReplyMode,
		bool summarizeFromQuoted) {
	const auto prompt = overridePrompt.isEmpty()
		? (_composerEdit ? _composerEdit->toPlainText().trimmed() : QString())
		: overridePrompt.trimmed();
	if (prompt.isEmpty()) return;

	if (prompt == QStringLiteral("/permissions") || prompt == QStringLiteral("/policy")) {
		if (_composerEdit && overridePrompt.isEmpty()) _composerEdit->clear();
		setActiveTab(1);
		return;
	}
	if (_composerEdit && overridePrompt.isEmpty()) {
		_composerEdit->clear();
	}

	const auto pinned = effectivePinnedChat();
	Mcp::AskRequest req;
	req.prompt = prompt;
	req.pinnedChatId = pinned.chatId;
	req.pinnedChatTitle = pinned.chatTitle;
	if (_quotedContext.messageId > 0) {
		req.quotedMessageId = _quotedContext.messageId;
		req.quotedMessageText = _quotedContext.text;
		req.quotedMediaType = _quotedContext.mediaType;
	}
	req.draftReplyMode = draftReplyMode;
	req.summarizeFromQuoted = summarizeFromQuoted;

	_quotedContext = {};
	rebuildContextChipRow();
	pinScrollToBottom();
	Mcp::Runtime::Instance().askAssistant(req);
	pinScrollToBottom();
}

void AiAssistantDock::showThreadDropdown() {
	if (_threadPopover && _threadPopover->isVisible()) {
		_threadPopover->close();
		return;
	}
	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	auto *pop = new QFrame(this, Qt::Popup | Qt::FramelessWindowHint);
	pop->setAttribute(Qt::WA_DeleteOnClose, true);
	pop->setStyleSheet(QStringLiteral(
		"QFrame { background: %1; border: %2px solid %3; border-radius: %4px; }")
		.arg(FormatHexColor(d.surfaces.bg2))
		.arg(d.borders.widthPx)
		.arg(FormatHexColor(d.borders.def))
		.arg(ScalePx(10)));

	auto *layout = new QVBoxLayout(pop);
	layout->setContentsMargins(m.padSm, m.padSm, m.padSm, m.padSm);
	layout->setSpacing(ScalePx(3));

	auto threads = Mcp::Runtime::Instance().threads();
	const auto activeId = Mcp::Runtime::Instance().activeThreadId();
	std::stable_sort(threads.begin(), threads.end(), [](const auto &a, const auto &b) {
		if (a.pinned != b.pinned) return a.pinned > b.pinned;
		return a.updatedAtMs > b.updatedAtMs;
	});

	for (const auto &th : threads) {
		const auto isActive = (th.threadId == activeId);
		auto *row = new QWidget(pop);
		row->setStyleSheet(QStringLiteral(
			"QWidget { background: %1; border-radius: %2px; }"
			"QWidget:hover { background: %3; }")
			.arg(isActive ? FormatHexColor(d.surfaces.bg3) : QStringLiteral("transparent"))
			.arg(ScalePx(7))
			.arg(FormatHexColor(d.surfaces.bg3)));
		auto *rl = new QHBoxLayout(row);
		rl->setContentsMargins(ScalePx(8), ScalePx(5), m.padSm, ScalePx(5));
		rl->setSpacing(m.padSm);

		auto *selectBtn = new QPushButton(row);
		selectBtn->setFlat(true);
		selectBtn->setCursor(Qt::PointingHandCursor);
		const auto prefix = th.pinned
			? QStringLiteral("📌 ")
			: (isActive ? QStringLiteral("● ") : QStringLiteral("  "));
		selectBtn->setText(prefix + ElideText(th.title.isEmpty() ? QStringLiteral("General") : th.title, 20));
		selectBtn->setStyleSheet(QStringLiteral(
			"QPushButton { text-align: left; border: none; background: transparent; color: %1; font-family: '%2', 'Maple Mono', monospace; font-size: %3px; font-weight: %4; padding: 0; }")
			.arg(isActive ? FormatHexColor(d.text.primary) : FormatHexColor(d.text.secondary))
			.arg(m.fontFamily)
			.arg(m.codePx)
			.arg(isActive ? QStringLiteral("600") : QStringLiteral("400")));

		auto *tokLbl = new QLabel(
			isActive
				? QStringLiteral("(%1 · active)").arg(FormatTokenCount(th.contextTokens))
				: QStringLiteral("(%1)").arg(FormatTokenCount(th.contextTokens)),
			row);
		tokLbl->setStyleSheet(QStringLiteral(
			"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
			.arg(isActive ? FormatHexColor(d.accent.resolved) : FormatHexColor(d.text.muted))
			.arg(m.fontFamily)
			.arg(m.microPx));

		const auto miniCss = QStringLiteral(
			"QPushButton { border: none; background: transparent; color: %1; font-family: '%2', 'Maple Mono', monospace; font-size: %3px; padding: %4px %5px; border-radius: %6px; }"
			"QPushButton:hover { color: %7; background: %8; }")
			.arg(FormatHexColor(d.text.muted))
			.arg(m.fontFamily)
			.arg(m.metaPx)
			.arg(ScalePx(1))
			.arg(m.padXs)
			.arg(ScalePx(4))
			.arg(FormatHexColor(d.text.primary))
			.arg(FormatHexColor(d.surfaces.bg2));

		auto *clearBtn = new QPushButton(QStringLiteral("Clear"), row);
		clearBtn->setCursor(Qt::PointingHandCursor);
		clearBtn->setToolTip(QStringLiteral("Clear all messages and reset OMP session for this thread (/clear)"));
		clearBtn->setStyleSheet(QStringLiteral(
			"QPushButton { border: 1px solid %1; background: transparent; color: %2; font-family: '%3', 'Maple Mono', monospace; font-size: %4px; padding: %5px %6px; border-radius: %7px; }"
			"QPushButton:hover { color: %8; border-color: %9; background: %10; }")
			.arg(FormatHexColor(d.borders.def))
			.arg(FormatHexColor(d.text.secondary))
			.arg(m.fontFamily)
			.arg(m.microPx)
			.arg(ScalePx(1))
			.arg(ScalePx(6))
			.arg(ScalePx(4))
			.arg(FormatHexColor(d.semantics.err))
			.arg(RgbaCss(d.semantics.err, 0.45))
			.arg(RgbaCss(d.semantics.err, 0.10)));

		auto *pinBtn = new QPushButton(th.pinned ? QStringLiteral("★") : QStringLiteral("☆"), row);
		pinBtn->setCursor(Qt::PointingHandCursor);
		pinBtn->setToolTip(th.pinned ? QStringLiteral("Unpin thread") : QStringLiteral("Pin thread"));
		pinBtn->setStyleSheet(miniCss);

		auto *renBtn = new QPushButton(QStringLiteral("✎"), row);
		renBtn->setCursor(Qt::PointingHandCursor);
		renBtn->setToolTip(QStringLiteral("Rename thread"));
		renBtn->setStyleSheet(miniCss);

		const auto tid = th.threadId;
		const auto curTitle = th.title;
		connect(selectBtn, &QPushButton::clicked, pop, [pop, tid] {
			Mcp::Runtime::Instance().selectThread(tid);
			pop->close();
		});
		connect(clearBtn, &QPushButton::clicked, pop, [this, pop, tid] {
			pinScrollToBottom();
			(void)Mcp::Runtime::Instance().clearThread(tid);
			pop->close();
		});
		connect(pinBtn, &QPushButton::clicked, pop, [this, pop, tid] {
			Mcp::Runtime::Instance().togglePinThread(tid);
			pop->close();
			showThreadDropdown();
		});
		connect(renBtn, &QPushButton::clicked, pop, [this, pop, tid, curTitle] {
			pop->close();
			bool ok = false;
			const auto next = QInputDialog::getText(
				this,
				QStringLiteral("Rename AI Thread"),
				QStringLiteral("Thread title:"),
				QLineEdit::Normal,
				curTitle,
				&ok).trimmed();
			if (ok && !next.isEmpty()) {
				Mcp::Runtime::Instance().renameThread(tid, next);
			}
		});

		rl->addWidget(selectBtn, 1);
		rl->addWidget(tokLbl);
		rl->addWidget(clearBtn);
		rl->addWidget(pinBtn);
		rl->addWidget(renBtn);

		if (threads.size() > 1) {
			auto *delBtn = new QPushButton(QStringLiteral("×"), row);
			delBtn->setCursor(Qt::PointingHandCursor);
			delBtn->setToolTip(QStringLiteral("Delete thread"));
			delBtn->setStyleSheet(miniCss);
			connect(delBtn, &QPushButton::clicked, pop, [this, pop, tid] {
				Mcp::Runtime::Instance().deleteThread(tid);
				pop->close();
				showThreadDropdown();
			});
			rl->addWidget(delBtn);
		}
		layout->addWidget(row);
	}

	pop->setFixedWidth(std::max(ScalePx(300), std::min(width() - ScalePx(12), ScalePx(348))));
	pop->adjustSize();
	const auto globalPos = _threadPickerBtn->mapToGlobal(QPoint(0, _threadPickerBtn->height() + ScalePx(4)));
	pop->move(globalPos);
	pop->show();
	_threadPopover = pop;
}

void AiAssistantDock::showModelMenu() {
	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	auto &rt = Mcp::Runtime::Instance();
	const auto th = rt.activeThread();
	const auto models = rt.availableModels();

	QMenu menu(this);
	menu.setStyleSheet(QStringLiteral(
		"QMenu { background: %1; color: %2; border: %3px solid %4; border-radius: %5px; padding: %6px; font-family: '%7', 'Maple Mono', monospace; font-size: %8px; }"
		"QMenu::item { padding: %9px %10px; border-radius: %11px; }"
		"QMenu::item:selected { background: %12; color: %13; }")
		.arg(FormatHexColor(d.surfaces.bg2))
		.arg(FormatHexColor(d.text.primary))
		.arg(d.borders.widthPx)
		.arg(FormatHexColor(d.borders.def))
		.arg(m.controlRadius)
		.arg(m.padXs)
		.arg(m.fontFamily)
		.arg(m.metaPx)
		.arg(ScalePx(5))
		.arg(m.padLg)
		.arg(ScalePx(5))
		.arg(FormatHexColor(d.surfaces.bg3))
		.arg(FormatHexColor(d.accent.resolved)));

	for (const auto &m : models) {
		const auto efforts = m.thinkingLevels.isEmpty()
			? QStringList{ m.defaultThinking.isEmpty() ? QStringLiteral("low") : m.defaultThinking }
			: m.thinkingLevels;
		for (const auto &effort : efforts) {
			const auto active = (th.modelProvider == m.provider
				&& th.modelId == m.modelId
				&& th.thinkingLevel == effort);
			const auto label = QStringLiteral("%1%2 · %3")
				.arg(active ? QStringLiteral("✓ ") : QStringLiteral("   "), m.displayName, effort);
			auto *act = menu.addAction(label);
			connect(act, &QAction::triggered, this, [tid = th.threadId, p = m.provider, id = m.modelId, effort] {
				Mcp::Runtime::Instance().setThreadModel(tid, p, id, effort);
			});
		}
	}
	menu.exec(_modelBtn->mapToGlobal(QPoint(0, _modelBtn->height() + 4)));
}

void AiAssistantDock::showLoopsMenu() {
	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	const auto loops = Mcp::Runtime::Instance().activeLoops();
	if (loops.empty()) return;

	QMenu menu(this);
	menu.setStyleSheet(QStringLiteral(
		"QMenu { background: %1; color: %2; border: %3px solid %4; border-radius: %5px; padding: %6px; font-family: '%7', 'Maple Mono', monospace; font-size: %8px; }"
		"QMenu::item { padding: %9px %10px; border-radius: %11px; }"
		"QMenu::item:selected { background: %12; color: %13; }")
		.arg(FormatHexColor(d.surfaces.bg2))
		.arg(FormatHexColor(d.text.primary))
		.arg(d.borders.widthPx)
		.arg(FormatHexColor(d.borders.def))
		.arg(m.controlRadius)
		.arg(m.padXs)
		.arg(m.fontFamily)
		.arg(m.metaPx)
		.arg(ScalePx(5))
		.arg(m.padMd)
		.arg(ScalePx(5))
		.arg(FormatHexColor(d.surfaces.bg3))
		.arg(FormatHexColor(d.semantics.err)));

	for (const auto &lp : loops) {
		const auto mins = std::max(1, lp.intervalSecs / 60);
		auto *act = menu.addAction(QStringLiteral("✕ Stop every %1m · %2")
			.arg(mins).arg(ElideText(lp.prompt, 34)));
		connect(act, &QAction::triggered, this, [id = lp.id] {
			Mcp::Runtime::Instance().removeLoop(id);
		});
	}
	menu.exec(_loopsChip->mapToGlobal(QPoint(0, -menu.sizeHint().height() - 4)));
}

void AiAssistantDock::applyDesignStyles() {
	_lastScale = style::Scale();
	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	const auto bg0 = FormatHexColor(d.surfaces.bg0);
	const auto bg1 = FormatHexColor(d.surfaces.bg1);
	const auto bg2 = FormatHexColor(d.surfaces.bg2);
	const auto bg3 = FormatHexColor(d.surfaces.bg3);
	const auto bSubtle = FormatHexColor(d.borders.subtle);
	const auto bDef = FormatHexColor(d.borders.def);
	const auto tPrimary = FormatHexColor(d.text.primary);
	const auto tSecondary = FormatHexColor(d.text.secondary);
	const auto tMuted = FormatHexColor(d.text.muted);
	const auto accent = FormatHexColor(d.accent.resolved);
	const auto dockFont = m.fontFamily;
	const auto bw = d.borders.widthPx;

	// Apply Telegram Interface Scale-aware chrome dimensions.
	_header->setFixedHeight(m.headerH);
	_threadPickerBtn->setMaximumWidth(m.threadPickerMaxW);
	_newThreadBtn->setFixedSize(m.newBtn, m.newBtn);
	_closeBtn->setFixedSize(m.iconBtn, m.iconBtn);
	_contextTrack->setFixedHeight(ScalePx(3));
	_composerEdit->setFixedHeight(m.composerH);
	_sendStopBtn->setFixedSize(m.sendBtn, m.sendBtn);
	_accentSwatch->setFixedSize(m.swatch, m.swatch);

	_header->setStyleSheet(QStringLiteral(
		"background: %1; border-bottom: %2px solid %3;")
		.arg(bg1).arg(bw).arg(bSubtle));

	_threadPickerBtn->setStyleSheet(QStringLiteral(
		"QPushButton {"
		" background: %1;"
		" color: %2;"
		" border: %3px solid %4;"
		" border-radius: %5px;"
		" font-family: '%6', 'Maple Mono', monospace;"
		" font-size: %7px;"
		" font-weight: 600;"
		" padding: %8px %9px;"
		" text-align: left;"
		"}"
		"QPushButton:hover { background: %10; border-color: %11; }")
		.arg(bg2).arg(tPrimary).arg(bw).arg(bDef).arg(m.controlRadius).arg(dockFont)
		.arg(m.codePx).arg(m.padXs).arg(ScalePx(8)).arg(bg3).arg(accent));

	_newThreadBtn->setStyleSheet(QStringLiteral(
		"QPushButton {"
		" background: transparent;"
		" color: %1;"
		" border: none;"
		" border-radius: %2px;"
		" font-family: '%3', 'Maple Mono', monospace;"
		" font-size: %4px;"
		" font-weight: 500;"
		"}"
		"QPushButton:hover { color: %5; background: %6; }")
		.arg(tSecondary).arg(m.chipRadius).arg(dockFont).arg(m.basePx).arg(tPrimary).arg(bg3));

	const auto makeTabStyle = [&](bool active) {
		return QStringLiteral(
			"QPushButton {"
			" background: transparent;"
			" color: %1;"
			" border: none;"
			" border-bottom: %2px solid %3;"
			" font-family: '%4', 'Maple Mono', monospace;"
			" font-size: %5px;"
			" font-weight: %6;"
			" padding: %7px %8px;"
			"}"
			"QPushButton:hover { color: %9; }")
			.arg(active ? tPrimary : tSecondary)
			.arg(ScalePx(2))
			.arg(active ? accent : QStringLiteral("transparent"))
			.arg(dockFont)
			.arg(m.metaPx)
			.arg(active ? QStringLiteral("600") : QStringLiteral("500"))
			.arg(ScalePx(4))
			.arg(ScalePx(5))
			.arg(tPrimary);
	};
	_assistantTabBtn->setStyleSheet(makeTabStyle(_activeTab == 0));
	_policyTabBtn->setStyleSheet(makeTabStyle(_activeTab == 1));

	_telemetryStrip->setStyleSheet(QStringLiteral(
		"background: %1; border-bottom: %2px solid %3;")
		.arg(bg1).arg(bw).arg(bSubtle));
	_contextLabel->setStyleSheet(QStringLiteral(
		"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
		.arg(tSecondary, dockFont).arg(m.microPx));
	_contextTrack->setStyleSheet(QStringLiteral(
		"background: %1; border: none; border-radius: 1px;").arg(bSubtle));

	const auto stripBtnCss = QStringLiteral(
		"QPushButton {"
		" background: %1;"
		" color: %2;"
		" border: %3px solid %4;"
		" border-radius: %5px;"
		" font-family: '%6', 'Maple Mono', monospace;"
		" font-size: %7px;"
		" padding: %8px %9px;"
		" text-align: left;"
		"}"
		"QPushButton:hover { background: %10; color: %11; border-color: %12; }"
		"QPushButton:disabled { color: %13; }")
		.arg(bg2).arg(tSecondary).arg(bw).arg(bDef).arg(m.chipRadius).arg(dockFont)
		.arg(m.microPx).arg(ScalePx(3)).arg(ScalePx(7))
		.arg(bg3).arg(tPrimary).arg(accent).arg(tMuted);
	_compactBtn->setStyleSheet(stripBtnCss);
	_modelBtn->setStyleSheet(stripBtnCss);

	const auto scrollBarCss = QStringLiteral(
		"QScrollArea { background: %1; border: none; }"
		"QScrollBar:vertical { background: transparent; width: %2px; margin: 0; }"
		"QScrollBar::handle:vertical { background: %3; border-radius: %4px; min-height: %5px; }"
		"QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }")
		.arg(bg0).arg(ScalePx(6)).arg(RgbaCss(d.semantics.neutral, 0.30)).arg(ScalePx(3)).arg(ScalePx(24));
	_chatScroll->setStyleSheet(scrollBarCss);
	_chatContainer->setStyleSheet(QStringLiteral("background: %1;").arg(bg0));
	_jumpBottomPill->setStyleSheet(ChipStyleSheet(d, d.accent.resolved, 0.16, 0.50));

	_policyScroll->setStyleSheet(QStringLiteral(
		"QScrollArea { background: %1; border: %2px solid %3; border-radius: %4px; }"
		"QScrollBar:vertical { background: transparent; width: %5px; }"
		"QScrollBar::handle:vertical { background: %6; border-radius: %7px; }"
		"QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }")
		.arg(bg2).arg(bw).arg(bSubtle).arg(m.cardRadius).arg(ScalePx(6))
		.arg(RgbaCss(d.semantics.neutral, 0.30)).arg(ScalePx(3)));
	_policyContainer->setStyleSheet(QStringLiteral("background: %1;").arg(bg2));

	_designBar->setStyleSheet(QStringLiteral(
		"background: %1; border: %2px solid %3; border-radius: %4px;")
		.arg(bg2).arg(bw).arg(bDef).arg(m.controlRadius));
	_designBarLabel->setStyleSheet(QStringLiteral(
		"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
		.arg(tSecondary, dockFont).arg(m.metaPx));
	_designUndoBtn->setStyleSheet(ChipStyleSheet(d, d.accent.resolved, d.accent.washAlpha, 0.45));

	if (_contextScroll) {
		_contextScroll->setStyleSheet(QStringLiteral(
			"QScrollArea { background: transparent; border: none; }"));
		_contextScroll->viewport()->setStyleSheet(QStringLiteral("background: transparent;"));
	}
	if (_contextRowWidget) {
		_contextRowWidget->setStyleSheet(QStringLiteral("background: transparent;"));
	}
	_pinnedChatChip->setStyleSheet(ChipStyleSheet(d, d.accent.resolved, d.accent.washAlpha, 0.45));
	_quotedChip->setStyleSheet(ChipStyleSheet(d, d.semantics.ask, 0.10, 0.45));
	_loopsChip->setStyleSheet(ChipStyleSheet(d, d.semantics.ok, 0.10, 0.40));
	const auto quickCss = QStringLiteral(
		"QPushButton {"
		" background: %1;"
		" color: %2;"
		" border: %3px solid %4;"
		" border-radius: %5px;"
		" font-family: '%6', 'Maple Mono', monospace;"
		" font-size: %7px;"
		" padding: %8px %9px;"
		" text-align: left;"
		"}"
		"QPushButton:hover { background: %10; color: %11; border-color: %12; }")
		.arg(bg2).arg(tSecondary).arg(bw).arg(bDef).arg(m.chipRadius).arg(dockFont)
		.arg(m.microPx).arg(ScalePx(3)).arg(ScalePx(8))
		.arg(bg3).arg(tPrimary).arg(accent);
	for (auto *btn : { _quickDigestBtn, _quickUnreadBtn, _quickMentionsBtn, _quickSaveMediaBtn }) {
		btn->setStyleSheet(quickCss);
	}
	updateContextScrollHeight();

	// Softened 45% accent blend when focused (matching UnifiedComposer).
	const auto composerBorder = _composerFocused
		? FormatHexColor(BlendColors(d.borders.def, d.accent.resolved, 0.45))
		: bDef;
	_composerFrame->setStyleSheet(QStringLiteral(
		"background: %1; border: %2px solid %3; border-radius: %4px;")
		.arg(FormatHexColor(d.composerBg()))
		.arg(bw)
		.arg(composerBorder)
		.arg(m.cardRadius));
	_composerEdit->setStyleSheet(QStringLiteral(
		"QPlainTextEdit {"
		" background: transparent;"
		" color: %1;"
		" border: none;"
		" font-family: '%2', 'Maple Mono', monospace;"
		" font-size: %3px;"
		" selection-background-color: %4;"
		"}")
		.arg(tPrimary, dockFont).arg(m.basePx).arg(RgbaCss(d.accent.resolved, 0.28)));

	_guardCard->setStyleSheet(QStringLiteral(
		"background: %1; border: %2px solid %3; border-radius: %4px;")
		.arg(bg2).arg(bw).arg(bSubtle).arg(m.cardRadius));
	_guardTitle->setStyleSheet(QStringLiteral(
		"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px; font-weight: 600;")
		.arg(tPrimary, dockFont).arg(m.metaPx));
	_guardResetBtn->setStyleSheet(ChipStyleSheet(d, d.semantics.neutral, 0.08, 0.30));
	_socketInfoLabel->setStyleSheet(QStringLiteral(
		"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
		.arg(tMuted, dockFont).arg(m.microPx));

	_accentCard->setStyleSheet(QStringLiteral(
		"background: %1; border: %2px solid %3; border-radius: %4px;")
		.arg(bg2).arg(bw).arg(bSubtle).arg(m.cardRadius));
	_accentSwatch->setStyleSheet(QStringLiteral(
		"background: %1; border: 1px solid %2; border-radius: %3px;")
		.arg(accent, bDef).arg(ScalePx(8)));
	_accentTitle->setStyleSheet(QStringLiteral(
		"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px; font-weight: 600;")
		.arg(tPrimary, dockFont).arg(m.codePx));
	_accentHexLabel->setStyleSheet(QStringLiteral(
		"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
		.arg(accent, dockFont).arg(m.microPx));
	_accentHexLabel->setText(QStringLiteral("%1 · %2").arg(accent, d.accent.mode));
	_reloadDesignBtn->setStyleSheet(stripBtnCss);

	update();
}

void AiAssistantDock::rebuildHeaderState() {
	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	const auto &rt = Mcp::Runtime::Instance();
	const auto th = rt.activeThread();
	const auto title = th.title.isEmpty() ? QStringLiteral("General") : th.title;
	QFont f(m.fontFamily);
	f.setPixelSize(m.codePx);
	f.setWeight(QFont::DemiBold);
	const QFontMetrics fm(f);
	const auto avail = std::max(ScalePx(60), m.threadPickerMaxW - ScalePx(34));
	_threadPickerBtn->setText(QStringLiteral("▾ %1").arg(fm.elidedText(title.simplified(), Qt::ElideRight, avail)));
	_threadPickerBtn->setToolTip(QStringLiteral("Thread: %1 (click to switch, clear, pin, rename)").arg(title));
	const auto pending = rt.pendingApprovals().size();
	_assistantTabBtn->setText(pending > 0
		? QStringLiteral("Assistant (%1)").arg(pending)
		: QStringLiteral("Assistant"));
}

void AiAssistantDock::rebuildTelemetryStrip() {
	const auto d = ActiveDesign();
	const auto &rt = Mcp::Runtime::Instance();
	const auto th = rt.activeThread();
	const auto window = std::max<qint64>(1, th.contextWindow > 0 ? th.contextWindow : 1000000);
	const auto ratio = std::clamp(double(th.contextTokens) / double(window), 0.0, 1.0);
	const auto pct = qRound(ratio * 100.0);

	_contextLabel->setText(QStringLiteral("%1% · %2/%3")
		.arg(pct)
		.arg(FormatTokenCount(th.contextTokens))
		.arg(FormatTokenCount(window)));

	QColor barColor = d.accent.resolved;
	if (ratio >= 0.90) {
		barColor = d.semantics.err;
	} else if (ratio >= 0.75) {
		barColor = d.semantics.ask;
	}
	const auto trackW = std::max(40, _contextTrack->width());
	const auto fillW = (th.contextTokens > 0)
		? std::max(3, qRound(trackW * ratio))
		: 0;
	_contextFill->setGeometry(0, 0, fillW, _contextTrack->height());
	_contextFill->setStyleSheet(QStringLiteral("background: %1; border: none; border-radius: 1px;")
		.arg(FormatHexColor(barColor)));

	const auto compacting = rt.isCompacting();
	_compactBtn->setEnabled(!compacting && !rt.isAssistantBusy());
	_compactBtn->setText(compacting ? QStringLiteral("…") : QStringLiteral("Compact"));

	const auto modelLabel = th.modelName.isEmpty() ? th.modelId : th.modelName;
	const auto effort = th.thinkingLevel.isEmpty() ? QStringLiteral("low") : th.thinkingLevel;
	const auto suffix = QStringLiteral(" · %1 ▾").arg(effort);
	const auto shortModel = CompactModelName(modelLabel);

	const auto m = ComputeDockMetrics(d);
	QFont btnFont(m.fontFamily);
	btnFont.setPixelSize(m.microPx);
	const QFontMetrics fm(btnFont);
	const auto stripW = std::max(ScalePx(320), width());
	const auto compactW = std::max(ScalePx(62), _compactBtn->sizeHint().width());
	const auto minMeterW = ScalePx(92);
	const auto hPadding = ScalePx(18);
	const auto maxModelBtnW = std::max(
		ScalePx(110),
		stripW - minMeterW - compactW - ScalePx(44));
	const auto suffixW = fm.horizontalAdvance(suffix);
	const auto availNameW = std::max(ScalePx(48), maxModelBtnW - suffixW - hPadding);
	const auto elidedModel = fm.elidedText(shortModel, Qt::ElideRight, availNameW);
	_modelBtn->setText(elidedModel + suffix);
	_modelBtn->setToolTip(QStringLiteral("%1 · %2 (click to switch)").arg(modelLabel, effort));
	_modelBtn->adjustSize();
}

void AiAssistantDock::rebuildContextChipRow() {
	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	QFont chipFont(m.fontFamily);
	chipFont.setPixelSize(m.metaPx);
	chipFont.setWeight(QFont::DemiBold);
	const QFontMetrics fm(chipFont);

	const auto pinned = effectivePinnedChat();
	const auto hasPin = !pinned.chatId.isEmpty() && !pinned.chatTitle.isEmpty();
	_pinnedChatChip->setVisible(hasPin);
	if (hasPin) {
		const auto elidedTitle = fm.elidedText(pinned.chatTitle.simplified(), Qt::ElideRight, ScalePx(130));
		_pinnedChatChip->setText(QStringLiteral("📌 %1 ×").arg(elidedTitle));
		_pinnedChatChip->setToolTip(QStringLiteral("Pinned chat: %1 (click to remove for this turn)").arg(pinned.chatTitle));
	}

	const auto hasQuote = (_quotedContext.messageId > 0);
	_quotedChip->setVisible(hasQuote);
	if (hasQuote) {
		_quotedChip->setText(QStringLiteral("❝ #%1 ×").arg(_quotedContext.messageId));
	}

	const auto loops = Mcp::Runtime::Instance().activeLoops();
	_loopsChip->setVisible(!loops.empty());
	if (!loops.empty()) {
		_loopsChip->setText(QStringLiteral("/loop · %1").arg(loops.size()));
	}

	// Horizontal QScrollArea keeps every quick chip full-width and unclipped at any font size.
	_quickMentionsBtn->setVisible(true);
	_quickSaveMediaBtn->setVisible(true);
	updateContextScrollHeight();
}

void AiAssistantDock::rebuildApprovals() {
	ClearLayout(_approvalsLayout);
	const auto approvals = Mcp::Runtime::Instance().pendingApprovals();
	_approvalsSection->setVisible(!approvals.empty());
	if (approvals.empty()) return;

	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	for (const auto &ticket : approvals) {
		auto *card = new DecisionCardWidget(_approvalsSection);
		auto *cardLayout = new QVBoxLayout(card);
		cardLayout->setContentsMargins(ScalePx(14), m.padMd, m.padLg, m.padMd);
		cardLayout->setSpacing(m.padSm);

		auto *topRow = new QHBoxLayout();
		topRow->setContentsMargins(0, 0, 0, 0);
		topRow->setSpacing(m.padSm);
		auto *srcLabel = new QLabel(
			ticket.source.isEmpty() ? ticket.action : ticket.source,
			card);
		srcLabel->setStyleSheet(QStringLiteral(
			"color: %1; background: transparent; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px; font-weight: 600;")
			.arg(FormatHexColor(d.text.primary), m.fontFamily).arg(m.codePx));
		auto *askChip = new QLabel(
			ticket.escalatedByInjectionGuard ? QStringLiteral("ASK · GUARD") : QStringLiteral("ASK"),
			card);
		askChip->setStyleSheet(ChipStyleSheet(d, d.semantics.ask, 0.08, 0.40));
		topRow->addWidget(srcLabel, 1);
		topRow->addWidget(askChip);
		cardLayout->addLayout(topRow);

		const auto bodyText = ticket.chatTitle.isEmpty()
			? ticket.preview
			: QStringLiteral("%1 — %2").arg(ticket.chatTitle, ticket.preview);
		auto *preview = new QLabel(bodyText, card);
		preview->setWordWrap(true);
		preview->setTextInteractionFlags(Qt::TextSelectableByMouse);
		preview->setStyleSheet(QStringLiteral(
			"color: %1; background: transparent; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
			.arg(FormatHexColor(d.text.secondary), m.fontFamily).arg(m.codePx));
		cardLayout->addWidget(preview);

		// Editable draft text box (toggled by Edit button)
		const bool hasTextPayload = ticket.payload.contains(QStringLiteral("text"));
		const bool hasPatchPayload = ticket.payload.contains(QStringLiteral("patch"));
		const bool editable = hasTextPayload || hasPatchPayload;

		QPlainTextEdit *editor = nullptr;
		if (editable) {
			editor = new QPlainTextEdit(card);
			editor->setVisible(false);
			editor->setFixedHeight(ScalePx(76));
			editor->setPlainText(hasTextPayload
				? ticket.payload.value(QStringLiteral("text")).toString()
				: QString::fromUtf8(QJsonDocument(ticket.payload.value(QStringLiteral("patch")).toObject())
					.toJson(QJsonDocument::Indented)));
			editor->setStyleSheet(QStringLiteral(
				"QPlainTextEdit { background: %1; color: %2; border: 1px solid %3; border-radius: %4px; padding: %5px; font-family: '%6', 'Maple Mono', monospace; font-size: %7px; }")
				.arg(FormatHexColor(d.surfaces.bg0))
				.arg(FormatHexColor(d.text.primary))
				.arg(FormatHexColor(d.borders.def))
				.arg(m.chipRadius)
				.arg(m.padSm)
				.arg(m.fontFamily)
				.arg(m.codePx));
			cardLayout->addWidget(editor);
		}

		auto *btnRow = new QHBoxLayout();
		btnRow->setContentsMargins(0, ScalePx(2), 0, 0);
		btnRow->setSpacing(m.padSm);

		const auto outlineCss = QStringLiteral(
			"QPushButton { background: transparent; color: %1; border: %2px solid %3; border-radius: %4px; font-family: '%5', 'Maple Mono', monospace; font-size: %6px; font-weight: 600; padding: %7px %8px; }"
			"QPushButton:hover { color: %9; border-color: %10; background: %11; }");

		auto *rejectBtn = new QPushButton(QStringLiteral("Reject"), card);
		rejectBtn->setCursor(Qt::PointingHandCursor);
		rejectBtn->setStyleSheet(outlineCss
			.arg(FormatHexColor(d.text.secondary))
			.arg(d.borders.widthPx)
			.arg(FormatHexColor(d.borders.def))
			.arg(m.controlRadius)
			.arg(m.fontFamily)
			.arg(m.metaPx)
			.arg(m.padXs)
			.arg(m.padMd)
			.arg(FormatHexColor(d.semantics.err))
			.arg(RgbaCss(d.semantics.err, 0.45))
			.arg(RgbaCss(d.semantics.err, 0.10)));

		QPushButton *editBtn = nullptr;
		if (editable && editor) {
			editBtn = new QPushButton(QStringLiteral("Edit"), card);
			editBtn->setCursor(Qt::PointingHandCursor);
			editBtn->setStyleSheet(outlineCss
				.arg(FormatHexColor(d.text.secondary))
				.arg(d.borders.widthPx)
				.arg(FormatHexColor(d.borders.def))
				.arg(m.controlRadius)
				.arg(m.fontFamily)
				.arg(m.metaPx)
				.arg(m.padXs)
				.arg(m.padMd)
				.arg(FormatHexColor(d.text.primary))
				.arg(FormatHexColor(d.accent.resolved))
				.arg(RgbaCss(d.accent.resolved, 0.10)));
			connect(editBtn, &QPushButton::clicked, card, [editor, editBtn] {
				const auto open = !editor->isVisible();
				editor->setVisible(open);
				editBtn->setText(open ? QStringLiteral("Done") : QStringLiteral("Edit"));
				if (open) editor->setFocus();
			});
		}

		auto *approveBtn = new QPushButton(QStringLiteral("Approve"), card);
		approveBtn->setCursor(Qt::PointingHandCursor);
		approveBtn->setStyleSheet(QStringLiteral(
			"QPushButton { background: %1; color: %2; border: %3px solid %4; border-radius: %5px; font-family: '%6', 'Maple Mono', monospace; font-size: %7px; font-weight: 600; padding: %8px %9px; }"
			"QPushButton:hover { background: %10; }")
			.arg(RgbaCss(d.semantics.ok, 0.12))
			.arg(FormatHexColor(d.semantics.ok))
			.arg(d.borders.widthPx)
			.arg(RgbaCss(d.semantics.ok, 0.45))
			.arg(m.controlRadius)
			.arg(m.fontFamily)
			.arg(m.metaPx)
			.arg(m.padXs)
			.arg(m.padLg)
			.arg(RgbaCss(d.semantics.ok, 0.22)));

		const auto approvalId = ticket.approvalId;
		const auto origPayload = ticket.payload;
		connect(rejectBtn, &QPushButton::clicked, this, [approvalId] {
			(void)Mcp::Runtime::Instance().decideApproval(approvalId, false, QStringLiteral("desktop_ui"));
		});
		connect(approveBtn, &QPushButton::clicked, this, [approvalId, origPayload, editor, hasTextPayload, hasPatchPayload] {
			QJsonObject edited;
			if (editor && editor->isVisible()) {
				edited = origPayload;
				if (hasTextPayload) {
					edited.insert(QStringLiteral("text"), editor->toPlainText());
				} else if (hasPatchPayload) {
					const auto doc = QJsonDocument::fromJson(editor->toPlainText().toUtf8());
					if (doc.isObject()) {
						edited.insert(QStringLiteral("patch"), doc.object());
					}
				}
			}
			(void)Mcp::Runtime::Instance().decideApproval(approvalId, true, QStringLiteral("desktop_ui"), edited);
		});

		btnRow->addStretch(1);
		btnRow->addWidget(rejectBtn);
		if (editBtn) btnRow->addWidget(editBtn);
		btnRow->addWidget(approveBtn);
		cardLayout->addLayout(btnRow);

		_approvalsLayout->addWidget(card);
	}
}

void AiAssistantDock::rebuildDesignUndoBar() {
	const auto &rt = Mcp::Runtime::Instance();
	const auto depth = UndoStackDepth();
	const auto diff = rt.lastDesignDiff();
	const auto rev = rt.lastDesignRevision();
	const auto show = (depth > 0) || !diff.isEmpty();
	_designBar->setVisible(show);
	if (!show) return;
	_designBarLabel->setText(FormatDiffSummary(diff, rev));
	_designUndoBtn->setEnabled(depth > 0);
}

void AiAssistantDock::rebuildChatStream() {
	auto *sb = _chatScroll ? _chatScroll->verticalScrollBar() : nullptr;
	const auto prevVal = sb ? sb->value() : 0;
	const auto shouldStick = _stickToBottom || isScrollNearBottom();

	_rebuildingStream = true;
	_streamingLabel = nullptr;
	_streamingMessageId.clear();
	ClearLayout(_chatLayout);

	const auto d = ActiveDesign();
	const auto m = ComputeDockMetrics(d);
	const auto &rt = Mcp::Runtime::Instance();
	const auto activeThreadId = rt.activeThreadId();
	_lastRenderedThreadId = activeThreadId;
	const auto history = rt.assistantHistory();

	if (history.empty()) {
		auto *emptyCard = new QWidget(_chatContainer);
		emptyCard->setStyleSheet(QStringLiteral(
			"background: %1; border: %2px solid %3; border-radius: %4px;")
			.arg(FormatHexColor(d.surfaces.bg2))
			.arg(d.borders.widthPx)
			.arg(FormatHexColor(d.borders.subtle))
			.arg(m.cardRadius));
		auto *ecLayout = new QVBoxLayout(emptyCard);
		ecLayout->setContentsMargins(ScalePx(14), m.padLg, ScalePx(14), m.padLg);
		ecLayout->setSpacing(m.padSm);
		auto *h = new QLabel(QStringLiteral("Local AI Assistant · Obsidian Stealth"), emptyCard);
		h->setWordWrap(true);
		h->setStyleSheet(QStringLiteral(
			"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px; font-weight: 600;")
			.arg(FormatHexColor(d.text.primary), m.fontFamily).arg(m.basePx));
		auto *sub = new QLabel(
			QStringLiteral("Multi-thread local assistant with live Telegram MCP tools. Right-click any message to ask, draft, or summarize — or use /compact, /design, /loop."),
			emptyCard);
		sub->setWordWrap(true);
		sub->setStyleSheet(QStringLiteral(
			"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
			.arg(FormatHexColor(d.text.secondary), m.fontFamily).arg(m.codePx));
		ecLayout->addWidget(h);
		ecLayout->addWidget(sub);
		_chatLayout->addWidget(emptyCard);
	}

	// Find last assistant message index for Retry button
	int lastAssistantIdx = -1;
	for (int i = int(history.size()) - 1; i >= 0; --i) {
		if (history[i].role == QStringLiteral("assistant")) {
			lastAssistantIdx = i;
			break;
		}
	}

	const auto actionBtnCss = QStringLiteral(
		"QPushButton { background: transparent; color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px; padding: %4px %5px; }"
		"QPushButton:hover { color: %6; }")
		.arg(FormatHexColor(d.text.muted), m.fontFamily)
		.arg(m.metaPx).arg(ScalePx(1)).arg(m.padXs)
		.arg(FormatHexColor(d.accent.resolved));

	for (int idx = 0; idx < int(history.size()); ++idx) {
		const auto &msg = history[idx];

		// Centered compaction divider: ── Compacted 92K → 18K ──
		if (msg.status == QStringLiteral("compacted")) {
			auto *divWrap = new QWidget(_chatContainer);
			auto *dl = new QHBoxLayout(divWrap);
			dl->setContentsMargins(m.padXs, m.padXs, m.padXs, m.padXs);
			dl->setSpacing(ScalePx(8));
			auto *leftLine = new QFrame(divWrap);
			leftLine->setFrameShape(QFrame::HLine);
			leftLine->setStyleSheet(QStringLiteral("background: %1; max-height: 1px; border: none;").arg(FormatHexColor(d.borders.subtle)));
			auto *rightLine = new QFrame(divWrap);
			rightLine->setFrameShape(QFrame::HLine);
			rightLine->setStyleSheet(QStringLiteral("background: %1; max-height: 1px; border: none;").arg(FormatHexColor(d.borders.subtle)));
			auto *lbl = new QLabel(msg.text.isEmpty() ? QStringLiteral("Compacted") : msg.text, divWrap);
			lbl->setStyleSheet(QStringLiteral(
				"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
				.arg(FormatHexColor(d.text.muted), m.fontFamily).arg(m.microPx));
			dl->addWidget(leftLine, 1);
			dl->addWidget(lbl);
			dl->addWidget(rightLine, 1);
			_chatLayout->addWidget(divWrap);
			continue;
		}

		const auto isUser = (msg.role == QStringLiteral("user"));
		const auto isStreaming = (msg.status == QStringLiteral("streaming") || msg.status == QStringLiteral("running"));
		auto *rowWrap = new QWidget(_chatContainer);
		auto *rowLayout = new QVBoxLayout(rowWrap);
		rowLayout->setContentsMargins(isUser ? ScalePx(28) : 0, 0, isUser ? 0 : ScalePx(6), 0);
		rowLayout->setSpacing(ScalePx(5));

		if (!msg.toolTraces.empty()) {
			rowLayout->addWidget(new RichToolTraceWidget(msg.toolTraces, d, rowWrap));
		}

		auto *bubble = new QWidget(rowWrap);
		const auto bg = isUser ? FormatHexColor(d.surfaces.bg3) : FormatHexColor(d.surfaces.bg2);
		const auto border = isUser ? FormatHexColor(d.borders.def) : FormatHexColor(d.borders.subtle);
		bubble->setStyleSheet(QStringLiteral(
			"background: %1; border: %2px solid %3; border-radius: %4px;")
			.arg(bg).arg(d.borders.widthPx).arg(border).arg(m.cardRadius));
		auto *bLayout = new QVBoxLayout(bubble);
		bLayout->setContentsMargins(m.padLg, ScalePx(9), m.padLg, ScalePx(8));
		bLayout->setSpacing(m.padSm);

		if (isStreaming) {
			auto *streamLbl = new QLabel(
				msg.text.isEmpty() ? QStringLiteral("Thinking…") : msg.text,
				bubble);
			streamLbl->setWordWrap(true);
			streamLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
			streamLbl->setStyleSheet(QStringLiteral(
				"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
				.arg(FormatHexColor(d.text.primary), m.fontFamily).arg(m.basePx));
			bLayout->addWidget(streamLbl);
			_streamingLabel = streamLbl;
			_streamingMessageId = msg.id;
		} else if (isUser) {
			auto *uLbl = new QLabel(msg.text, bubble);
			uLbl->setWordWrap(true);
			uLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
			uLbl->setStyleSheet(QStringLiteral(
				"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
				.arg(FormatHexColor(d.text.primary), m.fontFamily).arg(m.basePx));
			bLayout->addWidget(uLbl);
		} else {
			// Full Markdown rendering with dedicated #0A0B0D fenced code blocks + clickable citations.
			const auto segments = SplitMarkdownSegments(msg.text);
			for (const auto &seg : segments) {
				if (seg.isCode) {
					auto *codeBox = new QWidget(bubble);
					codeBox->setStyleSheet(QStringLiteral(
						"background: %1; border: %2px solid %3; border-radius: %4px;")
						.arg(FormatHexColor(d.surfaces.bg0))
						.arg(d.borders.widthPx)
						.arg(FormatHexColor(d.borders.subtle))
						.arg(m.controlRadius));
					auto *cl = new QVBoxLayout(codeBox);
					cl->setContentsMargins(m.padMd, m.padSm, ScalePx(8), ScalePx(8));
					cl->setSpacing(m.padXs);

					auto *codeHdr = new QHBoxLayout();
					codeHdr->setContentsMargins(0, 0, 0, 0);
					auto *langLbl = new QLabel(
						seg.language.isEmpty() ? QStringLiteral("code") : seg.language,
						codeBox);
					langLbl->setStyleSheet(QStringLiteral(
						"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
						.arg(FormatHexColor(d.text.muted), m.fontFamily).arg(m.microPx));
					auto *copyCodeBtn = new QPushButton(QStringLiteral("Copy"), codeBox);
					copyCodeBtn->setCursor(Qt::PointingHandCursor);
					copyCodeBtn->setStyleSheet(QStringLiteral(
						"QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: %4px; font-family: '%5', 'Maple Mono', monospace; font-size: %6px; padding: %7px %8px; }"
						"QPushButton:hover { color: %9; border-color: %10; }")
						.arg(FormatHexColor(d.surfaces.bg2))
						.arg(FormatHexColor(d.text.secondary))
						.arg(FormatHexColor(d.borders.def))
						.arg(ScalePx(5))
						.arg(m.fontFamily)
						.arg(m.microPx)
						.arg(ScalePx(1))
						.arg(ScalePx(7))
						.arg(FormatHexColor(d.text.primary))
						.arg(FormatHexColor(d.accent.resolved)));
					const auto rawCode = seg.content;
					connect(copyCodeBtn, &QPushButton::clicked, copyCodeBtn, [copyCodeBtn, rawCode] {
						if (auto *cb = QGuiApplication::clipboard()) {
							cb->setText(rawCode);
						}
						copyCodeBtn->setText(QStringLiteral("Copied"));
						QTimer::singleShot(1200, copyCodeBtn, [copyCodeBtn] {
							copyCodeBtn->setText(QStringLiteral("Copy"));
						});
					});
					codeHdr->addWidget(langLbl);
					codeHdr->addStretch(1);
					codeHdr->addWidget(copyCodeBtn);
					cl->addLayout(codeHdr);

					auto *codeLbl = new QLabel(seg.content, codeBox);
					codeLbl->setWordWrap(true);
					codeLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
					codeLbl->setStyleSheet(QStringLiteral(
						"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
						.arg(FormatHexColor(d.text.primary), m.fontFamily).arg(m.codePx));
					cl->addWidget(codeLbl);
					bLayout->addWidget(codeBox);
				} else {
					auto *prose = new QLabel(bubble);
					prose->setWordWrap(true);
					prose->setTextFormat(Qt::RichText);
					prose->setTextInteractionFlags(Qt::TextBrowserInteraction);
					prose->setOpenExternalLinks(false);
					prose->setText(ProseMarkdownToHtml(seg.content, d));
					prose->setStyleSheet(QStringLiteral(
						"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
						.arg(msg.status == QStringLiteral("error")
							? FormatHexColor(d.semantics.err)
							: FormatHexColor(d.text.primary))
						.arg(m.fontFamily)
						.arg(m.basePx));
					connect(prose, &QLabel::linkActivated, this, [this](const QString &href) {
						if (href.startsWith(QStringLiteral("tgcite://"))) {
							const auto rest = href.mid(9);
							const auto slash = rest.lastIndexOf(QLatin1Char('/'));
							if (slash > 0) {
								const auto title = QUrl::fromPercentEncoding(rest.left(slash).toUtf8());
								const auto mid = rest.mid(slash + 1).toLongLong();
								if (_jumpToMessageHandler && mid > 0) {
									_jumpToMessageHandler(title, mid);
								}
							}
						} else if (href.startsWith(QStringLiteral("http://"))
							|| href.startsWith(QStringLiteral("https://"))) {
							QDesktopServices::openUrl(QUrl(href));
						}
					});
					bLayout->addWidget(prose);
				}
			}
		}

		// Footer row: actions (Copy · Insert into chat · Fork · Retry) + monospace timestamp
		auto *footer = new QHBoxLayout();
		footer->setContentsMargins(0, 2, 0, 0);
		footer->setSpacing(4);

		if (!isUser && !isStreaming && !msg.text.isEmpty()) {
			const auto rawText = msg.text;
			auto *copyBtn = new QPushButton(QStringLiteral("Copy"), bubble);
			copyBtn->setCursor(Qt::PointingHandCursor);
			copyBtn->setStyleSheet(actionBtnCss);
			connect(copyBtn, &QPushButton::clicked, copyBtn, [copyBtn, rawText] {
				if (auto *cb = QGuiApplication::clipboard()) cb->setText(rawText);
				copyBtn->setText(QStringLiteral("Copied"));
				QTimer::singleShot(1000, copyBtn, [copyBtn] { copyBtn->setText(QStringLiteral("Copy")); });
			});
			footer->addWidget(copyBtn);

			if (_insertIntoChatHandler) {
				auto *insBtn = new QPushButton(QStringLiteral("Insert into chat"), bubble);
				insBtn->setCursor(Qt::PointingHandCursor);
				insBtn->setStyleSheet(actionBtnCss);
				connect(insBtn, &QPushButton::clicked, this, [this, rawText] {
					if (_insertIntoChatHandler) _insertIntoChatHandler(rawText);
				});
				footer->addWidget(insBtn);
			}

			auto *forkBtn = new QPushButton(QStringLiteral("Fork"), bubble);
			forkBtn->setCursor(Qt::PointingHandCursor);
			forkBtn->setStyleSheet(actionBtnCss);
			connect(forkBtn, &QPushButton::clicked, this, [activeThreadId, mid = msg.id] {
				(void)Mcp::Runtime::Instance().forkThreadFromMessage(activeThreadId, mid);
			});
			footer->addWidget(forkBtn);

			if (idx == lastAssistantIdx) {
				auto *retryBtn = new QPushButton(QStringLiteral("Retry"), bubble);
				retryBtn->setCursor(Qt::PointingHandCursor);
				retryBtn->setStyleSheet(actionBtnCss);
				connect(retryBtn, &QPushButton::clicked, this, [this] {
					pinScrollToBottom();
					Mcp::Runtime::Instance().retryLastMessage();
				});
				footer->addWidget(retryBtn);
			}
		}

		footer->addStretch(1);
		const auto ts = msg.timestampMs > 0
			? QDateTime::fromMSecsSinceEpoch(msg.timestampMs).toString(QStringLiteral("HH:mm"))
			: QString();
		auto metaStr = ts;
		if (isStreaming) {
			metaStr = metaStr.isEmpty() ? QStringLiteral("STREAMING") : (metaStr + QStringLiteral(" · LIVE"));
		} else if (msg.status == QStringLiteral("error")) {
			metaStr = metaStr.isEmpty() ? QStringLiteral("ERROR") : (metaStr + QStringLiteral(" · ERROR"));
		}
		if (!metaStr.isEmpty()) {
			auto *metaLbl = new QLabel(metaStr, bubble);
			metaLbl->setStyleSheet(QStringLiteral(
				"color: %1; border: none; background: transparent; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
				.arg(FormatHexColor(d.text.muted), m.fontFamily).arg(m.microPx));
			footer->addWidget(metaLbl);
		}
		bLayout->addLayout(footer);

		rowLayout->addWidget(bubble);
		_chatLayout->addWidget(rowWrap);
	}

	_chatLayout->addStretch(1);
	_rebuildingStream = false;

	if (shouldStick) {
		pinScrollToBottom();
	} else {
		_stickToBottom = false;
		_pendingScrollRestore = prevVal;
		if (sb) {
			applyScrollValue(std::min(prevVal, sb->maximum()));
		}
		updateJumpToBottomPill();
	}
}

void AiAssistantDock::rebuildPolicyList() {
	const auto d = ActiveDesign();
	const auto &rt = Mcp::Runtime::Instance();

	const auto guard = rt.injectionGuardState();
	if (guard.tainted) {
		_guardChip->setText(QStringLiteral("TAINTED"));
		_guardChip->setStyleSheet(ChipStyleSheet(d, d.semantics.ask, 0.08, 0.40));
		_guardResetBtn->setVisible(true);
	} else {
		_guardChip->setText(guard.enabled ? QStringLiteral("ON") : QStringLiteral("OFF"));
		_guardChip->setStyleSheet(ChipStyleSheet(
			d,
			guard.enabled ? d.semantics.ok : d.semantics.neutral,
			0.08,
			guard.enabled ? 0.40 : 0.30));
		_guardResetBtn->setVisible(false);
	}

	const auto sockState = rt.isSocketListening() ? QStringLiteral("LIVE") : QStringLiteral("OFFLINE");
	const auto sockErr = rt.lastSocketError();
	_socketInfoLabel->setText(sockErr.isEmpty()
		? QStringLiteral("socket [%1] %2").arg(sockState, rt.socketPath())
		: QStringLiteral("socket [%1] %2 (%3)").arg(sockState, rt.socketPath(), sockErr));

	ClearLayout(_policyLayout);
	const auto m = ComputeDockMetrics(d);
	const auto rules = rt.policyRules();
	for (const auto &rule : rules) {
		auto *row = new QWidget(_policyContainer);
		row->setMinimumHeight(m.policyRowMinH);
		row->setStyleSheet(QStringLiteral(
			"background: transparent; border-bottom: %1px solid %2;")
			.arg(d.borders.widthPx)
			.arg(FormatHexColor(d.borders.subtle)));
		auto *rowLayout = new QHBoxLayout(row);
		rowLayout->setContentsMargins(m.padLg, m.padSm, m.padLg, m.padSm);
		rowLayout->setSpacing(ScalePx(8));

		auto *textCol = new QVBoxLayout();
		textCol->setContentsMargins(0, 0, 0, 0);
		textCol->setSpacing(ScalePx(1));
		auto *lbl = new QLabel(rule.label, row);
		lbl->setStyleSheet(QStringLiteral(
			"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
			.arg(FormatHexColor(d.text.primary), m.fontFamily).arg(m.codePx));
		auto *act = new QLabel(rule.action, row);
		act->setStyleSheet(QStringLiteral(
			"color: %1; border: none; font-family: '%2', 'Maple Mono', monospace; font-size: %3px;")
			.arg(FormatHexColor(d.text.muted), m.fontFamily).arg(m.microPx));
		textCol->addWidget(lbl);
		textCol->addWidget(act);

		const auto effective = rule.effectiveTier;
		QColor chipColor = d.semantics.ask;
		QString chipText = Mcp::PolicyTierToString(effective);
		if (effective == Mcp::PolicyTier::Allow) {
			chipColor = d.semantics.ok;
		} else if (effective == Mcp::PolicyTier::Never) {
			chipColor = d.semantics.err;
		}
		if (rule.locked) {
			chipText = QStringLiteral("LOCK · %1").arg(chipText);
		}

		auto *chipBtn = new QPushButton(chipText, row);
		chipBtn->setStyleSheet(ChipStyleSheet(d, chipColor, 0.08, 0.40));
		if (rule.locked) {
			chipBtn->setEnabled(false);
			chipBtn->setToolTip(QStringLiteral("Hardcoded NEVER security invariant"));
		} else {
			chipBtn->setCursor(Qt::PointingHandCursor);
			chipBtn->setToolTip(QStringLiteral("Click to toggle ALLOW ↔ ASK"));
			const auto action = rule.action;
			const auto nextTier = (rule.configuredTier == Mcp::PolicyTier::Allow)
				? Mcp::PolicyTier::Ask
				: Mcp::PolicyTier::Allow;
			connect(chipBtn, &QPushButton::clicked, this, [action, nextTier] {
				(void)Mcp::Runtime::Instance().setRuleTier(action, nextTier);
			});
		}

		rowLayout->addLayout(textCol, 1);
		rowLayout->addWidget(chipBtn);
		_policyLayout->addWidget(row);
	}
	_policyLayout->addStretch(1);
}

void AiAssistantDock::updateComposerButton() {
	const auto busy = Mcp::Runtime::Instance().isAssistantBusy();
	if (auto *btn = dynamic_cast<BareGlyphButton*>(_sendStopBtn)) {
		btn->setGlyph(busy ? Frame02::Glyph::Stop : Frame02::Glyph::Send);
		btn->setToolTip(busy ? QStringLiteral("Stop") : QStringLiteral("Send (Enter)"));
	}
}

} // namespace Ayu::Obsidian
