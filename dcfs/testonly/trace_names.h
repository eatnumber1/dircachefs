// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_TRACE_NAMES_H_
#define DCFS_TESTONLY_TRACE_NAMES_H_

#include <string>
#include <string_view>

namespace dcfs {

// `text` made safe for a trace's name or a file's, injectively: a letter,
// digit, '.', '-' or a byte of `keep` as it is, and '_' and every other byte
// as '_' and two hex digits, so two texts are never one name. The trace
// recorder names a daemon's traces and run counters with it
// (dcfs/testonly/trace_recorder.h), the validator its trace files
// (tools/trace_validate.h).
std::string SafeTraceName(std::string_view text, std::string_view keep = "");

}  // namespace dcfs

#endif  // DCFS_TESTONLY_TRACE_NAMES_H_
