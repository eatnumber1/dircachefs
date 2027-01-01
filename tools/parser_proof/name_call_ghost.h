// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of dcfs's calls that change what names hold
// (name_call_stubs.cc) keep for their harness (harness_name_call.cc).
#ifndef TOOLS_PARSER_PROOF_NAME_CALL_GHOST_H_
#define TOOLS_PARSER_PROOF_NAME_CALL_GHOST_H_

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

enum class Call : uint8_t {
  kRename,
  kLink,
  kUnlink,
  kMkdir,
  kMknod,
  kSymlink,
  kCreate,
  kTmpfile,
};

inline constexpr InodeId kParent = 3;
inline constexpr InodeId kNewParent = 4;
inline constexpr InodeId kSource = 7;
inline constexpr std::string_view kName = "a";
inline constexpr std::string_view kNewName = "b";
inline constexpr std::string_view kTarget = "t";

// The numbers of the descriptors: those that OpenNode gives, in their order,
// the directory that a make is given, and what a CREATE or a TMPFILE made.
inline constexpr size_t kFirst = 0;
inline constexpr size_t kSecond = 1;
inline constexpr size_t kGiven = 2;
inline constexpr size_t kMade = 3;
inline constexpr size_t kDescriptors = 4;

struct Descriptor {
  InodeId id = 0;
  int flags = 0;
  bool open = false;
};

struct NameCalls {
  // Which call dcfs is asked for.
  Call call = Call::kRename;
  std::array<Descriptor, kDescriptors> descriptors;
  size_t opened = 0;
  // What dcfs is given.
  const Credentials *absl_nullable caller = nullptr;
  InodeId new_parent = kNewParent;
  uint32_t flags = 0;
  mode_t mode = 0;
  dev_t device = 0;
  // Whether the filesystem is one on which dcfs creates with O_EXCL.
  bool exclusive = true;
  // Whether the filesystem judges the caller by itself.
  bool server_judges = false;
  // Whether a CREATE looked at what is at the name, after its attempt.
  bool looked = false;
  // Whether what a CREATE found at the name was told to be no regular file.
  bool no_file_is_there = false;
  // Whether the caller's syscalls are made now, and whether one was.
  bool as_caller = false;
  bool asked = false;
  // The errno of what failed.
  int error = 0;
};
extern NameCalls g_calls __asm__("proof_name_calls");

// A descriptor's number, and an open one with that number.
size_t NumberOf(const FileDescriptor &fd);
FileDescriptor Numbered(size_t number);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NAME_CALL_GHOST_H_
