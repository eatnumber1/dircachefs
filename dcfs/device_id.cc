// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/device_id.h"

#include <linux/fs.h>
#include <sys/statfs.h>
#include <sys/vfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/ioctl_allowing_o_path.h"
#include "dcfs/subvolume.h"

namespace dcfs {

namespace {

constexpr size_t kUuidEnd = 1 + kUuidBytes;
constexpr size_t kFsUuidSize = kUuidEnd + sizeof(uint64_t);

}  // namespace

std::string SourceIdentity::Serialize() const {
  std::string out(1, static_cast<char>(kind));
  if (kind == Kind::kNfs) return out;
  out.append(uuid.begin(), uuid.end());
  constexpr int kByteBits = 8;
  for (uint64_t rest = subvol_id; out.size() < kFsUuidSize;
       rest >>= kByteBits) {
    out.push_back(static_cast<char>(rest & UINT8_MAX));
  }
  return out;
}

absl::StatusOr<SourceIdentity> SourceIdentity::Parse(std::string_view data) {
  if (data.size() == 1 && data.front() == static_cast<char>(Kind::kNfs)) {
    return SourceIdentity{.kind = Kind::kNfs};
  }
  if (data.size() != kFsUuidSize ||
      data.front() != static_cast<char>(Kind::kFsUuid)) {
    return InvalidArgumentErrorBuilder()
           << "SourceIdentity::Parse: no identity: "
           << absl::BytesToHexString(data);
  }
  SourceIdentity id;
  absl::c_copy(data.substr(1, kUuidBytes), id.uuid.begin());
  for (char byte : std::views::reverse(data.substr(kUuidEnd))) {
    constexpr int kByteBits = 8;
    id.subvol_id = (id.subvol_id << kByteBits) | static_cast<uint8_t>(byte);
  }
  return id;
}

std::string SourceIdentity::ToString() const {
  if (kind == Kind::kNfs) return "NFS";
  std::string hex = absl::BytesToHexString(std::string_view(
      reinterpret_cast<const char *>(uuid.data()), uuid.size()));
  // 8-4-4-4-12: a dash before each group but the first, from the last on.
  for (size_t at : {20U, 16U, 12U, 8U}) hex.insert(at, 1, '-');
  if (subvol_id != 0) absl::StrAppend(&hex, "/subvol=", subvol_id);
  return hex;
}

namespace {

// Returns the statfs(2) f_type of the filesystem containing `fd`.
absl::StatusOr<int64_t> GetFsType(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statfs sf, BackingFstatfs(fd));
  return static_cast<int64_t>(sf.f_type);
}

}  // namespace

absl::StatusOr<IdentifiedSource> IdentifySource(const FileDescriptor &fd) {
  int64_t f_type = 0;
  ASSIGN_OR_RETURN(f_type, GetFsType(fd));

  SourceIdentity id;
  DeviceIdentity from = DeviceIdentityFor(f_type);
  if (from == DeviceIdentity::kBtrfsFsInfo) {
    ASSIGN_OR_RETURN(BtrfsIdentity btrfs, GetBtrfsIdentity(fd));
    id.uuid = btrfs.fsid;
    id.subvol_id = btrfs.tree_id;
    return IdentifiedSource{.identity = id,
                            .subvolume_read_only = btrfs.subvolume_read_only};
  }
  if (from == DeviceIdentity::kNfsType) {
    id.kind = SourceIdentity::Kind::kNfs;
    return IdentifiedSource{.identity = id};
  }

  struct fsuuid2 fsuuid{};

  if (absl::Status status = IoctlAllowingOPath<FS_IOC_GETFSUUID>(fd, &fsuuid);
      !status.ok()) {
    int saved_errno = StatusToErrno(status);
    if (saved_errno == ENOTTY || saved_errno == EOPNOTSUPP ||
        saved_errno == ENOSYS) {
      return UnimplementedErrorBuilder()
             << FstypeName(f_type)
             << " gives no filesystem UUID (FS_IOC_GETFSUUID), so dcfs could "
                "not tell one "
             << FstypeName(f_type)
             << " filesystem from another, and might serve one's cache for "
                "the other";
    }
    return absl::StatusBuilder(status) << "FS_IOC_GETFSUUID";
  }

  if (fsuuid.len != kUuidBytes) {
    return FailedPreconditionErrorBuilder()
           << "FS_IOC_GETFSUUID returned an unexpected uuid length: "
           << static_cast<int>(fsuuid.len);
  }

  absl::c_copy(fsuuid.uuid, id.uuid.begin());
  return IdentifiedSource{.identity = id};
}

}  // namespace dcfs
