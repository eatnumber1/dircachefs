// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the crux-llvm harnesses share.
// Every harness: for one symbolic n, a message of n bytes at the end of a
// buffer of symbolic bytes (so that a read past its end leaves the buffer and
// the tool says so), the header's opcode assumed and nothing else of it; the
// decoder's verdict and decoded request are checked against the harness's
// expectation, which includes the header's `len`, `total_extlen` and the
// session's state.
#ifndef TOOLS_PARSER_PROOF_HARNESS_COMMON_H_
#define TOOLS_PARSER_PROOF_HARNESS_COMMON_H_

#include <linux/fuse.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <span>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/expectations.h"

namespace dcfs {

// A condition the proof assumes.
inline void Assume(bool condition, std::source_location where =
                                       std::source_location::current()) {
  CrucibleAssume(static_cast<uint8_t>(condition), where.file_name(),
                 static_cast<int>(where.line()));
}

// A condition the proof checks; the tool names `what` (a part of the decoded
// request, or "verdict": a literal, which is a C string) when it disproves it,
// which a canary expects.
inline void Check(bool condition, std::string_view what) {
  CrucibleAssert(static_cast<uint8_t>(condition), what.data(), 0);
}

// A failed check is a disproof: the `check` the expectations take.
struct Disproof {
  void operator()(bool condition, std::string_view what) const {
    Check(condition, what);
  }
};

// The length one run covers: one symbolic length from `lo` to `hi`.
inline size_t g_symbolic_length = 0;
inline size_t FirstLength(size_t lo, size_t hi) {
  g_symbolic_length = static_cast<size_t>(CrucibleInt64("n"));
  Assume(g_symbolic_length >= lo && g_symbolic_length <= hi);
  return g_symbolic_length;
}
inline size_t LastLength() { return g_symbolic_length; }

// A buffer of symbolic bytes, as big as the longest message of the run; a
// message of n bytes is its last n.
template <size_t kSize>
struct Symbolic {
  std::array<char, kSize> bytes;
  Symbolic() { CrucibleHavocMemory(bytes.data(), kSize); }
  std::span<const char> Message(size_t n) const {
    return std::span<const char>(bytes).last(n);
  }
};

// The opcode of the message's header, assumed; the rest of it is the
// expectation's (ExpectedByHeader).
inline void AssumeOpcode(std::span<const char> message, uint32_t opcode) {
  if (message.size() >= kHeader) {
    Assume(Load<fuse_in_header>(message).opcode == opcode);
  }
}

inline SessionState StateOf(bool initialized) {
  return initialized ? SessionState::kInitialized : SessionState::kAwaitingInit;
}

// Whether the header lets the message through: it is whole, `len` is its
// size, there is no extension, and the state is one that takes the opcode
// (only INIT before INIT, and no INIT after).
inline bool ExpectedByHeader(std::span<const char> message, uint32_t opcode,
                             bool initialized) {
  if (message.size() < kHeader) return false;
  auto header = Load<fuse_in_header>(message);
  return header.len == message.size() && header.total_extlen == 0 &&
         ((opcode == FUSE_INIT) != initialized);
}

// The decoded header against the message's: every field of it.
inline void CheckHeader(const RequestHeader &decoded,
                        std::span<const char> message) {
  CheckHeaderWith(Disproof{}, decoded, message);
}

inline absl::StatusOr<DecodedRequest> Decode(std::span<const char> message,
                                             SessionState state) {
  return DecodeDeviceMessage(message, state);
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_HARNESS_COMMON_H_
