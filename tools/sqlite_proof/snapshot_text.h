// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SQLITE_PROOF_SNAPSHOT_TEXT_H_
#define TOOLS_SQLITE_PROOF_SNAPSHOT_TEXT_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// A proof whose setup (a database opened, its schema created, its statements
// prepared) crux-llvm would take hours for has a harness of two functions. The
// setup, `proof_prefix`, runs natively, from the same module that crux reads;
// native_half.cc then writes down the memory it left, and crux starts `main`
// from that. These make the two modules, from a text of TextForCrux.

// The module of the native half: `main` is `proof_main`, the memory that
// heap.cc takes is native_half.cc's, and @proof_table names every global and
// function with its address, for native_half.cc to find.
absl::StatusOr<std::string> NativeHalf(std::string_view module);

// A dump is native_half.cc's, of a run at other addresses and with another fill
// of new memory. A byte in which the dumps differ was never written, or is of
// an address that the proof cannot have: of something gone, or of what the
// table lacks (a thread_local, the stack, the C library's own). It is undefined
// in the proof: crux may copy it, and a use of it is an error or stops crux, so
// either way no proof. A thread_local starts as the module has it (absl's
// counters are all there are).

// The module of the proof: each global that can change starts as `dumps` say,
// and each block of the heap is a global (heap.cc knows them by their tag).
// `setup` is the text that NativeHalf had: a global that both have must be the
// same in both, for a dump names what an address is of. `replacements` are
// pairs OLD=NEW of function names without `@`: a call of OLD is one of NEW, for
// a local function, which no linker can replace; one never called is an error.
absl::StatusOr<std::string> ProofHalf(
    std::string_view module, std::string_view setup,
    std::span<const std::string> dumps,
    std::span<const std::string_view> replacements);

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_SNAPSHOT_TEXT_H_
