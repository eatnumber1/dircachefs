// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls that read and write a file (io_change_stubs.cc)
// keep for the harness: the file as the kernel has it, the bytes that went to
// it, and what goes wrong.
#ifndef TOOLS_PARSER_PROOF_IO_CHANGE_GHOST_H_
#define TOOLS_PARSER_PROOF_IO_CHANGE_GHOST_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "bedrock/fd.h"
#include "tools/kernel_proof/io_calls.h"

namespace dcfs {

struct IoWorld {
  // The descriptor on the file that dcfs is given.
  const FileDescriptor *absl_nullable given = nullptr;
  IoFile file = {};
  IoFate fate = {};
  // Who asks, and with what.
  uint32_t caller = 0;
  std::span<const char> data;
  // What the last call did, and the calls that took or gave a byte.
  IoDone done = {};
  int moves = 0;

  bool as_caller = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern IoWorld g_io_world __asm__("proof_io_world");

// dcfs has no limit of a file's size (dcfs/main.cc, LiftFileSizeLimit).
constexpr uint64_t kNoSizeLimit = ~uint64_t{0};

// The most bytes that the harness reads, and so the most calls that give one.
constexpr size_t kMostToRead = 3;

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_IO_CHANGE_GHOST_H_
