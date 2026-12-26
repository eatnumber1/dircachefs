// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What kernel_facts_test.cc (native) and kernel_facts_passthrough_test.cc (the
// same facts through a dcfs mount) both use: an inotify instance as text, a
// file with a capability, and the access times of a mapping.
#ifndef TEST_QEMU_GUEST_KERNEL_FACTS_FILES_H_
#define TEST_QEMU_GUEST_KERNEL_FACTS_FILES_H_

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/stat.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

// Creates a `size`-byte sparse file at `path` and opens it with `flags` (a
// sparse file has no data pages anywhere, so nothing is cached before the
// test's own I/O). An empty file is not truncated: ftruncate(2) raises
// IN_MODIFY even when it changes nothing (fs/open.c:do_truncate calls
// notify_change, whose fsnotify_change in fs/attr.c turns ATTR_SIZE into
// IN_MODIFY: include/linux/fsnotify.h:fsnotify_change).
inline absl::StatusOr<FileDescriptor> CreateSparse(std::string_view path,
                                                   int flags, size_t size) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(path, O_CREAT | O_EXCL | O_RDWR | flags, 0600));
  if (size > 0) {
    RETURN_IF_ERROR(BackingFtruncate(fd, static_cast<off_t>(size)));
  }
  return fd;
}

// One inotify instance. Events are read after the syscalls that cause them
// have returned: the kernel queues them in those syscalls.
class Notifier {
 public:
  struct Event {
    uint32_t mask;
    uint32_t cookie;
    std::string name;
  };

  static absl::StatusOr<Notifier> Create() {
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::inotify_init1(IN_NONBLOCK));
    return Notifier(std::move(fd));
  }

  absl::Status Watch(std::string_view path, uint32_t mask) {
    return syscalls::inotify_add_watch(fd_, path, mask).status();
  }

  // Everything queued so far, in order.
  absl::StatusOr<std::vector<Event>> Drain() {
    std::vector<Event> events;
    // chosen: a page of events. inotify(7) needs room for one event only.
    alignas(inotify_event) std::array<char, kPage> buf = {};
    for (;;) {
      absl::StatusOr<size_t> n = BackingRead(fd_, buf.data(), buf.size());
      if (!n.ok()) {
        if (StatusToErrno(n.status()) == EAGAIN) return events;
        return n.status();
      }
      std::span<const char> pending = std::span<const char>(buf).first(*n);
      while (!pending.empty()) {
        auto e = Load<inotify_event>(pending);
        std::span<const char> name =
            pending.subspan(sizeof(inotify_event), e.len);
        events.push_back(
            {.mask = e.mask,
             .cookie = e.cookie,
             .name = e.len != 0 ? std::string(name.begin(),
                                              std::ranges::find(name, '\0'))
                                : ""});
        pending = pending.subspan(sizeof(inotify_event) + e.len);
      }
    }
  }

  // Drain(), as text: "create f", "create dir d", "modify f", ...
  absl::StatusOr<std::vector<std::string>> DrainText() {
    ASSIGN_OR_RETURN(std::vector<Event> events, Drain());
    return Text(events);
  }

  static std::vector<std::string> Text(const std::vector<Event> &events) {
    std::vector<std::string> text;
    text.reserve(events.size());
    for (const Event &e : events) text.push_back(Describe(e));
    return text;
  }

 private:
  explicit Notifier(FileDescriptor fd) : fd_(std::move(fd)) {}

  static std::string Describe(const Event &e) {
    struct Kind {
      uint32_t bit;
      std::string_view text;
    };
    static constexpr Kind kKinds[] = {
        {.bit = IN_CREATE, .text = "create"},
        {.bit = IN_DELETE, .text = "delete"},
        {.bit = IN_MODIFY, .text = "modify"},
        {.bit = IN_ATTRIB, .text = "attrib"},
        {.bit = IN_MOVED_FROM, .text = "moved_from"},
        {.bit = IN_MOVED_TO, .text = "moved_to"},
    };
    std::string what = absl::StrFormat("event 0x%x", e.mask);
    for (const Kind &kind : kKinds) {
      if ((e.mask & kind.bit) != 0) {
        what = kind.text;
        break;
      }
    }
    if ((e.mask & IN_ISDIR) != 0) what += " dir";
    return e.name.empty() ? what : absl::StrCat(what, " ", e.name);
  }

  FileDescriptor fd_;
};

// ---------------------------------------------------------------------------
// Access times and mappings
//
// dcfs keeps a written file's attributes unknown until its last FORGET, since
// a MAP_SHARED mapping may outlive the open, and relies on the open-file rule
// alone for the access time a mapping's reads give: a mapping stamps the
// access time once, when it is made (while the file is open), and its page
// faults never do. In Linux v6.12 and v7.3-rc7:
//   mm/filemap.c:generic_file_mmap         file_accessed; the backing
//                                          filesystems' own mmap hooks too
//                                          (fs/ext4/file.c:ext4_file_mmap or
//                                          ext4_file_mmap_prepare,
//                                          fs/xfs/xfs_file.c, fs/btrfs/file.c)
//   fs/backing-file.c:backing_file_mmap    a passthrough mmap is the backing
//                                          file's own (vfs_mmap or call_mmap)
//   mm/filemap.c:filemap_fault             no file_accessed or touch_atime;
//                                          mm/memory.c calls neither
// Every access is made visible: relatime stamps an access time more than a
// day old (fs/inode.c:relatime_need_update), so the test ages it first, as
// strictatime would stamp every access. Natively and through dcfs, where the
// stamp lands on the backing file.
// ---------------------------------------------------------------------------

// Sets `path`'s access time far in the past (more than relatime's day), its
// modification time left.
inline absl::Status AgeAtime(const std::string &path) {
  // chosen: 1970-01-12, older than any test run by far more than a day.
  constexpr time_t kLongAgo = 1000000;
  struct timespec times[2] = {{.tv_sec = kLongAgo, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  return BackingUtimensat(DirFd::kCwd, path, times, 0);
}

// `path`'s access time, in nanoseconds since the epoch.
inline absl::StatusOr<int64_t> AtimeNanos(const std::string &path) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(DirFd::kCwd, path, 0, STATX_ATIME));
  constexpr int64_t kNanos = 1000000000;
  return (stx.stx_atime.tv_sec * kNanos) + stx.stx_atime.tv_nsec;
}

// "ok", or the errno's name.
inline std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// A file at `path` with contents, owned by `uid`:`gid`, of mode `mode`.
inline absl::Status MakeFile(std::string_view path, uid_t uid, gid_t gid,
                             mode_t mode) {
  RETURN_IF_ERROR(WriteFile(path, "test-data\n"));
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, uid, gid, 0));
  return syscalls::chmod(path, mode);
}

// A version 2 file capability granting CAP_NET_RAW (struct vfs_cap_data,
// include/uapi/linux/capability.h).
inline vfs_cap_data FileCapability() {
  vfs_cap_data capability{};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return capability;
}

inline absl::Status SetFileCapability(std::string_view path) {
  vfs_cap_data capability = FileCapability();
  return BackingSetxattr(
      path, "security.capability",
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

// "cap" if `path` carries FileCapability(), else the errno of reading it.
inline std::string Capability(std::string_view path) {
  vfs_cap_data want = FileCapability();
  vfs_cap_data got{};
  absl::StatusOr<size_t> n =
      BackingGetxattr(path, "security.capability", &got, sizeof(got));
  if (!n.ok()) return Result(n.status());
  if (*n == sizeof(want) &&
      std::bit_cast<std::array<char, sizeof(want)>>(got) ==
          std::bit_cast<std::array<char, sizeof(want)>>(want)) {
    return "cap";
  }
  return "another capability";
}

// A mapping of `file` stamps the access time of `backing` (the same file, or
// the one under dcfs) when it is made, and a read through it after the close
// does not. Makes the file.
inline void ExpectOnlyTheMmapStampsTheAtime(const std::string &file,
                                            const std::string &backing) {
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor made, CreateSparse(file, 0, kPage));
  }
  ASSERT_THAT(AgeAtime(backing), ::absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t aged, AtimeNanos(backing));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(file, O_RDWR, 0));
  ASSERT_OK_AND_ASSIGN(void *shared,
                       syscalls::mmap(nullptr, kPage, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, fd, 0));
  ASSERT_OK_AND_ASSIGN(void *priv, syscalls::mmap(nullptr, kPage, PROT_READ,
                                                  MAP_PRIVATE, fd, 0));
  EXPECT_THAT(AtimeNanos(backing),
              ::absl_testing::IsOkAndHolds(::testing::Ne(aged)))
      << "the mmap stamps it";
  ASSERT_THAT(fd.Close(), ::absl_testing::IsOk());
  ASSERT_THAT(AgeAtime(backing), ::absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(aged, AtimeNanos(backing));

  // Reads that fault the page in, through each mapping.
  char read_shared = *static_cast<volatile char *>(shared);
  char read_private = *static_cast<volatile char *>(priv);

  EXPECT_EQ(read_shared, 0);
  EXPECT_EQ(read_private, 0);
  EXPECT_THAT(AtimeNanos(backing), ::absl_testing::IsOkAndHolds(aged));
  ASSERT_THAT(syscalls::munmap(shared, kPage), ::absl_testing::IsOk());
  ASSERT_THAT(syscalls::munmap(priv, kPage), ::absl_testing::IsOk());
  // The control: a read(2) does stamp the aged access time.
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(file, O_RDONLY, 0));
  char c = 1;
  ASSERT_THAT(BackingRead(reader, &c, 1), ::absl_testing::IsOkAndHolds(1));
  EXPECT_THAT(AtimeNanos(backing),
              ::absl_testing::IsOkAndHolds(::testing::Ne(aged)))
      << "a read(2) stamps it";
}

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_FACTS_FILES_H_
