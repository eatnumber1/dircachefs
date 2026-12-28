// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The text of an error, for the proofs of what a refusal says. The real status
// keeps it behind a pointer that has bits of its own, which crux cannot follow,
// so @bedrock//bedrock/proof:errno_stubs, over which these are linked, have
// none. Here the text of the newest error is kept beside the statuses, and
// Status::message() gives that: a proof that makes a second error is red.
#include <cstdint>
#include <source_location>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "tools/parser_proof/written_text.h"

namespace dcfs {
namespace {

struct ErrorText {
  WrittenText text;
  bool made = false;
};

// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern ErrorText g_error __asm__("proof_error_text");
ErrorText g_error = {};

}  // namespace

// The linker resolves these names, as the symbols they override, and each
// returns the type that its symbol returns.
// NOLINTBEGIN(misc-use-internal-linkage)
uintptr_t
KeepText(uintptr_t inlined, std::string_view, std::source_location) __asm__(
    "_ZN4absl12lts_202608176Status21MakeRepFromStringViewEmNSt3__"
    "117basic_string_viewIcNS2_11char_traitsIcEEEENS2_15source_locationE");
uintptr_t KeepText(uintptr_t inlined, std::string_view text,
                   std::source_location) {
  CrucibleAssert(static_cast<uint8_t>(!g_error.made), "one error alone", 0);
  g_error.made = true;
  g_error.text.Add(text);
  return inlined;
}

uintptr_t
KeepString(uintptr_t inlined, std::string &&, std::source_location) __asm__(
    "_ZN4absl12lts_202608176Status23MakeRepFromStringRvalueEmONSt3__"
    "112basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEENS2_"
    "15source_locationE");
// The ghost copies the text, so nothing is left to move.
// NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
uintptr_t KeepString(uintptr_t inlined, std::string &&text,
                     std::source_location where) {
  return KeepText(inlined, text, where);
}

std::string_view KeptText(const absl::Status *absl_nonnull status) __asm__(
    "_ZNK4absl12lts_202608176Status7messageEv");
std::string_view KeptText(const absl::Status *absl_nonnull status) {
  CrucibleAssert(static_cast<uint8_t>(!status->ok() && g_error.made),
                 "a text of no error", 0);
  return g_error.text.view();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
