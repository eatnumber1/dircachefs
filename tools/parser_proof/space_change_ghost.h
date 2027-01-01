// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of fallocate and copy_file_range (space_change_stubs.cc) keep
// for the harness: the files as the kernel has them, and what goes wrong.
#ifndef TOOLS_PARSER_PROOF_SPACE_CHANGE_GHOST_H_
#define TOOLS_PARSER_PROOF_SPACE_CHANGE_GHOST_H_

#include <cstdint>

#include "absl/base/nullability.h"
#include "bedrock/fd.h"
#include "tools/kernel_proof/space_calls.h"

namespace dcfs {

struct SpaceWorld {
  // dcfs's own descriptors, on the file that is copied from and on the one that
  // changes, and those files.
  const FileDescriptor *absl_nullable from = nullptr;
  const FileDescriptor *absl_nullable to = nullptr;
  SpaceFile in = {};
  SpaceFile out = {};
  CopyFrom where = {};
  CopyWay way = {};
  Allocator allocator = {};
  CopyFate fate = {};
  uint32_t caller = 0;
  // What the call did.
  int calls = 0;
  bool allocated = false;
  int32_t mode = 0;
  int64_t offset = 0;
  int64_t length = 0;
  CopyDone done = {};

  bool as_caller = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SpaceWorld g_space_world __asm__("proof_space_world");

// dcfs has no limit of a file's size (dcfs/main.cc, LiftFileSizeLimit).
constexpr uint64_t kNoSizeLimit = ~uint64_t{0};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SPACE_CHANGE_GHOST_H_
