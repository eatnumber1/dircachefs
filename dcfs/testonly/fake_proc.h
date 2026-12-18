// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A /proc made of maps (FakeProc), for the scan for a dead mount's
// writable opens (dcfs/dead_holders.h): what each descriptor's fdinfo and
// FUSE handle say, or the errno each read of it fails with.
#ifndef DCFS_TESTONLY_FAKE_PROC_H_
#define DCFS_TESTONLY_FAKE_PROC_H_

#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/dead_holders.h"
#include "dcfs/status.h"

namespace dcfs {

// A FUSE handle's bytes (fs/fuse/inode.c:fuse_encode_fh): the nodeid's
// halves and the generation.
struct FuseFh {
  uint32_t high;
  uint32_t low;
  uint32_t generation;
};
inline std::string FuseHandleBytes(uint64_t nodeid, uint32_t generation) {
  constexpr int kBitsPerWord = 32;
  FuseFh fh = {.high = static_cast<uint32_t>(nodeid >> kBitsPerWord),
               .low = static_cast<uint32_t>(nodeid),
               .generation = generation};
  return {reinterpret_cast<const char *>(&fh), sizeof(fh)};
}
// FILEID_INO64_GEN.
inline constexpr int kFuseHandleType = 0x81;

// One descriptor as the fake /proc shows it, or the errno each read of it
// fails with. Its link names a path unless the test says otherwise.
struct FakeFd {
  std::string fdinfo;
  int fdinfo_errno = 0;
  int handle_type = kFuseHandleType;
  std::string handle;
  int handle_errno = 0;
  std::string link = "/f";
  int link_errno = 0;
};

// The fdinfo text of a descriptor opened with `flags` on mount `mnt_id`.
inline std::string FdInfoOf(int flags, uint64_t mnt_id) {
  return absl::StrCat("pos:\t0\nflags:\t0", absl::StrFormat("%o", flags),
                      "\nmnt_id:\t", mnt_id, "\nino:\t5\n");
}

// A descriptor opened with `flags` on mount `mnt_id`, of FUSE node
// `nodeid` of `generation`.
inline FakeFd FakeOpen(int flags, uint64_t mnt_id, uint64_t nodeid,
                       uint32_t generation) {
  return FakeFd{.fdinfo = FdInfoOf(flags, mnt_id),
                .handle = FuseHandleBytes(nodeid, generation)};
}

class FakeProc : public ProcReader {
 public:
  absl::StatusOr<std::vector<pid_t>> Pids() const override {
    if (pids_errno != 0) return ErrnoToStatus(pids_errno, "pids");
    std::vector<pid_t> pids = gone;
    pids.reserve(gone.size() + procs.size());
    for (const auto &[pid, fds] : procs) pids.push_back(pid);
    return pids;
  }
  absl::StatusOr<std::vector<int>> Fds(pid_t pid) const override {
    auto it = procs.find(pid);
    if (it == procs.end()) return ErrnoToStatus(ENOENT, "fd");
    std::vector<int> fds;
    fds.reserve(it->second.size());
    for (const auto &[fd, entry] : it->second) fds.push_back(fd);
    return fds;
  }
  absl::StatusOr<std::string> FdLink(pid_t pid, int fd) const override {
    const FakeFd &e = procs.at(pid).at(fd);
    if (e.link_errno != 0) return ErrnoToStatus(e.link_errno, "link");
    return e.link;
  }
  absl::StatusOr<std::string> FdInfoText(pid_t pid, int fd) const override {
    fdinfo_reads.emplace_back(pid, fd);
    const FakeFd &e = procs.at(pid).at(fd);
    if (e.fdinfo_errno != 0) return ErrnoToStatus(e.fdinfo_errno, "fdinfo");
    return e.fdinfo;
  }
  absl::StatusOr<std::pair<int, std::string>> Handle(pid_t pid,
                                                     int fd) const override {
    const FakeFd &e = procs.at(pid).at(fd);
    if (e.handle_errno != 0) return ErrnoToStatus(e.handle_errno, "handle");
    return std::pair<int, std::string>(e.handle_type, e.handle);
  }

  std::map<pid_t, std::map<int, FakeFd>> procs;
  // Listed in /proc, but exited before their descriptors are read.
  std::vector<pid_t> gone;
  int pids_errno = 0;
  // Each FdInfoText call's process and descriptor, in order.
  mutable std::vector<std::pair<pid_t, int>> fdinfo_reads;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FAKE_PROC_H_
