// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of an ioctl (ioctl_stubs.cc) keep for its harness, beside what
// those of every request on a file's data do (data_ghost.h).
#ifndef TOOLS_PARSER_PROOF_IOCTL_GHOST_H_
#define TOOLS_PARSER_PROOF_IOCTL_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace dcfs {

// Which of dcfs/backing.cc's functions makes the call.
enum class Forwarded : uint8_t {
  kNone,
  kAsRoot,        // IoctlFd
  kAsTheCaller,   // IoctlFd of a caller
  kFlagsSet,      // FlagsSetFd
  kOfFilesystem,  // FilesystemIoctlFd
  kStop           // StopFilesystemFd
};

// The input of every ioctl here that has one, and the output but for the two
// below: of four bytes, as an int of flags has (include/uapi/linux/fs.h:
// FS_IOC_GETFLAGS). The others are longer, and are forwarded alike.
inline constexpr size_t kOutSize = 4;
// FS_IOC_GETVERSION's number says a long (include/uapi/linux/fs.h).
inline constexpr size_t kVersionSize = 8;
// Of a label: the 17 bytes that ext4 writes (fs/ext4/ioctl.c:
// ext4_ioctl_getlabel) and three more. The real one is of 256 (FSLABEL_MAX);
// so many a string holds in itself (AnyOutput, ioctl_stubs.cc).
inline constexpr size_t kLabelSize = 20;
using Input = std::array<char, kOutSize>;
using Output = std::array<char, kLabelSize>;

// The filesystems whose count of a label's bytes is known (ioctl_stubs.cc).
enum class LabelOf : uint8_t { kExt4, kXfs, kBtrfs, kAnother };

struct IoctlGhost {
  // The request, and the call that was made for it.
  uint32_t cmd = 0;
  uint64_t arg = 0;
  Input input = {};
  size_t in_size = 0;
  size_t out_size = 0;
  Forwarded forwarded = Forwarded::kNone;
  LabelOf label_of = LabelOf::kAnother;

  // Whether the caller has CAP_SYS_ADMIN, and whether its capabilities were
  // read.
  bool sys_admin = false;
  bool showed_all = false;

  // The file's flags, and whether they were read before a set.
  int current_flags = 0;
  bool compared = false;
  // Whether a set of them may change an xattr too
  // (BackingFilesystem::xattrs_of_flags): the one that DataGhost keeps,
  // `capability`, stands for it.
  bool flags_change_xattr = false;

  // The buffer as the call left it, how many of its bytes a call that succeeds
  // wrote, and the errno that a filesystem's ioctl answered.
  Output output = {};
  size_t written = 0;
  int result = 0;

  // The flag of a stop, in the caller's memory, and what the read of it said.
  uint32_t flag = 0;
  int read_error = 0;
  bool no_such_page = false;
  bool read = false;
  bool flag_sent = false;

  // The reply.
  bool reply_is_output = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern IoctlGhost g_ioctl __asm__("proof_ioctl_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_IOCTL_GHOST_H_
