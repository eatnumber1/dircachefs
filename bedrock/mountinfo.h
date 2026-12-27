// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_MOUNTINFO_H_
#define BEDROCK_MOUNTINFO_H_

#include <optional>
#include <string_view>

namespace bedrock {

// A mount, as its line in /proc/<pid>/mountinfo shows it
// (proc_pid_mountinfo(5)): views into that line, the paths with the kernel's
// octal escapes still in them. Between the mount's options and its type stand
// the optional fields and a "-", which nothing here needs.
struct MountinfoLine {
  std::string_view mount_id;
  std::string_view device;  // "major:minor"
  std::string_view mount_point;
  std::string_view mount_options;
  std::string_view type;
  // Empty for a mount that was made with "" as its source: the kernel then
  // writes two spaces between the type and the options of the superblock
  // (show_mountinfo, fs/proc_namespace.c, Linux v7.3-rc7).
  // Pinned: MountsBelowTest.SuperblockOptionsOfAMountFromAnEmptySource
  std::string_view source;
  std::string_view superblock_options;
};

// `line` taken apart (without its newline), or nullopt if it lacks one of the
// fields, which no line of the kernel's does.
std::optional<MountinfoLine> ParseMountinfoLine(std::string_view line);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_MOUNTINFO_H_
