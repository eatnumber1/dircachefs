// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/served.h"

#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

#include "bedrock/span_of.h"
#include "dcfs/fuse_init_policy.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"

namespace dcfs {

bool Serves(uint32_t opcode) {
  for (size_t extra : {size_t{0}, size_t{1}}) {
    std::vector<char> message(sizeof(fuse_in_header) + extra, '\0');
    fuse_in_header header = {};
    header.len = static_cast<uint32_t>(message.size());
    header.opcode = opcode;
    Store(std::span<char>(message), header);
    auto decoded = DecodeDeviceMessage(
        message, opcode == FUSE_INIT ? SessionState::kAwaitingInit
                                     : SessionState::kInitialized);
    if (!decoded.ok() ||
        !std::holds_alternative<UnsupportedRequest>(decoded->body)) {
      return true;
    }
  }
  return false;
}

uint64_t GrantedFlags() {
  constexpr uint32_t kPageSize = 4096;
  InitChoice choice = ChooseInit({.major = kFuseProtocolMajor,
                                  .minor = kFuseProtocolMinor,
                                  .flags = ~uint64_t{0}},
                                 /*max_backing_stack_depth=*/0, kPageSize,
                                 SymlinkRereads::kKernel)
                          .value();
  return choice.grants.flags();
}

}  // namespace dcfs
