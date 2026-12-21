#pragma once

#include "ayu/ui/frame02_paint.h"
#include <QString>

namespace Ui {
class AbstractButton;
class RpWidget;
}
namespace style { class palette; struct InputField; }

namespace Ayu::Frame02 {

[[nodiscard]] const QString &ThemePath();
[[nodiscard]] const QString &ObsidianThemePath();
[[nodiscard]] bool Enabled();
// Called by the existing theme lifecycle, before notifying palette consumers.
void RefreshEnabled();
void RefreshEffects();
void ApplyChatPalette(style::palette &palette);
[[nodiscard]] QPoint MaterialOffset(const QPainter &p);
// Native handlers and accessible names stay on the original button.
void InstallKey(Ui::AbstractButton *button, Glyph glyph);
void InstallTitle(Ui::RpWidget *title);
void InstallDivider(Ui::RpWidget *divider);
[[nodiscard]] const style::InputField &SearchStyle();

} // namespace Ayu::Frame02
