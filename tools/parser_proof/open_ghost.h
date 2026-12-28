// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of an open and a release (open_stubs.cc) keep for their
// harness: the descriptors and the registration that dcfs has, the rows of the
// one inode, and the reply.
#ifndef TOOLS_PARSER_PROOF_OPEN_GHOST_H_
#define TOOLS_PARSER_PROOF_OPEN_GHOST_H_

#include <linux/stat.h>

#include <cstdint>

#include "absl/base/nullability.h"

namespace dcfs {

// What dcfs holds of the kernel's: a descriptor or a registration that is lost
// or given back twice is wrong.
struct KernelHeld {
  // The open descriptors, a bit for the number of each, and the next number.
  uint32_t fds = 0;
  // Those of them that are O_PATH ones: no open file of the inode's.
  uint32_t path_only = 0;
  int next_fd = 0;
  // How many are open.
  int open = 0;
  // Whether the inode's file is registered for passthrough.
  bool registered = false;
};

struct OpenGhost {
  int64_t id = 0;
  // Whether each call succeeds: while the harness makes the state before.
  bool all_succeed = false;
  // Whether one failed, and whether that was the reopen of a descriptor.
  bool failed = false;
  bool reopen_failed = false;
  // How many closes failed: each is a line of the log (bedrock's fd.cc).
  int failed_closes = 0;
  // What each that failed told, as it lies in memory (raw_answer.h, Inlined; 0
  // if it did not): the last reopen (not that of an O_PATH descriptor), the
  // registration, the last statx of a descriptor (StatFd), the removal of the
  // cache's mark, and the drop of the kernel's attributes.
  uintptr_t not_reopened = 0;
  uintptr_t not_registered = 0;
  uintptr_t unread = 0;
  uintptr_t mark_left = 0;
  uintptr_t undropped = 0;
  // And the last transaction that was undone, the first step of the hold's row
  // that failed (its read, its write or their transaction), and the last reopen
  // of any descriptor.
  uintptr_t undone = 0;
  uintptr_t unheld = 0;
  uintptr_t no_reopen = 0;
  // How often a registration was tried.
  int registrations = 0;
  // How often the cache's mark was removed.
  int marks_removed = 0;
  // Whether a line that comes every so many seconds was let through, and how
  // many seconds it asked for.
  bool logs_now = false;
  int log_every = 0;
  // How often a reopen was tried.
  int reopens = 0;
  KernelHeld kernel;

  // The inode's row in `inodes` (a failed open by handle may find the object
  // gone, and the row goes), and in `held_inodes`.
  bool exists = false;
  bool held = false;
  // Whether that hold was written as an open's (MarkHeld), which a written
  // file's (MarkWrittenHeld) is not.
  bool held_as_open = false;
  // Whether it has a mutation's row in `dirty`, which tells the next start as
  // much as the hold's; and whether the cache's mark (dcfs/cache_mark.h) is
  // durably gone, which tells it that rows are missing.
  bool mutation_row = false;
  bool mark_gone = false;
  // Whether the mark of the writes to come is in the database, and whether the
  // kernel's cached attributes were dropped after it.
  bool marked = false;
  bool dropped = false;
  bool marked_when_dropped = false;
  // Whether the mark was refused, and how often it was asked for.
  bool phase_1_failed = false;
  int phase_1s = 0;

  // How often a failed write was put in the row (MarkSyncFailed).
  int failed_writes_marked = 0;

  // How often the writes ended (EndWrites).
  int writes_ended = 0;

  // What a transaction has written beside the hold's row: that the kernel may
  // have stored to the file unseen, and the attributes that were read of it.
  struct Recorded {
    bool store = false;
    bool attrs = false;
  };
  Recorded recorded;
  // How many of them are open, and how many there were.
  int transactions = 0;
  int begins = 0;
  // Whether the hold's row could not be read, or a transaction failed.
  bool reconcile_failed = false;
  // Whether the hold's row could not be written.
  bool hold_failed = false;

  // The answer of the last statx of a descriptor (StatFd), and how many there
  // were.
  struct statx stx{};
  int statxes = 0;

  // The reply: how many, and what it said.
  int replies = 0;
  uint64_t handle = 0;
  bool with_backing_id = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern OpenGhost g_open __asm__("proof_open_ghost");

// Whether this call fails.
bool OpenFails(const void *absl_nonnull name);
void CheckIsOpen(int fd);

// absl::StatusOr<FileDescriptor> as it lies in memory. (The destructor has it
// returned as that is: in memory, not in registers.)
struct RawFd {
  uintptr_t status = 0;
  int fd = -1;
  RawFd() = default;
  RawFd(const RawFd &) = default;
  RawFd(RawFd &&) = default;
  RawFd &operator=(const RawFd &) = default;
  RawFd &operator=(RawFd &&) = default;
  // NOLINTNEXTLINE(modernize-use-equals-default): it must not be trivial.
  ~RawFd() {}
};

// A new open descriptor, or the failure of the call `name`.
RawFd NewFd(const void *absl_nonnull name);

// A statx's answer: any size, link count, mode, blocks and times.
struct statx AnyStatx();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_OPEN_GHOST_H_
