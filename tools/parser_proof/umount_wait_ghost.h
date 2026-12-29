// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of umount.fuse.dcfs's wait (harness_umount_wait.cc) and its
// stubs (syscalls_umount_wait.cc) both see: what was found before the unmount,
// what became of it, and what each name leads to after.
#ifndef TOOLS_PARSER_PROOF_UMOUNT_WAIT_GHOST_H_
#define TOOLS_PARSER_PROOF_UMOUNT_WAIT_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dcfs {

// chosen: the numbers of the descriptors, the places in
// UmountWaitGhost::closed, from the first that is no standard file's.
inline constexpr int kFusectl = 3;
inline constexpr int kConnection = kFusectl + 1;
inline constexpr int kLockFile = kConnection + 1;
inline constexpr size_t kDescriptors = kLockFile + 1;

// chosen: the texts that the stubs and the harness give, and tell again.
inline constexpr std::string_view kTarget = "/t";
inline constexpr std::string_view kCanonicalTarget = "/c";
inline constexpr std::string_view kTable = "t";
inline constexpr std::string_view kDevice = "0:5";
inline constexpr std::string_view kLockPath = "/l";
inline constexpr std::string_view kEnvironment = "E=1";
inline constexpr std::array<std::string_view, 2> kForwarded = {"-r", "-n"};
// The names of fusectl's root and of the connection of kDevice there; and of
// the descriptors held of both.
inline constexpr std::string_view kFusectlPath = "/sys/fs/fuse/connections";
inline constexpr std::string_view kConnectionPath =
    "/sys/fs/fuse/connections/5";
inline constexpr std::string_view kHeldFusectl = "/f";
inline constexpr std::string_view kHeldFusectlsConnection = "/f/5";
inline constexpr std::string_view kHeldConnection = "/g";

// What is mounted at a path.
enum class Mounted : uint8_t { kNotAsked, kNothing, kDcfs, kAnother };

// The step whose failure is the answer.
enum class Step : uint8_t {
  kNothing,
  kSpawn,
  kWaitForUmount,
  kUmount,
  kAskHeld,
  kAskNamed,
  kLock,
};

// A descriptor that was held through the unmount, and what its name leads to.
struct NameGhost {
  bool asked = false;
  bool gone = false;
  uint64_t held_device = 0;
  uint64_t held_inode = 0;
  uint64_t device = 0;
  uint64_t inode = 0;
};

struct UmountWaitGhost {
  std::array<bool, kDescriptors> open{};
  // How many closes failed.
  int unclosed = 0;

  // Before the unmount: whether the mount table was asked for and read, what
  // it says of the target and of its canonical path, and whether that is known.
  bool table_asked = false;
  bool table_read = false;
  Mounted at_target = Mounted::kNotAsked;
  bool resolve_asked = false;
  bool resolved = false;
  Mounted at_canonical = Mounted::kNotAsked;
  // Which files were asked for, and opened; and a lock file's failure, but that
  // there is none.
  std::array<bool, kDescriptors> asked{};
  std::array<bool, kDescriptors> found{};
  uintptr_t unopened_lock = 0;

  // umount(8): how often it was run, whether it has ended, and how.
  int runs = 0;
  bool ended = false;
  int wait_status = 0;
  int told_status = 0;

  // The first step that failed for good, its failure, and the first bytes of
  // the first and of the last text that was added to that.
  Step failed_step = Step::kNothing;
  uintptr_t failure = 0;
  char added_first = 0;
  char added_last = 0;

  NameGhost connection;
  NameGhost fusectl;

  // The lock file's lock: how often it was waited for and let go, and the
  // failure of that.
  int waits = 0;
  int unlocks = 0;
  uintptr_t unlocked = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern UmountWaitGhost g_umount __asm__("proof_umount_wait_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_UMOUNT_WAIT_GHOST_H_
