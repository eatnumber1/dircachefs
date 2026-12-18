// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dead_holders.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"

namespace dcfs {
namespace {

// fdinfo prints the flags in octal (fs/proc/fd.c:seq_show).
constexpr int kOctal = 8;
// include/linux/exportfs.h's FILEID_INO64_GEN, fuse_encode_fh's type for a
// handle without its parent.
constexpr int kFileidIno64Gen = 0x81;
// fuse_encode_fh's handle: three 32-bit words.
struct FuseFh {
  uint32_t nodeid_high;
  uint32_t nodeid_low;
  uint32_t generation;
};
constexpr int kBitsPerWord = 32;

// Whether `status` is a normal answer for a descriptor that is not ours:
// the process exited (ENOENT, ESRCH) or closed the descriptor (ENOENT), it
// is a process /proc will not show us (EACCES), or its file is gone from
// its filesystem (ESTALE).
bool Vanished(const absl::Status &status) {
  int err = StatusToErrno(status);
  return err == ENOENT || err == ESRCH || err == EACCES || err == ESTALE;
}

// Logs a read of an entry that failed for another reason than vanishing:
// the scan goes on without it, and an open it would have found is missed.
void SkipEntry(pid_t pid, int fd, std::string_view what,
               const absl::Status &status) {
  if (Vanished(status)) return;
  LOG(WARNING) << "looking for a dead dcfs mount's writable opens: could not "
               << "read the " << what << " of process " << pid
               << "'s descriptor " << fd << ", skipping it: " << status;
}

}  // namespace

absl::StatusOr<FdInfo> ParseFdInfo(std::string_view text) {
  FdInfo info;
  bool have_flags = false;
  bool have_mnt_id = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, absl::MaxSplits(':', 1));
    std::string_view value = absl::StripAsciiWhitespace(kv.second);
    if (kv.first == "flags") {
      uint32_t flags = 0;
      if (!absl::numbers_internal::safe_strtou32_base(value, &flags, kOctal)) {
        return InvalidArgumentErrorBuilder()
               << "fdinfo flags not octal: " << value;
      }
      info.flags = static_cast<int>(flags);
      have_flags = true;
    } else if (kv.first == "mnt_id") {
      if (!absl::SimpleAtoi(value, &info.mnt_id)) {
        return InvalidArgumentErrorBuilder()
               << "fdinfo mnt_id not a number: " << value;
      }
      have_mnt_id = true;
    }
  }
  if (!have_flags || !have_mnt_id) {
    return InvalidArgumentErrorBuilder()
           << "fdinfo without flags or mnt_id: " << text;
  }
  return info;
}

absl::StatusOr<FuseNode> ParseFuseHandle(int handle_type,
                                         std::string_view bytes) {
  if (handle_type != kFileidIno64Gen || bytes.size() != sizeof(FuseFh)) {
    return InvalidArgumentErrorBuilder()
           << "not a FUSE handle: type " << handle_type << ", " << bytes.size()
           << " bytes";
  }
  FuseFh fh{};
  std::memcpy(&fh, bytes.data(), sizeof(fh));
  return FuseNode{
      .nodeid = (static_cast<uint64_t>(fh.nodeid_high) << kBitsPerWord) |
                fh.nodeid_low,
      .generation = fh.generation};
}

namespace {

// The writable open on one of `mounts` that process `pid`'s descriptor `fd`
// is, or nullopt (another open, or one whose reads failed: SkipEntry).
std::optional<DeadHolder> HolderAt(const ProcReader &proc,
                                   std::span<const HeldMount> mounts, pid_t pid,
                                   int fd) {
  // Only a file reached by a path can be on a FUSE mount, and only its
  // fdinfo is read (dead_holders.h, F1584). ENAMETOOLONG is d_path's answer
  // for a path of PATH_MAX bytes or more (fs/d_path.c:extract_string,
  // Linux v7.3; an anonymous file's name is short), so that is a path too.
  absl::StatusOr<std::string> link = proc.FdLink(pid, fd);
  if (!link.ok() && StatusToErrno(link.status()) != ENAMETOOLONG) {
    SkipEntry(pid, fd, "link", link.status());
    return std::nullopt;
  }
  if (link.ok() && !absl::StartsWith(*link, "/")) return std::nullopt;
  absl::StatusOr<std::string> text = proc.FdInfoText(pid, fd);
  if (!text.ok()) {
    SkipEntry(pid, fd, "fdinfo", text.status());
    return std::nullopt;
  }
  absl::StatusOr<FdInfo> info = ParseFdInfo(*text);
  if (!info.ok()) {
    SkipEntry(pid, fd, "fdinfo", info.status());
    return std::nullopt;
  }
  if ((info->flags & O_ACCMODE) == O_RDONLY) return std::nullopt;
  if (!absl::c_any_of(mounts, [&](const HeldMount &m) {
        return m.mount_id == info->mnt_id;
      })) {
    return std::nullopt;
  }
  absl::StatusOr<std::pair<int, std::string>> handle = proc.Handle(pid, fd);
  absl::StatusOr<FuseNode> node =
      handle.ok() ? ParseFuseHandle(handle->first, handle->second)
                  : absl::StatusOr<FuseNode>(handle.status());
  if (!node.ok()) {
    SkipEntry(pid, fd, "handle", node.status());
    return std::nullopt;
  }
  return DeadHolder{.pid = pid, .fd = fd, .node = *node};
}

}  // namespace

absl::StatusOr<std::vector<DeadHolder>> FindDeadHolders(
    const ProcReader &proc, std::span<const HeldMount> mounts) {
  std::vector<DeadHolder> found;
  if (mounts.empty()) return found;
  ASSIGN_OR_RETURN(std::vector<pid_t> pids, proc.Pids());
  for (pid_t pid : pids) {
    absl::StatusOr<std::vector<int>> fds = proc.Fds(pid);
    if (!fds.ok()) {
      SkipEntry(pid, -1, "descriptors", fds.status());
      continue;
    }
    for (int fd : *fds) {
      if (std::optional<DeadHolder> holder = HolderAt(proc, mounts, pid, fd)) {
        found.push_back(*holder);
      }
    }
  }
  return found;
}

}  // namespace dcfs
