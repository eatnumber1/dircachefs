// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a retry of refused deletes (dcfs/pending_deletes.cc) calls, for
// harness_retry_deletes.cc: the statx, during which another request does
// anything that it may, the read of the row and the guard of mutations.

#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/pending_deletes.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/retry_ghost.h"

namespace dcfs {

RetryGhost g_retry;

namespace {

uint32_t BitOf(int fd) { return uint32_t{1} << static_cast<unsigned>(fd); }

// A link: its mutation begins, and may have ended; the object has the name from
// some time between on, and the link calls Drop after that, before the end. One
// whose row is gone gets it back under its number (DirCacheFS::LinkRemoved),
// and its mutation has ended by then.
void AnotherLinks() {
  g_retry.changed = true;
  if (!g_retry.row) {
    g_retry.named = g_retry.row = true;
    return;
  }
  // The kernel has one link of an object at a time: one in flight is that one.
  bool fails = !g_retry.named && Either("link-fails");
  g_retry.changing = Either("link-in-flight");
  if (fails) return;
  g_retry.named = true;
  if (!g_retry.changing || Either("link-noted")) {
    g_retry.deletes->Drop(kRetried);
  }
}

// Another Retry, whose reads are over: it moves an unread object to the refused
// ones, and the row goes with both, or is refused again.
void AnotherRetries() {
  PendingDeletes &deletes = *g_retry.deletes;
  // (One whose descriptor a request has is that one's.)
  if (auto unread = UnreadOf(deletes).find(kRetried);
      unread != UnreadOf(deletes).end() && unread->second.valid()) {
    HeldFd held(std::move(unread->second));
    UnreadOf(deletes).erase(unread);
    deletes.NoteRefused(kRetried, std::move(held));
  }
  if (Either("refused-to-another")) return;
  g_retry.row = false;
  deletes.Drop(kRetried);
}

// Whether it comes at this read: as the case says, or else either.
bool Comes(bool FirstRead::*what, const void *absl_nonnull name) {
  return g_retry.first.has_value() ? (*g_retry.first).*what : Either(name);
}

// What other requests do while the statx waits for the disk.
void Meanwhile() {
  const FirstRead first = g_retry.first.value_or(FirstRead());
  bool somebody = first.retries || first.links || first.opens;
  if (!somebody && Either("nobody-else")) return;
  g_retry.met_another = true;
  bool retries = !g_retry.named && !g_retry.changing && !g_retry.open;
  if (retries && Comes(&FirstRead::retries, "another-retries")) {
    AnotherRetries();
  }
  if (!g_retry.directory && Comes(&FirstRead::links, "another-links")) {
    AnotherLinks();
  }
  if (Comes(&FirstRead::opens, "another-opens")) g_retry.open = true;
  if (Either("another-forgets")) {
    g_retry.forgotten = true;
    g_retry.deletes->Forgotten(kRetried);
  }
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// absl::StatusOr<FileDescriptor>.
Raw<int> OpenObject() __asm__("proof_open_object");
Raw<int> OpenObject() {
  int fd = g_retry.next_fd++;
  g_retry.fds |= BitOf(fd);
  return {Inlined(0), fd};
}
// Its argument stops owning the number (bedrock/syscalls.h).
absl::Status CloseObject(int &fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseObject(int &fd) {
  Check((g_retry.fds & BitOf(fd)) != 0, "closed-twice");
  g_retry.fds &= ~BitOf(fd);
  fd = -1;
  return absl::OkStatus();
}

struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx StatObject(Context &, Request &, const int &fd) __asm__(
    "_ZN4dcfs6StatFdERNS_7ContextERNS_7RequestERKN7bedrock14FileDescripto"
    "rE");
RawStatx StatObject(Context &, Request &, const int &fd) {
  Check(fd >= 0, "read-through-no-descriptor");
  Assume(fd >= 0);
  uint32_t bit = BitOf(fd);
  Check((g_retry.fds & bit) != 0, "read-through-a-closed-descriptor");
  RawStatx raw = {.status = Inlined(0), .value = {}};
  raw.value.stx_mode = g_retry.directory ? S_IFDIR : S_IFREG;
  // A directory's count may be any.
  raw.value.stx_nlink = g_retry.directory ? Any32("links") : 0;
  if (g_retry.named) raw.value.stx_nlink = 1;
  if (Comes(&FirstRead::fails, "statx-fails")) {
    ++g_retry.unread;
    raw.status = Inlined(AnyErrno());
  }
  Meanwhile();
  g_retry.first.reset();
  Check((g_retry.fds & bit) != 0, "closed-during-the-read");
  return raw;
}

struct RawRow {
  uintptr_t status;
  CachedAttr value;
};
RawRow RowRead(Context &,
               InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawRow RowRead(Context &, InodeId id) {
  Check(id == kRetried, "row-inode");
  RawRow raw = {.status = Inlined(0), .value = {}};
  if (Either("row-unread")) {
    g_retry.row_unread = true;
    raw.status = Inlined(AnyDatabaseError());
  }
  raw.value.fuse_gen = g_retry.own_row ? 1 : 2;
  return raw;
}
// NOLINTEND(misc-use-internal-linkage)

CacheFill BeginFill(const Context &) {
  g_retry.changed = false;
  return {};
}
bool NoMutationSince(const Context &, CacheFill, InodeId id) {
  Check(id == kRetried, "guard-inode");
  return !g_retry.changing && !g_retry.changed;
}

void LogPhase3Failure(std::string_view, const absl::Status &status) {
  if (!status.ok()) ++g_retry.told;
}

}  // namespace dcfs
