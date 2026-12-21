#pragma once

#include "ayu/features/telegram_mcp_server.h"
#include "ayu/ui/obsidian_design.h"

namespace Ayu::Mcp {

[[nodiscard]] inline DesignOperationResult FromObsidianResult(
		const Ayu::Obsidian::DesignChangeResult &res) {
	return DesignOperationResult{
		.ok = res.ok,
		.error = res.error,
		.revision = res.revision,
		.undoDepth = res.undoDepth,
		.appliedDiff = res.appliedDiff,
		.snapshot = res.snapshot,
	};
}

[[nodiscard]] inline DesignBridge MakeObsidianDesignBridge() {
	return DesignBridge{
		.applyPatch = [](const QJsonObject &patch, const QString &reason) {
			return FromObsidianResult(Ayu::Obsidian::ApplyDesignPatch(patch, reason));
		},
		.undoLast = []() {
			return FromObsidianResult(Ayu::Obsidian::UndoLastDesignChange());
		},
		.activeDesign = []() {
			return Ayu::Obsidian::ActiveDesignJson();
		},
	};
}

} // namespace Ayu::Mcp
