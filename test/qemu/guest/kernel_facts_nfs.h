// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_KERNEL_FACTS_NFS_H_
#define TEST_QEMU_GUEST_KERNEL_FACTS_NFS_H_

// What the NFS kernel-facts tests, nfs_backing_test and nfs_test share: the
// guest's NFS server stack, and the parts of a mount's block of
// /proc/self/mountstats they read.

#include <fcntl.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {

// The client's per-operation call counts for one mount, by operation name
// ("OPEN", "REMOVE", ...), from /proc/self/mountstats.
using OpCounts = absl::btree_map<std::string, uint64_t>;

// The lines of the block of /proc/self/mountstats for the NFS mount whose
// mount point (as this process sees it) is `mount_point`: its "device" line
// and the lines under it. Another mount on the same path (one above it, or a
// bind of it elsewhere) is not this block. NotFound if the namespace has no
// such mount.
inline absl::StatusOr<std::vector<std::string>> MountBlockIn(
    std::string_view text, std::string_view mount_point) {
  std::string marker =
      absl::StrCat(" mounted on ", mount_point, " with fstype nfs");
  std::vector<std::string> block;
  bool in_block = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (absl::StartsWith(line, "device ")) {
      if (in_block) break;
      in_block = absl::StrContains(line, marker);
    }
    if (in_block) block.emplace_back(line);
  }
  if (block.empty()) {
    return NotFoundErrorBuilder()
           << "no mount of " << mount_point << " in mountstats";
  }
  return block;
}

inline absl::StatusOr<std::vector<std::string>> MountBlock(
    std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString("/proc/self/mountstats"));
  return MountBlockIn(text, mount_point);
}

// The event counters of the block, in the order of enum nfs_stat_eventcounters
// (include/linux/nfs_iostat.h, the same in Linux 6.12, 6.18 and 7.3): the
// line "events:" of a block of statvers=1.1 holds one number for each of the
// __NFSIOS_COUNTSMAX = 27 enumerators, summed over the CPUs
// (fs/nfs/super.c:nfs_show_stats). NFSIOS_SILLYRENAME is the 22nd, index 21,
// which nfs_sillyrename raises first of all (fs/nfs/unlink.c).
constexpr size_t kEventCounters = 27;
constexpr size_t kSillyRenameIndex = 21;

inline absl::StatusOr<std::vector<uint64_t>> MountEventsOf(
    const std::vector<std::string> &block) {
  RET_CHECK(absl::StrContains(block.front(), " statvers=1.1")) << block.front();
  for (const std::string &line : block) {
    std::string_view stripped = absl::StripAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&stripped, "events:")) continue;
    std::vector<uint64_t> events;
    for (std::string_view word :
         absl::StrSplit(stripped, ' ', absl::SkipEmpty())) {
      uint64_t value = 0;
      RET_CHECK(absl::SimpleAtoi(word, &value)) << line;
      events.push_back(value);
    }
    RET_CHECK_EQ(events.size(), kEventCounters) << line;
    return events;
  }
  return NotFoundErrorBuilder() << "no events line in " << block.front();
}

inline absl::StatusOr<std::vector<uint64_t>> MountEvents(
    std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::vector<std::string> block, MountBlock(mount_point));
  return MountEventsOf(block);
}

// The client's count of silly renames of the mount.
inline absl::StatusOr<uint64_t> SillyRenames(std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::vector<uint64_t> events, MountEvents(mount_point));
  return events[kSillyRenameIndex];
}

// The count of silly renames in the block of `mount_point` of the mountstats
// file open on `stats`, read whole from offset 0 with pread: the file shows
// the mounts of the namespace and the root it was opened with, as they are at
// each read.
inline absl::StatusOr<std::string> ReadAllFrom(const FileDescriptor &fd) {
  constexpr size_t kChunk = size_t{64} * 1024;
  std::string text;
  while (true) {
    std::string chunk(kChunk, '\0');
    ASSIGN_OR_RETURN(size_t n, BackingPread(fd, chunk.data(), chunk.size(),
                                            static_cast<off_t>(text.size())));
    if (n == 0) return text;
    text.append(chunk, 0, n);
  }
}

inline absl::StatusOr<uint64_t> SillyRenamesThrough(
    const FileDescriptor &stats, std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::string text, ReadAllFrom(stats));
  ASSIGN_OR_RETURN(std::vector<std::string> block,
                   MountBlockIn(text, mount_point));
  ASSIGN_OR_RETURN(std::vector<uint64_t> events, MountEventsOf(block));
  return events[kSillyRenameIndex];
}

// A file handle of an object (name_to_handle_at), with the storage the
// kernel needs for the variable-length struct file_handle.
class Handle {
 public:
  static absl::StatusOr<Handle> Of(std::string_view path) {
    Handle handle;
    handle.storage_.resize(sizeof(file_handle) + MAX_HANDLE_SZ);
    file_handle *fh = handle.get();
    fh->handle_bytes = MAX_HANDLE_SZ;
    int mount_id = 0;
    RETURN_IF_ERROR(BackingNameToHandleAt(DirFd::Cwd(), path, *fh, mount_id));
    return handle;
  }

  // The handle of the object `fd` (any descriptor, O_PATH too) is on.
  static absl::StatusOr<Handle> OfDescriptor(const FileDescriptor &fd) {
    Handle handle;
    handle.storage_.resize(sizeof(file_handle) + MAX_HANDLE_SZ);
    file_handle *fh = handle.get();
    fh->handle_bytes = MAX_HANDLE_SZ;
    int mount_id = 0;
    RETURN_IF_ERROR(
        BackingNameToHandleAt(fd, "", *fh, mount_id, AT_EMPTY_PATH));
    return handle;
  }

  // Whether both are the same bytes of the same type.
  bool SameBytes(const Handle &other) const {
    const auto *mine = reinterpret_cast<const file_handle *>(
        std::to_address(storage_.begin()));
    const auto *theirs = reinterpret_cast<const file_handle *>(
        std::to_address(other.storage_.begin()));
    return mine->handle_type == theirs->handle_type &&
           std::ranges::equal(SpanOf(mine->f_handle, mine->handle_bytes),
                              SpanOf(theirs->f_handle, theirs->handle_bytes));
  }

  int Type() const {
    return reinterpret_cast<const file_handle *>(
               std::to_address(storage_.begin()))
        ->handle_type;
  }
  // The handle's own bytes.
  std::string_view Bytes() const {
    const auto *fh = reinterpret_cast<const file_handle *>(
        std::to_address(storage_.begin()));
    return {reinterpret_cast<const char *>(fh->f_handle), fh->handle_bytes};
  }

  // open_by_handle_at on a mount: `mount_fd` is an open (not O_PATH)
  // descriptor of the mount's root, which the call resolves the mount by
  // (fs/fhandle.c:get_path_from_fd).
  absl::StatusOr<FileDescriptor> Open(const FileDescriptor &mount_fd,
                                      int flags) const {
    return BackingOpenByHandleAt(mount_fd,
                                 *reinterpret_cast<const file_handle *>(
                                     std::to_address(storage_.begin())),
                                 flags);
  }

 private:
  Handle() = default;
  file_handle *absl_nonnull get() {
    return reinterpret_cast<file_handle *>(std::to_address(storage_.begin()));
  }
  std::vector<uint8_t> storage_;
};

// The guest's NFS server and the userland it needs, for the whole test
// binary: the Debian image entered, rpcbind, idmapd, nfsd and mountd running,
// as Cthon04Test::StartServer leaves them (its comments say why each).
// rpc.statd is not started: no case here locks.
class NfsStack {
 public:
  static absl::StatusOr<std::unique_ptr<NfsStack> absl_nonnull> Start() {
    std::unique_ptr<NfsStack> stack(new NfsStack());
    RETURN_IF_ERROR(stack->StartDaemons());
    return stack;
  }

  // NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
  ~NfsStack() {
    if (nfsd_started_) {
      // Whatever a client of a failed case still holds dirty goes to the
      // server while it runs: the guest's own sync at its end would wait
      // for a server that is gone.
      EXPECT_THAT(InDebian({"/bin/sync"}), IsOk());
      EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-ua"}), IsOk());
      EXPECT_THAT(InDebian({"/usr/sbin/rpc.nfsd", "0"}), IsOk());
    }
  }
  NfsStack(const NfsStack &) = delete;
  NfsStack &operator=(const NfsStack &) = delete;
  NfsStack(NfsStack &&) = delete;
  NfsStack &operator=(NfsStack &&) = delete;

  // Stops nfsd's threads and starts them again: a server restart. The
  // exports stay (the kernel keeps them until mountd or exportfs removes
  // them), so every client's handles are valid again afterwards.
  absl::Status RestartNfsd() {
    RETURN_IF_ERROR(StopNfsdThreads());
    return StartThreads();
  }

  // The two halves of a restart, for a case that does something between: the
  // server's own caches dropped, say.
  absl::Status StopNfsdThreads() {
    RETURN_IF_ERROR(InDebian({"/usr/sbin/rpc.nfsd", "0"}));
    nfsd_started_ = false;
    return absl::OkStatus();
  }
  absl::Status StartNfsdThreads() { return StartThreads(); }

 private:
  NfsStack() = default;

  absl::Status StartThreads() {
    RETURN_IF_ERROR(StartNfsd({std::string(kChroot), std::string(kDebian),
                               "/usr/sbin/rpc.nfsd"},
                              NfsVersion::kV3AndV4)
                        .status());
    nfsd_started_ = true;
    return absl::OkStatus();
  }

  absl::Status StartDaemons() {
    RETURN_IF_ERROR(EnterDebian());
    RETURN_IF_ERROR(AddRpcUser());
    RETURN_IF_ERROR(
        BackingMount("nfsd", Outside("/proc/fs/nfsd"), "nfsd", 0, nullptr));
    RETURN_IF_ERROR(Mkdir(Outside(kRpcPipefs)));
    RETURN_IF_ERROR(
        BackingMount("sunrpc", Outside(kRpcPipefs), "rpc_pipefs", 0, nullptr));
    ASSIGN_OR_RETURN(rpcbind_, StartRpcbind());
    ASSIGN_OR_RETURN(idmapd_,
                     Background::Start({"/usr/sbin/rpc.idmapd", "-f"}));
    RETURN_IF_ERROR(StartThreads());
    // SIGKILL: Cthon04Test::StartMountd says why (mountd's SIGTERM handler
    // can hang while it starts).
    ASSIGN_OR_RETURN(
        mountd_, Background::Start(Command("/usr/sbin/rpc.mountd",
                                           RpcMountdArgs(NfsVersion::kV3AndV4)),
                                   SIGKILL));
    return absl::OkStatus();
  }

  std::unique_ptr<Background> absl_nullable rpcbind_;
  std::unique_ptr<Background> absl_nullable idmapd_;
  std::unique_ptr<Background> absl_nullable mountd_;
  bool nfsd_started_ = false;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_FACTS_NFS_H_
