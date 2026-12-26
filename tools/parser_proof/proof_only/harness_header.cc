// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// crux-llvm harness for the refusals the header makes: `len` not the size of
// the message, a nonzero `total_extlen`, a request before INIT, a second INIT.
// The message is a whole GETATTR (OPCODE FUSE_GETATTR) or INIT (FUSE_INIT),
// each as long as the table's row says; with OPCODE_ANY the opcode is symbolic
// too and the check is one way: an accepted message has the header's
// `len`, no extension and a state that allows its opcode (the header's checks
// are made before the opcode is looked at, so they hold for every opcode).
// `len`, `total_extlen`, the state and every other byte are symbolic.
#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <span>

#include "bedrock/span_of.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/expectations.h"
#include "tools/parser_proof/harness_common.h"
#include "tools/parser_proof/row_shapes.h"

namespace dcfs {
namespace {

#ifdef OPCODE_ANY
// Short: with the opcode symbolic every decoder is a path.
constexpr size_t kAnyOpcodeTail = 8;  // bytes after the header
constexpr size_t kLength = kHeader + kAnyOpcodeTail;
#else
[[maybe_unused]] constexpr uint32_t kOpcode = OPCODE;
constexpr size_t kLength =
    kHeader + (OPCODE == FUSE_INIT ? kFuseInitShape0[0].size
                                   : kFuseGetattrShape0[0].size);
#endif

}  // namespace
}  // namespace dcfs

int main() {
  using dcfs::kLength;
  dcfs::Symbolic<kLength> symbolic;
  std::span<const char> message = symbolic.Message(kLength);
  auto header = dcfs::Load<fuse_in_header>(message);
#ifndef OPCODE_ANY
  dcfs::Assume(header.opcode == dcfs::kOpcode);
#elif defined(OPCODE_FROM)
  // A canary needs one opcode, not every one: from here the decoder serves
  // none, so the paths after the header's checks are one.
  dcfs::Assume(header.opcode >= OPCODE_FROM);
#endif
  bool initialized = (dcfs::CrucibleInt8("state") & 1) != 0;
  auto decoded = dcfs::Decode(message, dcfs::StateOf(initialized));
  bool state_allows = (header.opcode == FUSE_INIT) != initialized;
  bool header_ok =
      header.len == kLength && header.total_extlen == 0 && state_allows;
#ifdef OPCODE_ANY
  if (decoded.ok()) dcfs::Check(header_ok, "header");
#else
  dcfs::Check(decoded.ok() == header_ok, "header");
#endif
  return 0;
}
