#pragma once

#include "base/basic_types.h"
#include "data/data_msg_id.h"

class HistoryInner;

namespace HistoryView {
class ListWidget;
} // namespace HistoryView

namespace Window {
class SessionController;
} // namespace Window

namespace Ayu::TernHandoff {

void SendSelectedToTern(
	not_null<HistoryInner*> widget,
	Fn<void()> clearSelected);

void SendSelectedToTern(
	not_null<HistoryView::ListWidget*> widget,
	Fn<void()> clearSelected);

void SendMessagesToTern(
	not_null<Window::SessionController*> controller,
	const MessageIdsList &ids,
	Fn<void()> clearSelected);

} // namespace Ayu::TernHandoff
