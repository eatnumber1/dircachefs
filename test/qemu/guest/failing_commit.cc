// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/failing_commit.h"

#include <fcntl.h>
#include <linux/fs.h>
#include <sys/types.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/dm_device.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

constexpr size_t kPage = 4096;
constexpr uint64_t kSectorsPerPage = kPage / 512;

// The disk's sector that the first block of the file `path` begins at.
absl::StatusOr<uint64_t> SectorOf(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  int block = 0;  // In: the file's; out: the file system's, 0 for a hole.
  RETURN_IF_ERROR(BackingIoctl<FIBMAP>(file, &block).status());
  RET_CHECK_GT(block, 0) << path;
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(file));
  RET_CHECK_EQ(static_cast<size_t>(st.st_blksize), kPage);
  return static_cast<uint64_t>(block) * kSectorsPerPage;
}

// A sync under way on a thread of its own.
struct Syncing {
  std::atomic<pid_t> thread = 0;
  std::atomic<bool> done = false;
  int error = 0;  // `sync`'s errno, once done
};

void Sync(Syncing &syncing, absl::FunctionRef<absl::Status()> sync) {
  syncing.thread = syscalls::gettid();
  syncing.error = StatusToErrno(sync());
  syncing.done = true;
}

// Waits until the thread sleeps: a syncfs for the server's answer, a request to
// dcfs for dcfs's. Or until it is done. (Asked again and again: nothing tells
// of either.) It yields between the asks: on one CPU under time travel (UML),
// no tick takes the CPU from a loop, and the thread would never run.
absl::Status WaitUntilAsleep(const Syncing &syncing) {
  constexpr std::string_view kState = ") ";
  while (!syncing.done) {
    std::this_thread::yield();
    if (syncing.thread == 0) continue;
    ASSIGN_OR_RETURN(std::string stat,
                     ReadFileToString(absl::StrCat(
                         "/proc/self/task/", syncing.thread.load(), "/stat")));
    size_t state = stat.rfind(kState);
    RET_CHECK(state != std::string::npos) << stat;
    if (stat[state + kState.size()] != 'R') break;
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<int> FailTheCommitUnder(const ServedDisk &server,
                                       const std::string &served,
                                       const FileDescriptor &writer,
                                       const FileDescriptor &on_client,
                                       absl::FunctionRef<absl::Status()> sync) {
  ASSIGN_OR_RETURN(uint64_t sector, SectorOf(served));
  RETURN_IF_ERROR(server.disk.Suspend());
  absl::Cleanup resume = [&] {
    if (absl::Status s = server.disk.Resume(); !s.ok()) LOG(ERROR) << s;
  };
  // A write(2), not a store: the client may write the page of a store's fault
  // before the store has landed, which then waits for that COMMIT
  // (fs/nfs/write.c:nfs_lock_and_join_requests, Linux v6.18).
  // Read, not pinned: a store would wait for the disk that is held here
  std::string page(kPage, 'x');
  ASSIGN_OR_RETURN(size_t written,
                   BackingPwrite(writer, page.data(), page.size(), 0));
  RET_CHECK_EQ(written, page.size());
  // Two calls: one that writes and waits asks for a WRITE that is stable
  // (fs/nfs/write.c:wb_priority), which would wait for the disk.
  // Read, not pinned: the same
  for (unsigned step : {unsigned{SYNC_FILE_RANGE_WRITE},
                        unsigned{SYNC_FILE_RANGE_WAIT_BEFORE}}) {
    RETURN_IF_ERROR(BackingSyncFileRange(on_client, 0, 0, step));
  }

  Syncing syncing;
  std::thread thread(Sync, std::ref(syncing), sync);
  absl::Status asleep = WaitUntilAsleep(syncing);
  std::move(resume).Cancel();
  std::string linear = absl::StrCat(server.backing, " ");
  uint64_t after = sector + kSectorsPerPage;
  absl::Status refusing = server.disk.Switch(
      {{.sectors = sector, .type = "linear", .params = linear + "0"},
       {.sectors = kSectorsPerPage, .type = "error"},
       {.sectors = server.sectors - after,
        .type = "linear",
        .params = absl::StrCat(linear, after)}});
  thread.join();
  RETURN_IF_ERROR(asleep);
  RETURN_IF_ERROR(refusing);
  return syncing.error;
}

}  // namespace dcfs
