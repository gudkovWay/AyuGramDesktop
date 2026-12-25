#include "ayu/ui/vim_navigation.h"
#include "ayu/ui/obsidian_design.h"

#include <QApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QVariant>
#include <QWidget>

namespace Ayu {

QString VimModeLabel(int mode) {
	if (mode == 1) return QStringLiteral("NORMAL");
	if (mode == 2) return QStringLiteral("INSERT");
	return {};
}

QString VimIndicatorPlacement() {
	return Obsidian::ActiveDesign().chrome.vimIndicatorPlacement;
}

namespace {
void RepaintVimIndicators(QWidget *window) {
	if (!window) return;
	window->update();
	for (auto *child : window->findChildren<QWidget*>()) {
		if (child && child->property("ayu-vim-indicator").toBool()) {
			child->update();
		}
	}
}
} // namespace

VimNavigation::VimNavigation(QWidget *root, std::function<Targets()> targets)
: QObject(root), _root(root), _targets(std::move(targets)) {
	qApp->installEventFilter(this);
	connect(qApp, &QApplication::focusChanged, this, [this](QWidget *old, QWidget *now) {
		resetRepeat();
		_imeOwner.clear();
		if (!_enabled || !owns(now) || _forwarding) return;
		const auto targets = _targets();
		if (targets.blocked) return;
		if (within(now, targets.composer)) {
			if (within(old, targets.dialogs) || within(old, targets.history)) _returnFocus = old;
			setInsert(true);
		} else if ((!textInput(now) || now == targets.dialogs || now == targets.history)
			&& (within(now, targets.dialogs) || within(now, targets.history))) {
			setInsert(false);
		}
	});
}

VimNavigation::~VimNavigation() {
	if (qApp) qApp->removeEventFilter(this);
	if (_root) {
		auto window = _root->window();
		window->setProperty("ayu-vim-mode", 0);
		RepaintVimIndicators(window);
	}
}

void VimNavigation::setEnabled(bool enabled) {
	if (_enabled == enabled) return;
	_enabled = enabled;
	resetRepeat();
	_imeOwner.clear();
	_insert = false;
	if (_enabled && within(QApplication::focusWidget(), _targets().composer)) _insert = true;
	setInsert(_insert);
}

void VimNavigation::setInsert(bool insert) {
	_insert = insert;
	if (_root) {
		auto window = _root->window();
		const auto mode = !_enabled ? 0 : _insert ? 2 : 1;
		if (window->property("ayu-vim-mode").toInt() != mode) {
			window->setProperty("ayu-vim-mode", mode);
			RepaintVimIndicators(window);
		}
	}
}

bool VimNavigation::within(QWidget *widget, QWidget *region) {
	return widget && region && (widget == region || region->isAncestorOf(widget));
}

bool VimNavigation::owns(QWidget *widget) const {
	return _root && widget && _root->isVisible()
		&& widget->window() == _root->window() && within(widget, _root);
}

bool VimNavigation::textInput(QWidget *widget) {
	for (auto current = widget; current; current = current->parentWidget()) {
		if (dynamic_cast<QLineEdit*>(current)
			|| dynamic_cast<QTextEdit*>(current)
			|| dynamic_cast<QPlainTextEdit*>(current)) return true;
	}
	return widget && widget->testAttribute(Qt::WA_InputMethodEnabled);
}

bool VimNavigation::focus(QWidget *widget) {
	if (!owns(widget) || !widget->isVisible() || !widget->isEnabled()) return false;
	widget->setFocus(Qt::OtherFocusReason); // Shortcut/Tab focus can select the whole native draft.
	return widget->hasFocus();
}

bool VimNavigation::focusHistory() {
	if (!_enabled || !_root || QApplication::activeModalWidget()
		|| QApplication::activePopupWidget()) return false;
	const auto targets = _targets();
	if (targets.blocked) return false;
	const auto dialogs = targets.defaultDialogs ? targets.defaultDialogs : targets.dialogs;
	return (targets.preferDialogs && focus(dialogs))
		|| focus(targets.history) || focus(dialogs);
}

void VimNavigation::resetRepeat() {
	_heldOwner.clear();
	_heldKey = 0;
}

int VimNavigation::navigationKey(const QKeyEvent &event) {
#ifdef Q_OS_LINUX
	// Qt X11/Wayland native scan codes use XKB evdev keycodes (evdev + 8).
	// Match physical Y/I/G/H/J/K/L, independently of the active keyboard layout.
	if (const auto scan = event.nativeScanCode()) {
		switch (scan) {
		case 29: return Qt::Key_Y;
		case 31: return Qt::Key_I;
		case 42: return Qt::Key_G;
		case 43: return Qt::Key_H;
		case 44: return Qt::Key_J;
		case 45: return Qt::Key_K;
		case 46: return Qt::Key_L;
		default: return 0;
		}
	}
#endif
	switch (event.key()) {
	case Qt::Key_Y:
	case Qt::Key_G:
	case Qt::Key_I: case Qt::Key_H: case Qt::Key_J: case Qt::Key_K: case Qt::Key_L:
		return event.key();
	}
	if (event.text().size() == 1) {
		switch (event.text().front().toLower().unicode()) {
		case 0x043d: return Qt::Key_Y;
		case 0x043f: return Qt::Key_G;
		case 0x0448: return Qt::Key_I;
		case 0x0440: return Qt::Key_H;
		case 0x043e: return Qt::Key_J;
		case 0x043b: return Qt::Key_K;
		case 0x0434: return Qt::Key_L;
		}
	}
	return 0;
}

bool VimNavigation::eventFilter(QObject *watched, QEvent *event) {
	if (!_enabled || _forwarding || !_root) return false;
	const auto type = event->type();
	const auto reset = type == QEvent::WindowDeactivate
		|| type == QEvent::Hide || type == QEvent::FocusOut;
	if (!reset && type != QEvent::InputMethod
		&& type != QEvent::KeyPress && type != QEvent::KeyRelease) return false;
	auto widget = dynamic_cast<QWidget*>(watched);
	if (reset) {
		if (widget && (widget == _root->window() || owns(widget))) resetRepeat();
		return false;
	}
	if (!owns(widget)) return false;
	if (type == QEvent::InputMethod) {
		_imeOwner = static_cast<QInputMethodEvent*>(event)->preeditString().isEmpty()
			? nullptr : widget;
		return false;
	}
	auto key = static_cast<QKeyEvent*>(event);
	const auto code = navigationKey(*key);
	if (type == QEvent::KeyRelease) {
		if (!key->isAutoRepeat() && code == _heldKey) resetRepeat();
		return false;
	}
	const auto targets = _targets();
	auto owner = QApplication::focusWidget();
	if (!owns(owner) || QApplication::activeModalWidget() || QApplication::activePopupWidget()
		|| targets.blocked || !_root->window()->isActiveWindow() || _imeOwner) {
		resetRepeat();
		return false;
	}
	if (key->modifiers() != Qt::NoModifier
		&& !((code == Qt::Key_G || code == Qt::Key_Y) && key->modifiers() == Qt::ShiftModifier)) return false;
	if (within(owner, targets.composer)) {
		if (key->key() != Qt::Key_Escape || key->isAutoRepeat()) return false;
		setInsert(false);
		resetRepeat();
		if (!focus(_returnFocus)) focusHistory();
		return true;
	}
	// Native navigation containers may enable IME solely to redirect typing to search.
	// Their text-edit descendants still own input; the registered container is Normal.
	if (_insert || (textInput(owner) && owner != targets.dialogs && owner != targets.history)) return false;
	if (code == Qt::Key_Y) {
		if (!targets.hasSelection || !targets.yankSelection) return false;
		if (key->isAutoRepeat()) return true;
		resetRepeat();
		const auto guard = QPointer<VimNavigation>(this);
		_forwarding = true;
		targets.yankSelection();
		if (guard) _forwarding = false;
		return true;
	}
	const auto inDialogs = within(owner, targets.dialogs);
	const auto inHistory = within(owner, targets.history);
	if (!inDialogs && !inHistory) return false;
	const auto back = (code == Qt::Key_H || key->key() == Qt::Key_Backspace);
	const auto next = (key->key() == Qt::Key_Tab);
	if (back || code == Qt::Key_L || code == Qt::Key_G || next) {
		if (key->isAutoRepeat()) return true;
		if (code == Qt::Key_G) {
			if (!inHistory || !targets.jumpHistory) return true;
		} else if (next) {
			if (!targets.nextDialogs) return true;
		} else if ((code == Qt::Key_L && !inDialogs)
			|| !(back ? targets.back : targets.enterDialogs)) {
			return true;
		}
		resetRepeat();
		const auto guard = QPointer<VimNavigation>(this);
		_forwarding = true;
		if (code == Qt::Key_G) {
			targets.jumpHistory(key->modifiers() == Qt::ShiftModifier);
		} else if (next) {
			targets.nextDialogs();
		} else {
			(back ? targets.back : targets.enterDialogs)();
		}
		if (guard) _forwarding = false;
		return true;
	}
	if (code == Qt::Key_I) {
		if (key->isAutoRepeat()) return true;
		_returnFocus = owner;
		return focus(targets.composer);
	}
	if (code != Qt::Key_J && code != Qt::Key_K) return false;
	if (key->isAutoRepeat() && (_heldOwner != owner || _heldKey != code)) return true;
	_heldOwner = owner;
	_heldKey = code;
	const auto &move = inDialogs ? targets.moveDialogs : targets.moveHistory;
	if (!move) return false;
	const auto guard = QPointer<VimNavigation>(this);
	_forwarding = true;
	move(code == Qt::Key_J ? 1 : -1);
	if (guard) _forwarding = false;
	return true;
}

} // namespace Ayu
