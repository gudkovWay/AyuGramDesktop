#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>

class QWidget;
class QKeyEvent;

namespace Ayu {

[[nodiscard]] QString VimModeLabel(int mode);
[[nodiscard]] QString VimIndicatorPlacement();

[[nodiscard]] constexpr int NextVimFolderIndex(int current, int count) {
	return (count <= 0) ? -1 : (current >= 0 && current < count - 1) ? current + 1 : 0;
}

// Only the client supplies account-aware targets/actions. The controller never
// edits a document, sends a message or owns a global shortcut.
class VimNavigation final : public QObject {
public:
	struct Targets {
		QWidget *dialogs = nullptr;
		QWidget *defaultDialogs = nullptr;
		QWidget *history = nullptr;
		QWidget *composer = nullptr;
		std::function<void(int)> moveDialogs;
		std::function<void(int)> moveHistory;
		std::function<void()> enterDialogs;
		std::function<void()> back;
		std::function<void(bool)> jumpHistory;
		std::function<void()> nextDialogs;
		std::function<void()> yankSelection;
		bool hasSelection = false;
		bool preferDialogs = false;
		bool blocked = false;
	};
	VimNavigation(QWidget *root, std::function<Targets()> targets);
	~VimNavigation() override;
	void setEnabled(bool enabled);
	[[nodiscard]] bool normalMode() const { return _enabled && !_insert; }
	bool focusHistory();

protected:
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	void setInsert(bool insert);
	void resetRepeat();
	bool focus(QWidget *widget);
	bool owns(QWidget *widget) const;
	static bool within(QWidget *widget, QWidget *region);
	static bool textInput(QWidget *widget);
	static int navigationKey(const QKeyEvent &event);

	const QPointer<QWidget> _root;
	const std::function<Targets()> _targets;
	QPointer<QWidget> _returnFocus;
	QPointer<QWidget> _heldOwner;
	QPointer<QWidget> _imeOwner;
	int _heldKey = 0;
	bool _enabled = false;
	bool _insert = false;
	bool _forwarding = false;
};

} // namespace Ayu
