// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of the startup channel (harness_startup_channel.cc) and their
// stubs (syscalls_startup_channel.cc) both see: which descriptors are open, and
// what each half of the fork has called, and when.
#ifndef TOOLS_PARSER_PROOF_STARTUP_CHANNEL_GHOST_H_
#define TOOLS_PARSER_PROOF_STARTUP_CHANNEL_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "bedrock/fd.h"

namespace dcfs {

// chosen: the numbers of the descriptors, the places in
// StartupGhost::closed_at, from the first that is no standard file's.
inline constexpr size_t kStandardFiles = 3;
inline constexpr int kParentEnd = kStandardFiles;
inline constexpr int kChildEnd = kParentEnd + 1;
inline constexpr int kMount = kChildEnd + 1;
inline constexpr int kMountPoint = kMount + 1;
inline constexpr int kNull = kMountPoint + 1;
inline constexpr size_t kDescriptors = kNull + 1;

// What a text begins with that a stub makes, and which tells one from another.
inline constexpr char kEncodedReport = 'R';
inline constexpr char kEncodedWarning = 'W';
inline constexpr char kExited = 'x';
inline constexpr char kKilled = 'k';
// chosen: enough for a send in three parts.
inline constexpr size_t kEncodedSize = 3;
// chosen: a mount's message and another.
inline constexpr int kMostMessages = 2;
// chosen: more than the texts of a warning, a failure and an end.
inline constexpr size_t kMostTexts = 4;

struct StartupGhost {
  // The order of what happened, from 1, and when each did, last; 0: never.
  int events = 0;
  // By descriptor: when it was closed, and the failure of that, as it lies in
  // memory (raw_answer.h, Inlined; 0: none).
  std::array<int, kDescriptors> closed_at{};
  std::array<uintptr_t, kDescriptors> unclosed{};

  // What is being sent: its bytes, how many have gone, in how many calls, with
  // the mount or without, when the last went, and what failed.
  std::array<char, kEncodedSize> bytes{};
  size_t sent = 0;
  size_t sends = 0;
  bool mount_sent = false;
  int sent_at = 0;
  uintptr_t unsent = 0;
  // What was encoded, how often: the report's fields, the first byte of its
  // message, and that of the warning.
  int encoded = 0;
  bool ready = false;
  int exit_status = 0;
  size_t message_size = 0;
  char message = 0;
  char warning = 0;
  // The status that was put in words, and the one whose exit status was asked
  // for, with the byte and the number that this gave.
  uintptr_t in_words = 0;
  char words = 0;
  uintptr_t exit_status_of = 0;
  int exit_status_told = 0;

  // The fork: whether there was a pair of sockets, whether it failed, and the
  // process that the parent sees.
  uintptr_t no_channel = 0;
  uintptr_t no_fork = 0;
  int child = 0;
  // The daemon's half: what it did to leave the wrapper, and what failed.
  bool new_session = false;
  bool at_the_root = false;
  std::array<bool, kStandardFiles> nulled{};
  uintptr_t attached_still = 0;
  // The wrapper's half: what it received; and what failed of that.
  int receives = 0;
  std::array<char, size_t{2} * kMostMessages> received{};
  size_t received_size = 0;
  bool mount_received = false;
  uintptr_t unread = 0;
  // What that decodes to, and how often it was asked.
  int decoded = 0;
  bool told_ready = false;
  bool told_nothing = false;
  size_t warnings = 0;
  int told_status = 0;
  // The attach, and the wait for the daemon.
  int attaches = 0;
  uintptr_t unattached = 0;
  int waits = 0;
  int waited_at = 0;
  uintptr_t unwaited = 0;
  int wait_status = 0;
  // The last number that was made a text; and the first bytes of the texts of
  // lines, in their order.
  int number_made = 0;
  int number_said = 0;
  std::array<char, kMostTexts> texts{};
  size_t texts_said = 0;
  // The first bytes of what was added to an error, in their order.
  std::array<char, kMostTexts> added{};
  size_t texts_added = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern StartupGhost g_startup __asm__("proof_startup_ghost");

// The descriptor of that number, and the number of one.
FileDescriptor Numbered(int number);
int NumberOf(const FileDescriptor &fd);

// What the harness checks as the wrapper exits: nothing goes on after it. Not
// inlined, as its return is the end of a run (BUILD.bazel, line_ends).
[[gnu::noinline]] void AtExit(int status);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_STARTUP_CHANNEL_GHOST_H_
