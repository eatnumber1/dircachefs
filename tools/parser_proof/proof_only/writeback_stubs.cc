// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calls on the kernel's writeback settings and on the queue of their events
// for harness_writeback.cc. Each checks what it is asked for, and one of them
// fails if the harness says so (writeback_ghost.h).
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/writeback_ghost.h"

namespace dcfs {

WritebackGhost g_writeback;

namespace {

constexpr int kQueue = 100;      // the inotify descriptor
constexpr int kFirstFile = 101;  // the first setting's file

constexpr std::array<std::string_view, kSettingFiles> kPaths = {
    "/proc/sys/vm/dirty_writeback_centisecs",
    "/proc/sys/vm/dirty_expire_centisecs",
    "/proc/sys/vm/dirtytime_expire_seconds"};

// (A FileDescriptor is its number, which only bedrock may ask for.)
int NumberOf(const FileDescriptor &fd) {
  static_assert(sizeof(fd) == sizeof(int));
  return *reinterpret_cast<const int *>(&fd);
}
FileDescriptor Numbered(int number) {
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}

// The setting whose file has the path.
size_t SettingAt(std::string_view path) {
  for (size_t which = 0; which < kPaths.size(); ++which) {
    if (path == kPaths[which]) return which;
  }
  Check(false, "another-path");
  return 0;
}

bool Fails() { return g_writeback.calls++ == g_writeback.fails; }

}  // namespace

// The linker resolves these names, as the symbols they override (the `__asm__`
// of each), and each returns the type that its symbol returns.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view)

// Its argument stops owning the number (bedrock/syscalls.h).
absl::Status CloseFd(int &fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseFd(int &fd) {
  fd = -1;
  return absl::OkStatus();
}

// absl::FormatDuration, for a line of the log.
std::string DurationText(absl::Duration) __asm__(
    "_ZN4absl12lts_2026081714FormatDurationENS0_8DurationE");
std::string DurationText(absl::Duration) { return {}; }
// absl::CEscape, for the text of an error: how long that is depends on the byte
// that is wrong, and crux would follow each length.
std::string EscapedText(std::string_view) __asm__(
    "_ZN4absl12lts_202608177CEscapeENSt3__117basic_string_viewIcNS1_11char_"
    "traitsIcEEEE");
std::string EscapedText(std::string_view) { return {}; }

absl::StatusOr<FileDescriptor> OpenQueue(int flags) __asm__(
    "_ZN7bedrock8syscalls13inotify_init1Ei");
absl::StatusOr<FileDescriptor> OpenQueue(int flags) {
  Check(flags == IN_NONBLOCK, "a-queue-that-waits");
  if (Fails()) return ErrnoToStatus(EMFILE, "");
  return Numbered(kQueue);
}

absl::StatusOr<int>
AddWatch(const FileDescriptor &fd, std::string_view path, uint32_t mask) __asm__(
    "_ZN7bedrock8syscalls17inotify_add_watchERKNS_"
    "14FileDescriptorENSt3__117basic_string_viewIcNS4_"
    "11char_traitsIcEEEEj");
absl::StatusOr<int> AddWatch(const FileDescriptor &fd, std::string_view path,
                             uint32_t mask) {
  Check(NumberOf(fd) == kQueue && mask == IN_MODIFY, "another-watch");
  if (Fails()) return ErrnoToStatus(ENOSPC, "");
  size_t which = SettingAt(path);
  g_writeback.watched.at(which) = true;
  return WatchOf(which);
}
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)

}  // namespace dcfs

namespace bedrock {

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dir, std::string_view path,
                                             int flags, mode_t) {
  dcfs::Check(dir.descriptor() == nullptr && flags == O_RDONLY, "another-open");
  if (dcfs::Fails()) return ErrnoToStatus(EACCES, "");
  return dcfs::Numbered(dcfs::kFirstFile +
                        static_cast<int>(dcfs::SettingAt(path)));
}

// From the file's start, into a buffer that has room for all of it.
absl::StatusOr<size_t> BackingPread(const FileDescriptor &fd,
                                    void *absl_nonnull buf, size_t count,
                                    off_t offset) {
  auto which = static_cast<size_t>(dcfs::NumberOf(fd) - dcfs::kFirstFile);
  dcfs::Check(which < dcfs::kSettingFiles && offset == 0, "another-read");
  dcfs::Check(dcfs::g_writeback.watched.at(which), "read-before-the-watch");
  ++dcfs::g_writeback.reads.at(which);
  if (dcfs::Fails()) return ErrnoToStatus(EIO, "");
  std::string_view text = dcfs::g_writeback.texts.at(which).view();
  dcfs::Check(count >= text.size(), "no-room");
  std::span<char> to = SpanOf(static_cast<char *>(buf), count);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < text.size(); ++i) to[i] = text[i];
  return text.size();
}

// The next events of the queue, one after another, and nothing after them.
absl::StatusOr<size_t> BackingRead(const FileDescriptor &fd,
                                   void *absl_nonnull buf, size_t count) {
  dcfs::Check(dcfs::NumberOf(fd) == dcfs::kQueue, "another-queue");
  if (dcfs::Fails()) return ErrnoToStatus(EIO, "");
  dcfs::WritebackGhost &queue = dcfs::g_writeback;
  if (queue.taken == queue.queued) return ErrnoToStatus(EAGAIN, "");
  std::span<char> to = SpanOf(static_cast<char *>(buf), count);
  size_t at = 0;
  for (size_t i = 0; i < queue.each_read && queue.taken < queue.queued; ++i) {
    const dcfs::QueuedEvent &event = queue.events.at(queue.taken++);
    auto *record = reinterpret_cast<struct inotify_event *>(&to[at]);
    record->wd = event.watch;
    record->mask = event.mask;
    record->cookie = 0;
    record->len = event.name_bytes;
    at += sizeof(struct inotify_event);
    // A name that, taken for an event, would be one of the first setting's.
    for (uint32_t j = 0; j < event.name_bytes; ++j) {
      to[at++] = static_cast<char>(j == 0 ? dcfs::WatchOf(0) : 0);
    }
  }
  return at;
}

}  // namespace bedrock
