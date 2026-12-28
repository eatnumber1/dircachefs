// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel's side of a file handle (proof_only/handle_stubs.cc): what it
// gives, what it is to be asked, and what it was.
#ifndef TOOLS_PARSER_PROOF_HANDLE_GHOST_H_
#define TOOLS_PARSER_PROOF_HANDLE_GHOST_H_

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "bedrock/fd.h"

namespace dcfs {

// The descriptors, by their numbers.
inline constexpr int kObject = 3;       // chosen: no other has it
inline constexpr int kSource = 4;       // chosen: no other has it
inline constexpr int kNoAtime = 5;      // chosen: no other has it
inline constexpr int kFirstOpened = 6;  // chosen: no other has it

struct HandleGhost {
  // The handle that it gives, or is to be given.
  int type;
  size_t length;
  std::array<uint8_t, MAX_HANDLE_SZ> bytes;
  // What is asked of it.
  std::string_view name;
  int name_flags;
  bool is_directory;
  bool quietly;
  int flags;
  // How often it was asked, the errno of the last answer, and whether the
  // directory's first open is still held.
  int calls;
  int error;
  bool holds_first;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern HandleGhost g_kernel __asm__("proof_handle_kernel");

FileDescriptor Numbered(int number);
int NumberOf(const FileDescriptor &fd);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_HANDLE_GHOST_H_
