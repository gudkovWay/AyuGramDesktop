#pragma once

namespace Api { struct MessageToSend; }

namespace Ayu::Omp {
// True consumes an owner-originated command before Telegram publication.
[[nodiscard]] bool TryHandle(Api::MessageToSend &message);
} // namespace Ayu::Omp
