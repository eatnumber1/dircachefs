// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of the daemon's lock file (harness_daemon_files.cc) and their
// stubs (syscalls_daemon_files.cc) both see: which file each name in the lock
// directory leads to, who holds which lock, and which descriptors are open.
#ifndef TOOLS_PARSER_PROOF_DAEMON_FILES_GHOST_H_
#define TOOLS_PARSER_PROOF_DAEMON_FILES_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "bedrock/fd.h"

namespace dcfs {

// chosen: the numbers of the descriptors, the places in
// DaemonFilesGhost::closed_at, from the first that is no standard file's.
inline constexpr int kLockDirectory = 3;
inline constexpr int kProc = kLockDirectory + 1;
inline constexpr int kMountTable = kProc + 1;
inline constexpr int kOwnLock = kMountTable + 1;
inline constexpr int kOldLock = kOwnLock + 1;
inline constexpr int kMount = kOldLock + 1;
inline constexpr size_t kDescriptors = kMount + 1;

// chosen: the names, each of one byte: this start's own for its lock file, that
// of its mount's device number, and what the harness gives and gets.
inline constexpr std::string_view kPendingName = "p";
inline constexpr std::string_view kDeviceName = "n";
inline constexpr std::string_view kDevice = "d";
inline constexpr std::string_view kDirectoryPath = "/l";
inline constexpr std::string_view kMountPoint = "/m";
inline constexpr std::string_view kCanonical = "/c";
inline constexpr std::string_view kTable = "t";

// chosen: how many reads the mount table takes at most, and how many bytes one
// gives at most.
inline constexpr int kTableReads = 3;
inline constexpr int kMostOfARead = 2;

// Which file a name leads to: none, the lock file that this start made, or
// another's: an earlier daemon's at the device's name.
enum class File : uint8_t { kNone, kOwn, kAnothers };

// The step whose failure is the answer.
enum class Step : uint8_t {
  kNothing,
  kMakeDirectory,
  kOpenDirectory,
  kRandom,
  kMakeFile,
  kLockOwn,
  kOpenOld,
  kLockOld,
  kWaitForOld,
  kRename,
  kOpenTable,
  kReadTable,
  kResolve,
};

struct DaemonFilesGhost {
  // The order of the closes and removals, from 1; 0: never.
  int events = 0;
  // By descriptor: when it was closed, and the failure of that, as it lies in
  // memory (raw_answer.h, Inlined; 0: none).
  std::array<int, kDescriptors> closed_at{};
  std::array<uintptr_t, kDescriptors> unclosed{};

  // The first step that failed for good, and its failure.
  Step failed_step = Step::kNothing;
  uintptr_t failure = 0;
  // The first bytes of the first and of the last text that was added to that.
  char added_first = 0;
  char added_last = 0;

  File pending = File::kNone;
  File at_device = File::kNone;
  // Whether this start holds the lock of its own file, whether another process
  // holds that of the file at the device's name, and whether this start does.
  bool own_locked = false;
  bool old_held = false;
  bool old_locked = false;
  // Whether this start opened that file.
  bool old_opened = false;
  int waits = 0;
  // The random bits of its name, and the errno of the call that gives them.
  std::array<uint64_t, 2> random{};
  int error = 0;
  // The removals that were asked for, when the last was, and its failure.
  int removals = 0;
  int removed_at = 0;
  uintptr_t unremoved = 0;

  // Whether the directory was asked for, and is there.
  bool directory = false;
  // The mount table: what was read of it, and whether to its end.
  int reads = 0;
  bool end_read = false;
  std::array<char, (kTableReads * kMostOfARead) + 1> table{};
  size_t table_size = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern DaemonFilesGhost g_files __asm__("proof_daemon_files_ghost");

// The descriptor of that number, and the number of one.
FileDescriptor Numbered(int number);
int NumberOf(const FileDescriptor &fd);

// What TopmostMountEntry says is mounted at the mount point.
struct MountedGhost {
  bool any = false;
  bool dcfs = false;
  bool same_device = false;
};
extern MountedGhost g_mounted __asm__("proof_mounted_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_DAEMON_FILES_GHOST_H_
