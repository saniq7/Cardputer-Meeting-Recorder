#pragma once

namespace cardputer_recorder {

enum class SessionRepairResult { kRecovered, kEmpty, kInvalid, kIoError };

// Repairs a caller-owned, writable descriptor without closing or deleting it.
// Unrecognized files are left untouched. PCM16 recovery drops at most one
// incomplete trailing sample byte and uses the actual file length.
SessionRepairResult repairSessionDescriptor(int descriptor);

}  // namespace cardputer_recorder
