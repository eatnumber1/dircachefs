// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/device_id.h"

#include <linux/fs.h>
#include <sys/statfs.h>
#include <sys/vfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_allowing_o_path.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/status.h"

namespace dcfs {

std::string DeviceId::Serialize() const {
  std::string out;
  out.reserve(24);
  out.append(reinterpret_cast<const char *>(uuid.data()), uuid.size());
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<char>((subvol_id >> (8 * i)) & 0xFF));
  }
  return out;
}

absl::StatusOr<DeviceId> DeviceId::Parse(std::string_view data) {
  if (data.size() != 24) {
    return InvalidArgumentErrorBuilder()
           << "DeviceId::Parse: expected a 24-byte value, got " << data.size()
           << " bytes";
  }

  DeviceId id;
  absl::c_copy(std::span(data).first(16), id.uuid.begin());

  uint64_t subvol_id = 0;
  for (size_t i = 0; i < 8; ++i) {
    subvol_id |= static_cast<uint64_t>(static_cast<uint8_t>(data[16 + i]))
                 << (8 * i);
  }
  id.subvol_id = subvol_id;
  return id;
}

std::string DeviceId::ToString() const {
  std::string s = absl::StrFormat(
      "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
      uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7],
      uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14],
      uuid[15]);
  if (subvol_id != 0) {
    absl::StrAppend(&s, "/subvol=", subvol_id);
  }
  return s;
}

namespace {

// Returns the statfs(2) f_type of the filesystem containing `fd`.
absl::StatusOr<int64_t> GetFsType(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statfs sf, BackingFstatfs(fd));
  return static_cast<int64_t>(sf.f_type);
}

}  // namespace

absl::StatusOr<DeviceId> GetDeviceId(const FileDescriptor &fd) {
  int64_t f_type = 0;
  ASSIGN_OR_RETURN(f_type, GetFsType(fd));

  DeviceId id;
  switch (DeviceIdentityFor(f_type)) {
    case DeviceIdentity::kBtrfsFsInfo: {
      ASSIGN_OR_RETURN(BtrfsIdentity btrfs, GetBtrfsIdentity(fd));
      id.uuid = btrfs.fsid;
      id.subvol_id = btrfs.tree_id;
      return id;
    }
    case DeviceIdentity::kFsUuid:
      break;
  }

  struct fsuuid2 fsuuid{};

  if (absl::Status status = IoctlAllowingOPath<FS_IOC_GETFSUUID>(fd, &fsuuid);
      !status.ok()) {
    int saved_errno = StatusToErrno(status);
    if (saved_errno == ENOTTY || saved_errno == EOPNOTSUPP ||
        saved_errno == ENOSYS) {
      return UnimplementedErrorBuilder()
             << FstypeName(f_type) << " does not support FS_IOC_GETFSUUID";
    }
    return absl::StatusBuilder(status) << "FS_IOC_GETFSUUID";
  }

  if (fsuuid.len != 16) {
    return FailedPreconditionErrorBuilder()
           << "FS_IOC_GETFSUUID returned an unexpected uuid length: "
           << static_cast<int>(fsuuid.len);
  }

  absl::c_copy(fsuuid.uuid, id.uuid.begin());
  return id;
}

}  // namespace dcfs
