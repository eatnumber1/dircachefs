// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a stop (harness_stop.cc) needs beside open_stubs.cc: the
// question whether a file is open, the write errors, the last reader's record,
// and the last steps of DESTROY that are not about opens. Each stub is the
// contract of the function it is linked over: any answer that it may give,
// failures included.
#include <linux/stat.h>

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/stop_ghost.h"

namespace dcfs {

StopGhost g_stop;

namespace {

uint32_t BitOf(int fd) { return uint32_t{1} << static_cast<unsigned>(fd); }

bool IsPathOnly(int fd) { return (g_open.kernel.path_only & BitOf(fd)) != 0; }

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// std::sort of the ids and of the handles of the tables (SortedKeys), each of
// which has one at most. (libc++'s own makes pointers before the first element
// of so short a range, which it does not use and crux objects to.)
void SortIds(const int64_t *absl_nonnull first, const int64_t *absl_nonnull last, std::ptrdiff_t, bool) __asm__(
    "_ZNSt3__111__introsortB9nqn230108INS_17_ClassicAlgPolicyENS_6ranges"
    "4lessEPlLb1EEEvT1_S5_T0_NS_15iterator_traitsIS5_E15difference_typeEb");
void SortIds(const int64_t *absl_nonnull first,
             const int64_t *absl_nonnull last, std::ptrdiff_t, bool) {
  Check(last - first <= 1, "more-than-one-to-sort");
}
void SortHandles(const uint64_t *absl_nonnull first, const uint64_t *absl_nonnull last, std::ptrdiff_t, bool) __asm__(
    "_ZNSt3__111__introsortB9nqn230108INS_17_ClassicAlgPolicyENS_6ranges"
    "4lessEPmLb1EEEvT1_S5_T0_NS_15iterator_traitsIS5_E15difference_typeEb");
void SortHandles(const uint64_t *absl_nonnull first,
                 const uint64_t *absl_nonnull last, std::ptrdiff_t, bool) {
  Check(last - first <= 1, "more-than-one-to-sort");
}

RawFd OpenTheReader(const int &path_fd) __asm__(
    "_ZN4dcfs9OpenToAskERKN7bedrock14FileDescriptorE");
RawFd OpenTheReader(const int &path_fd) {
  CheckIsOpen(path_fd);
  Check(IsPathOnly(path_fd), "asked-of-an-open-file");
  RawFd raw = NewFd("open-to-ask");
  if (raw.fd >= 0) {
    g_stop.reader_made = true;
    g_stop.reader = BitOf(raw.fd);
  } else {
    g_stop.reader_failed = true;
  }
  return raw;
}

// The kernel grants the lease only if the reader is the file's one open file,
// of dcfs's own too. What a program has open through a registration that lasts
// is not dcfs's to close, and one of an open that had none is not the file's.
absl::StatusOr<bool> NoOther(const int &reader) __asm__(
    "_ZN4dcfs16NoOpenFileBesideERKN7bedrock14FileDescriptorE");
absl::StatusOr<bool> NoOther(const int &reader) {
  Check(BitOf(reader) == g_stop.reader, "asked-of-another-file");
  Check(!g_open.kernel.registered, "asked-while-registered");
  uint32_t open = g_open.kernel.fds & ~g_open.kernel.path_only;
  Check((open & ~g_stop.reader & ~g_stop.own_fd) == 0,
        "asked-beside-its-own-open-file");
  g_stop.asked = true;
  if (OpenFails("lease")) return AnyErrno();
  g_stop.none_left = open == g_stop.reader && Either("none-left");
  return g_stop.none_left;
}

absl::Status Unheard(Context &, const int &fd) __asm__(
    "_ZN4dcfs17UnheardWriteErrorERNS_7ContextERKN7bedrock14FileDescriptorE");
absl::Status Unheard(Context &, const int &fd) {
  CheckIsOpen(fd);
  // An O_PATH descriptor is told of nothing.
  Check(!IsPathOnly(fd), "heard-of-a-path");
  Check(g_stop.mount_gone || g_stop.reader_made || g_stop.reader_failed,
        "heard-before-the-reader-is-there");
  ++g_stop.heard;
  if (BitOf(fd) == g_stop.reader) {
    ++g_stop.heard_of_reader;
    Check(g_stop.none_left, "heard-of-the-reader-too-early");
  }
  if (!Either("unheard")) return absl::OkStatus();
  ++g_stop.failed_writes;
  return AnyErrno();
}

// What harness_release_record.cc proves of it.
absl::Status
RecordReleased(Context &ctx, InodeId id, const int &fd, bool written, bool, struct statx *absl_nullable fetched) __asm__(
    "_ZN4dcfs17FillReleasedAttrsERNS_7ContextElRKN7bedrock14FileDescriptorE"
    "bbP5statx");
absl::Status RecordReleased(Context &ctx, InodeId id, const int &fd,
                            bool written, bool,
                            struct statx *absl_nullable fetched) {
  Check(id == g_open.id, "record-inode");
  CheckIsOpen(fd);
  Check(!ctx.open_for_write->contains(id), "record-while-open-for-writing");
  ++g_stop.records;
  if (!OpenFails("statx-of-record") && fetched != nullptr) {
    *fetched = AnyStatx();
  }
  if (!g_open.exists) return absl::OkStatus();
  if (OpenFails("record")) {
    g_stop.record_failed = true;
    return AnyErrno();
  }
  if (!written) g_open.held = false;
  return absl::OkStatus();
}

// NOLINTEND(misc-use-internal-linkage)

void NoteWriteError(Context &, InodeId, int) {
  Check(false, "error-noted-after-the-last-open");
}
void WarnUncached(Context &, InodeId, const absl::Status &, std::string_view) {}

// A written file that no open holds may end its hold: the row goes, and the
// descriptor.
void DirCacheFS::EndHoldsNothingCanStoreTo() {
  Check(g_stop.steps == 0, "order");
  if (g_stop.steps++ > 0) return;
  g_stop.found = {
      .ask_failed = g_open.reopen_failed || g_stop.reader_failed,
      .hold_failed = g_stop.record_failed || g_open.reconcile_failed,
      .writes_ended = g_open.writes_ended,
      .open_files = OpenFilesHeld(*this).contains(kId),
      .removed = RemovedObjects(*this).Contains(kId),
      .written = Written(*this).Contains(kId),
      .written_holds = Written(*this).Holds(kId),
      .hold_row = g_open.held};
  if (g_stop.found.open_files || !g_stop.found.written_holds) return;
  if (Either("ended")) {
    Written(*this).Take(kId);
    g_open.held = false;
  }
}
// NOLINTNEXTLINE(readability-convert-member-functions-to-static): it is dcfs's.
void DirCacheFS::RetryRefusedDeletes() { Check(g_stop.steps++ == 1, "order"); }
// The record goes. An object that a link named, and that has no row, gets one
// with a written hold, unless that fails; one that has a row, or whose row
// cannot be read, is a written file (RecordNamedRow).
void DirCacheFS::ForgetEveryRecord() {
  Check(g_stop.steps++ == 2, "order");
  auto record = RemovedObjects(*this).Find(kId);
  if (record == RemovedObjects(*this).end()) return;
  bool named = record->second.named ||
               RemovedObjects(*this).identities().Reinstated(kId);
  if (named && (g_open.exists || Either("row-unread"))) {
    Written(*this).Add(kId);
  } else if (named && !Either("not-given-back")) {
    g_open.exists = g_open.held = true;
    g_open.held_as_open = false;
  }
  RemovedObjects(*this).Erase(kId);
}

}  // namespace dcfs
