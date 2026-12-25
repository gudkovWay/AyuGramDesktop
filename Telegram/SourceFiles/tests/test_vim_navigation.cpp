#include "ayu/ui/vim_navigation.h"

#include <QApplication>
#include <QDialog>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextEdit>
#include <QTabBar>

#include <algorithm>
#include <iostream>

namespace {
int Failures = 0;
int Checks = 0;
void Check(bool condition, const char *name) {
	++Checks;
	if (!condition) {
		++Failures;
		std::cerr << "FAILED: " << name << '\n';
	}
}
void Key(QWidget *target, int key, quint32 scan, const QString &text = {},
		Qt::KeyboardModifiers modifiers = Qt::NoModifier, bool repeat = false,
		QEvent::Type type = QEvent::KeyPress) {
	auto event = QKeyEvent(type, key, modifiers, scan, 0, 0, text, repeat);
	QApplication::sendEvent(target, &event);
}
}

bool CheckVimNavigation() {
	using Ayu::VimNavigation;
	auto root = QWidget();
	root.resize(640, 420);
	auto dialogs = QListWidget(&root);
	dialogs.setGeometry(0, 0, 180, 300);
	dialogs.setAttribute(Qt::WA_InputMethodEnabled); // Telegram redirects container IME to search.
	for (auto i = 0; i != 10; ++i) dialogs.addItem(QString::number(i));
	dialogs.setCurrentRow(0);
	auto topics = QListWidget(&dialogs);
	topics.setGeometry(dialogs.rect());
	topics.setAttribute(Qt::WA_InputMethodEnabled);
	topics.addItems({ QStringLiteral("General"), QStringLiteral("Development"), QStringLiteral("Design") });
	topics.setCurrentRow(0);
	topics.hide();
	QListWidget *currentDialogs = &dialogs;
	auto history = QScrollArea(&root);
	history.setGeometry(190, 0, 440, 300);
	auto content = new QWidget();
	content->resize(400, 1800);
	history.setWidget(content);
	history.setFocusPolicy(Qt::StrongFocus);
	history.hide();
	QObject::connect(&dialogs, &QListWidget::itemActivated, &root, [&](QListWidgetItem *item) {
		if (item->text() == QStringLiteral("9")) {
			topics.show();
			currentDialogs = &topics;
			topics.setFocus();
		} else {
			history.setAccessibleName(QStringLiteral("Chat ") + item->text());
			history.show();
			history.setFocus();
		}
	});
	QObject::connect(&topics, &QListWidget::itemActivated, &root, [&](QListWidgetItem *item) {
		history.setAccessibleName(QStringLiteral("Topic ") + item->text());
		history.show();
		history.setFocus();
	});
	auto composer = QLineEdit(&root);
	composer.setGeometry(190, 310, 440, 40);
	composer.setText(QStringLiteral("saved draft"));
	auto search = QLineEdit(&root);
	search.setGeometry(0, 355, 180, 35);
	auto blocked = false;
	auto hasSelection = false;
	auto yankCount = 0;
	QWidget *composeTarget = &composer;
	auto folders = QTabBar(&root);
	folders.setGeometry(0, 395, 630, 25);
	folders.addTab(QStringLiteral("All"));
	folders.addTab(QStringLiteral("Work"));
	folders.addTab(QStringLiteral("Personal"));
	auto vim = VimNavigation(&root, [&] {
		return VimNavigation::Targets{
			.dialogs = currentDialogs,
			.defaultDialogs = topics.isVisible() ? &topics : &dialogs,
			.history = history.isVisible() ? &history : nullptr,
			.composer = composeTarget,
			.moveDialogs = [&](int direction) {
				currentDialogs->setCurrentRow(std::clamp(
					currentDialogs->currentRow() + direction, 0, currentDialogs->count() - 1));
			},
			.moveHistory = [&](int direction) {
				history.verticalScrollBar()->setValue(history.verticalScrollBar()->value() + direction * 40);
			},
			.enterDialogs = [&] { Key(currentDialogs, Qt::Key_Return, 36); },
			.back = [&] {
				if (history.isVisible()) {
					history.hide();
				} else if (topics.isVisible()) {
					topics.hide();
					currentDialogs = &dialogs;
				}
				currentDialogs->setFocus();
			},
			.jumpHistory = [&](bool toEnd) {
				history.verticalScrollBar()->setValue(
					toEnd ? history.verticalScrollBar()->maximum() : 0);
			},
			.nextDialogs = [&] {
				folders.setCurrentIndex(Ayu::NextVimFolderIndex(
					folders.currentIndex(), folders.count()));
				currentDialogs->setFocus();
			},
			.yankSelection = [&] { ++yankCount; },
			.hasSelection = hasSelection,
			.preferDialogs = topics.isVisible() && !history.isVisible(),
			.blocked = blocked,
		};
	});
	root.show();
	root.activateWindow();
	QApplication::processEvents();
	vim.setEnabled(true);
	dialogs.setFocus();
	QApplication::processEvents();
	Key(&dialogs, Qt::Key_J, 44, QStringLiteral("j"));
	Check(dialogs.currentRow() == 1, "Normal j moves a focused list instead of typing into search");
	Key(&dialogs, 0x041e, 44, QString::fromUtf8("о"));
	Check(dialogs.currentRow() == 2, "Russian layout retains the same physical j navigation");
	Key(&dialogs, 0x041b, 45, QString::fromUtf8("л"));
	Check(dialogs.currentRow() == 1, "physical Russian k moves backward");
	Key(&dialogs, Qt::Key_J, 44, QStringLiteral("j"));
	Key(&dialogs, Qt::Key_J, 44, QStringLiteral("j"), Qt::NoModifier, true);
	Check(dialogs.currentRow() == 3, "holding a movement key repeats within its original focus owner");
	Key(&dialogs, Qt::Key_J, 44, {}, Qt::NoModifier, false, QEvent::KeyRelease);
	Key(&dialogs, Qt::Key_J, 44, QStringLiteral("j"), Qt::NoModifier, true);
	Check(dialogs.currentRow() == 3, "released movement cannot resume from a stale auto-repeat");
	Key(&dialogs, Qt::Key_L, 46, QStringLiteral("l"));
	Check(history.isVisible() && history.hasFocus()
		&& history.accessibleName() == QStringLiteral("Chat 3"),
		"l opens the selected chat rather than focusing an unrelated history");
	Key(&history, Qt::Key_J, 44, QStringLiteral("j"), Qt::NoModifier, true);
	Check(history.verticalScrollBar()->value() == 0, "focus transfer cancels held movement before it can scroll another region");
	Key(&history, Qt::Key_J, 44, QStringLiteral("j"));
	Check(history.verticalScrollBar()->value() == 40, "focused history j scrolls the actual history viewport");
	Key(&history, Qt::Key_G, 42, QStringLiteral("G"), Qt::ShiftModifier);
	Check(history.verticalScrollBar()->value() == history.verticalScrollBar()->maximum()
		&& history.hasFocus() && vim.normalMode(),
		"Shift G reaches the last message without entering Insert or moving focus");
	Key(&history, Qt::Key_G, 42, QStringLiteral("g"));
	Check(history.verticalScrollBar()->value() == 0 && history.hasFocus(),
		"single g reaches the first message without a second key");
	Key(&history, 0x041f, 42, QString::fromUtf8("П"), Qt::ShiftModifier);
	Check(history.verticalScrollBar()->value() == history.verticalScrollBar()->maximum(),
		"Russian physical Shift G reaches the same last-message boundary");
	Key(&history, 0x041f, 42, QString::fromUtf8("п"));
	Check(history.verticalScrollBar()->value() == 0,
		"Russian physical g reaches the same first-message boundary");
	history.verticalScrollBar()->setValue(40);
	Key(&history, Qt::Key_G, 42, {}, Qt::ControlModifier);
	Check(history.verticalScrollBar()->value() == 40,
		"Ctrl G is not reinterpreted as a message-boundary command");
	Key(&history, Qt::Key_G, 42, {}, Qt::ShiftModifier | Qt::ControlModifier);
	Check(history.verticalScrollBar()->value() == 40,
		"Ctrl Shift G does not claim the native modified shortcut");
	Key(&history, Qt::Key_G, 42, {}, Qt::NoModifier, true);
	Check(history.verticalScrollBar()->value() == 40,
		"held g does not repeatedly request a history boundary");
	Key(&history, Qt::Key_Tab, 23);
	Check(folders.currentIndex() == 1 && dialogs.hasFocus() && vim.normalMode(),
		"Tab from history activates the next folder and restores list navigation focus");
	folders.setCurrentIndex(0);
	Key(&dialogs, Qt::Key_L, 46, QStringLiteral("l"));
	Key(&history, Qt::Key_I, 31, QStringLiteral("i"));
	Check(composer.hasFocus() && !vim.normalMode(), "i enters Insert and gives the composer sole keyboard ownership");
	Key(&composer, Qt::Key_J, 44, QStringLiteral("j"));
	Check(composer.text() == QStringLiteral("saved draftj"), "Insert j remains native text rather than navigation");
	Key(&composer, Qt::Key_Escape, 9);
	Check(vim.normalMode() && history.hasFocus()
		&& composer.text() == QStringLiteral("saved draftj"), "Escape restores navigation without clearing or submitting a draft");
	Key(&history, Qt::Key_Backspace, 22);
	Check(!history.isVisible() && dialogs.hasFocus() && dialogs.currentRow() == 3,
		"Normal Backspace exits the chat and restores the parent selection like h");
	Key(&dialogs, Qt::Key_L, 46, QStringLiteral("l"));
	Key(&history, Qt::Key_H, 43, QStringLiteral("h"));
	Check(!history.isVisible() && dialogs.hasFocus() && dialogs.currentRow() == 3,
		"h closes the chat and restores the selected parent row");
	Key(&dialogs, Qt::Key_H, 43, QStringLiteral("h"), Qt::NoModifier, true);
	Check(dialogs.hasFocus() && dialogs.currentRow() == 3,
		"held back cannot escape another level");
	dialogs.setCurrentRow(9);
	Key(&dialogs, 0x0414, 46, QString::fromUtf8("д"));
	Check(topics.isVisible() && topics.hasFocus() && !history.isVisible() && vim.normalMode(),
		"physical l enters a forum's topic list in Normal mode");
	Key(&topics, Qt::Key_J, 44, QStringLiteral("j"));
	Check(topics.currentRow() == 1 && dialogs.currentRow() == 9,
		"j moves the IME-enabled child topic list without moving the parent chat list");
	Key(&topics, Qt::Key_L, 46, QStringLiteral("l"));
	Check(history.isVisible() && history.accessibleName() == QStringLiteral("Topic Development"),
		"l opens the selected topic rather than a parent-list chat");
	Key(&history, Qt::Key_L, 46, QStringLiteral("l"), Qt::NoModifier, true);
	Check(history.accessibleName() == QStringLiteral("Topic Development"),
		"held enter cannot reopen or cross a leaf history");
	Key(&history, Qt::Key_H, 43, QStringLiteral("h"));
	Check(!history.isVisible() && topics.hasFocus() && topics.currentRow() == 1,
		"topic back restores the same topic selection");
	Key(&topics, Qt::Key_Backspace, 22, {}, Qt::NoModifier, true);
	Check(topics.isVisible() && topics.hasFocus(),
		"held Backspace cannot escape another hierarchy level");
	Check(vim.focusHistory() && topics.hasFocus(),
		"focus restoration keeps the topic list instead of an unrelated history");
	currentDialogs = &dialogs;
	dialogs.setFocus();
	Check(vim.focusHistory() && topics.hasFocus(),
		"opening a child forum restores its topic-list focus even while the parent still owns focus");
	currentDialogs = &topics;
	Key(&topics, Qt::Key_H, 43, QStringLiteral("h"));
	Check(!topics.isVisible() && dialogs.hasFocus() && dialogs.currentRow() == 9,
		"second back leaves the forum without changing the selected parent chat");
	dialogs.setCurrentRow(3);
	Key(&dialogs, Qt::Key_Tab, 23);
	Check(folders.currentIndex() == 1 && dialogs.hasFocus() && vim.normalMode(),
		"Normal Tab selects the next chat folder and keeps navigation in its list");
	Key(&dialogs, Qt::Key_Tab, 23);
	Check(folders.currentIndex() == 2, "second Tab selects the next folder");
	Key(&dialogs, Qt::Key_Tab, 23);
	Check(folders.currentIndex() == 0 && dialogs.hasFocus(),
		"Tab wraps from the last folder to the first instead of moving to a text field");
	Key(&dialogs, Qt::Key_Tab, 23, {}, Qt::NoModifier, true);
	Check(folders.currentIndex() == 0, "held Tab cannot cycle multiple folders");
	folders.removeTab(2);
	folders.removeTab(1);
	Key(&dialogs, Qt::Key_Tab, 23);
	Check(folders.currentIndex() == 0 && dialogs.hasFocus(),
		"a single folder keeps Normal focus instead of native Tab traversal");
	folders.addTab(QStringLiteral("Work"));
	folders.addTab(QStringLiteral("Personal"));
	Check(Ayu::NextVimFolderIndex(0, 0) == -1,
		"an empty folder list has no activation target");
	Check(Ayu::NextVimFolderIndex(3, 3) == 0,
		"a removed active folder recovers to the first available folder");
	Key(&dialogs, Qt::Key_Tab, 23, {}, Qt::ControlModifier);
	Check(folders.currentIndex() == 0, "Ctrl Tab remains a native modified shortcut");
	dialogs.setFocus();
	composer.setFocus();
	composer.setText(QStringLiteral("draft"));
	Key(&composer, Qt::Key_G, 42, QStringLiteral("g"));
	Key(&composer, Qt::Key_G, 42, QStringLiteral("G"), Qt::ShiftModifier);
	Key(&composer, Qt::Key_Backspace, 22);
	Check(composer.text() == QStringLiteral("draftg") && !vim.normalMode(),
		"Insert g and G type normally and Backspace deletes only native draft text");
	Key(&composer, Qt::Key_Tab, 23);
	Check(folders.currentIndex() == 0,
		"Insert Tab never activates a chat-folder command");
	composer.setFocus();
	Key(&composer, Qt::Key_Escape, 9);
	dialogs.setFocus();
	for (const auto modifier : {Qt::ControlModifier, Qt::AltModifier, Qt::MetaModifier, Qt::ShiftModifier}) {
		Key(&dialogs, Qt::Key_J, 44, {}, modifier);
		Check(dialogs.currentRow() == 3, "modified keys do not become bare Vim movements");
	}
	search.setFocus();
	Key(&search, Qt::Key_J, 44, QStringLiteral("j"));
	Key(&search, 0x041b, 45, QString::fromUtf8("л"));
	Check(search.text() == QString::fromUtf8("jл"), "native search keeps Latin and Russian text while Vim is enabled");
	Check(dialogs.currentRow() == 3, "search typing never moves the chat selection");

	composer.setFocus();
	auto preedit = QInputMethodEvent(QString::fromUtf8("あ"), {});
	QApplication::sendEvent(&composer, &preedit);
	Key(&composer, Qt::Key_Escape, 9);
	Check(!vim.normalMode() && composer.hasFocus(), "IME owns Escape while a preedit composition is active");
	auto committed = QInputMethodEvent();
	QApplication::sendEvent(&composer, &committed);
	Key(&composer, Qt::Key_Escape, 9);
	Check(vim.normalMode(), "after IME completion Escape can return to navigation");

	dialogs.setFocus();
	blocked = true;
	Key(&dialogs, Qt::Key_J, 44, QStringLiteral("j"));
	Check(dialogs.currentRow() == 3, "application modal/layer guard takes precedence over Vim");
	blocked = false;
	auto modal = QDialog(&root);
	auto modalInput = QLineEdit(&modal);
	modal.setModal(true);
	modal.show();
	modalInput.setFocus();
	QApplication::processEvents();
	Key(&modalInput, Qt::Key_J, 44, QStringLiteral("j"));
	Check(modalInput.text() == QStringLiteral("j") && dialogs.currentRow() == 3,
		"an actual modal dialog retains text entry and isolates navigation");
	modal.hide();
	root.activateWindow();
	dialogs.setFocus();
	QApplication::processEvents();
	auto popup = QMenu(&root);
	popup.addAction(QStringLiteral("Action"));
	popup.popup(root.mapToGlobal(QPoint(20, 20)));
	QApplication::processEvents();
	Key(&popup, Qt::Key_Escape, 9);
	QApplication::processEvents();
	Check(!popup.isVisible(), "native popup Escape closes the popup rather than changing Vim mode");

	auto other = QWidget();
	auto otherInput = QLineEdit(&other);
	other.show();
	other.activateWindow();
	otherInput.setFocus();
	QApplication::processEvents();
	Key(&otherInput, Qt::Key_J, 44, QStringLiteral("j"));
	Check(otherInput.text() == QStringLiteral("j") && dialogs.currentRow() == 3,
		"another window cannot trigger this client's Vim controller");
	other.hide();
	root.activateWindow();
	dialogs.setFocus();
	QApplication::processEvents();
	vim.setEnabled(false);
	Key(&dialogs, Qt::Key_J, 44, QStringLiteral("j"));
	Check(dialogs.currentRow() == 3, "disabling Vim removes its movement capture immediately");
	composer.setFocus();
	composer.setText(QStringLiteral("native"));
	Key(&composer, Qt::Key_J, 44, QStringLiteral("j"));
	Check(composer.text() == QStringLiteral("nativej"), "disabled Vim preserves the ordinary composer");
	vim.setEnabled(true);
	dialogs.setFocus();
	composer.hide();
	Key(&dialogs, Qt::Key_I, 31, QStringLiteral("i"));
	Check(vim.normalMode() && composer.text() == QStringLiteral("nativej"),
		"a hidden composer cannot receive Insert focus or lose its draft");
	composer.show();
	auto richComposer = QTextEdit(&root);
	richComposer.setGeometry(190, 310, 440, 100);
	richComposer.setHtml(QStringLiteral("<b>rich draft</b>"));
	richComposer.show();
	composeTarget = &richComposer;
	dialogs.setFocus();
	Key(&dialogs, Qt::Key_I, 31, QStringLiteral("i"));
	Key(&richComposer, Qt::Key_J, 44, QStringLiteral("j"));
	Check(richComposer.toPlainText().contains(QStringLiteral("rich draft"))
		&& richComposer.toPlainText().contains(QStringLiteral("j")),
		"native rich composer accepts text without replacing its existing draft");
	const auto richDraft = richComposer.toHtml();
	Key(&richComposer, Qt::Key_Escape, 9);
	Check(vim.normalMode() && dialogs.hasFocus() && richComposer.toHtml() == richDraft,
		"rich composer Escape preserves formatting and restores its navigation owner");
	composeTarget = nullptr;
	Key(&dialogs, Qt::Key_I, 31, QStringLiteral("i"));
	Check(vim.normalMode() && dialogs.hasFocus() && richComposer.toHtml() == richDraft,
		"read-only or absent compose target leaves navigation and the draft intact");
	composeTarget = &composer;
	composer.setEnabled(false);
	Key(&dialogs, Qt::Key_I, 31, QStringLiteral("i"));
	Check(vim.normalMode() && dialogs.hasFocus(), "disabled compose target cannot enter Insert");
	composer.setEnabled(true);
	const auto row = dialogs.currentRow();
	Key(&dialogs, Qt::Key_J, 99, {});
	Check(dialogs.currentRow() == row, "unrelated physical scan code cannot become a Vim movement");
	// Vim Y binding for selection -> Tern handoff
	Key(&dialogs, Qt::Key_L, 46, QStringLiteral("l"));
	hasSelection = false;
	Key(&history, Qt::Key_Y, 29, QStringLiteral("Y"), Qt::ShiftModifier);
	Check(yankCount == 0, "Y does not trigger Tern handoff when no messages are selected");
	hasSelection = true;
	Key(&history, Qt::Key_Y, 29, QStringLiteral("Y"), Qt::ShiftModifier);
	Check(yankCount == 1, "Normal Shift+Y triggers Tern handoff when messages are selected");
	Key(&history, Qt::Key_Y, 29, QStringLiteral("y"));
	Check(yankCount == 2, "Normal bare y also triggers Tern handoff when messages are selected");
	Key(&history, 0x041d, 29, QString::fromUtf8("Н"), Qt::ShiftModifier);
	Check(yankCount == 3, "Russian physical Y (Н) triggers Tern handoff when messages are selected");
	Key(&history, Qt::Key_Y, 29, QStringLiteral("Y"), Qt::ShiftModifier, true);
	Check(yankCount == 3, "auto-repeat Y does not duplicate Tern handoffs");
	Key(&history, Qt::Key_Y, 29, {}, Qt::ControlModifier);
	Check(yankCount == 3, "Ctrl+Y does not trigger Vim selection handoff");
	Key(&history, Qt::Key_I, 31, QStringLiteral("i"));
	composer.setText(QStringLiteral("draft"));
	Key(&composer, Qt::Key_Y, 29, QStringLiteral("Y"), Qt::ShiftModifier);
	Check(yankCount == 3 && composer.text() == QStringLiteral("draftY"),
		"Insert mode Y types into composer even when messages are selected");
	Key(&composer, Qt::Key_Escape, 9);
	hasSelection = false;
	Check(Ayu::VimIndicatorPlacement() == QStringLiteral("rail-bottom"),
		"Vim indicator placement is strictly canonical rail-bottom");
	Check(Ayu::VimModeLabel(0).isEmpty()
		&& Ayu::VimModeLabel(1) == QStringLiteral("NORMAL")
		&& Ayu::VimModeLabel(2) == QStringLiteral("INSERT"),
		"Vim mode labels map cleanly to NORMAL/INSERT StatusChip text");
	std::cout << "Vim navigation: " << Checks << " checks, " << Failures << " failures\n";
	return Failures == 0;
}
