// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_TESTONLY_DM_DEVICE_H_
#define BEDROCK_TESTONLY_DM_DEVICE_H_

#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <sys/sysmacros.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace bedrock {

// The size of the guest's disk `disk` (vdc, say), in 512-byte sectors.
inline absl::StatusOr<uint64_t> DiskSectors(std::string_view disk) {
  ASSIGN_OR_RETURN(std::string size, ReadFileToString(absl::StrCat(
                                         "/sys/block/", disk, "/size")));
  uint64_t sectors = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(size), &sectors)) {
    return InternalErrorBuilder() << "size of " << disk << ": " << size;
  }
  return sectors;
}

// `sectors` of a device-mapper table: a target's type and its parameters.
struct DmTarget {
  uint64_t sectors = 0;
  std::string type = {};
  std::string params = {};
};

// A device-mapper device, made and switched with the control
// device's ioctls (include/uapi/linux/dm-ioctl.h, Linux v7.3-rc7: struct
// dm_ioctl and struct dm_target_spec), as dmsetup(8) makes them; a cc test's
// guest has no dmsetup. A switch is test/qemu/guest/fault_lib.sh's: suspend
// without freezing the filesystem (a freeze would commit its journal), load,
// resume. The guest's kernel needs the target's module (qemu_cc_test's
// `modules`) for any target but linear.
class DmDevice {
 public:
  // The device `name` over `sectors`, with the table `type` `params`.
  static absl::StatusOr<DmDevice> Create(std::string_view name,
                                         uint64_t sectors,
                                         std::string_view type,
                                         std::string_view params) {
    ASSIGN_OR_RETURN(FileDescriptor control,
                     syscalls::open("/dev/mapper/control", O_RDWR));
    DmDevice dm(std::move(control), name, sectors);
    ASSIGN_OR_RETURN(dm_ioctl created, dm.Call<DM_DEV_CREATE>(0));
    // A table the kernel refuses (the target's constructor does) leaves the
    // device made and named, and the next Create of the name fails with
    // EBUSY: remove it before the error goes.
    absl::Status loaded =
        dm.Call<DM_TABLE_LOAD>(0, {{.sectors = sectors,
                                    .type = std::string(type),
                                    .params = std::string(params)}})
            .status();
    if (loaded.ok()) {
      loaded = dm.Call<DM_DEV_SUSPEND>(DM_SKIP_LOCKFS_FLAG).status();
    }
    if (!loaded.ok()) {
      dm.Remove().IgnoreError();  // the load's error is the one to report
      return loaded;
    }
    // devtmpfs (guest/init) has the node: a dm device's disk is dm-<minor>,
    // added by its first table load, and `dev` is huge_encode_dev's, whose
    // minor minor(3) reads (Linux v7.3-rc7: drivers/md/dm.c:alloc_dev names
    // the disk, drivers/md/dm.c:dm_setup_md_queue adds it,
    // drivers/md/dm-ioctl.c:__dev_status encodes `dev`).
    dm.path_ = absl::StrCat("/dev/dm-", minor(created.dev));
    return dm;
  }

  // The table `type` `params` from now on: I/O in flight completes first, and
  // I/O issued meanwhile waits for the resume. The resume is attempted after
  // a refused load, so the device is never left suspended by it.
  absl::Status Switch(std::string_view type, std::string_view params) {
    return Switch({{.sectors = sectors_,
                    .type = std::string(type),
                    .params = std::string(params)}});
  }
  // The same with a table of several targets, one after the other.
  absl::Status Switch(const std::vector<DmTarget> &table) {
    RETURN_IF_ERROR(
        Call<DM_DEV_SUSPEND>(DM_SUSPEND_FLAG | DM_SKIP_LOCKFS_FLAG).status());
    absl::Status loaded = Call<DM_TABLE_LOAD>(0, table).status();
    absl::Status resumed = Call<DM_DEV_SUSPEND>(DM_SKIP_LOCKFS_FLAG).status();
    return resumed.ok() ? std::move(loaded) : std::move(resumed);
  }

  // Holds the device: I/O issued from now on waits for Resume, and I/O in
  // flight completes first (as Switch's suspend; no filesystem freeze).
  absl::Status Suspend() {
    return Call<DM_DEV_SUSPEND>(DM_SUSPEND_FLAG | DM_SKIP_LOCKFS_FLAG).status();
  }

  // Lets the held I/O through.
  absl::Status Resume() {
    return Call<DM_DEV_SUSPEND>(DM_SKIP_LOCKFS_FLAG).status();
  }

  // Removes the device; nothing may have it open.
  absl::Status Remove() { return Call<DM_DEV_REMOVE>(0).status(); }

  const std::string &path() const { return path_; }

 private:
  // chosen: room for a flakey table's parameters.
  static constexpr size_t kParamsBytes = 256;

  // chosen: before what fails, that, and after it.
  static constexpr size_t kMostTargets = 3;

  // The ioctl's buffer: the header and, for a table load, its targets, each
  // with its parameter string (NUL-terminated: the kernel checks).
  struct Target {
    dm_target_spec spec;
    char params[kParamsBytes];
  };
  struct Request {
    dm_ioctl header;
    Target targets[kMostTargets];
  };

  DmDevice(FileDescriptor control, std::string_view name, uint64_t sectors)
      : control_(std::move(control)), name_(name), sectors_(sectors) {}

  // `kRequest` on the device with `flags`; a table load has `table`. The header
  // the kernel answers with.
  template <uint64_t kRequest>
    requires IoctlWithArgument<kRequest>
  absl::StatusOr<dm_ioctl> Call(uint32_t flags,
                                const std::vector<DmTarget> &table = {}) const {
    Request io{};
    if (name_.size() >= sizeof(io.header.name) || table.size() > kMostTargets) {
      return InternalErrorBuilder() << "dm table too long: " << name_;
    }
    io.header.version[0] = DM_VERSION_MAJOR;
    io.header.data_size = sizeof(io);
    io.header.data_start = offsetof(Request, targets);
    io.header.flags = flags;
    name_.copy(io.header.name, name_.size());
    std::span<Target> targets(io.targets);
    uint64_t start = 0;
    for (const DmTarget &row : table) {
      Target &target = targets[io.header.target_count++];
      if (row.type.size() >= sizeof(target.spec.target_type) ||
          row.params.size() >= sizeof(target.params)) {
        return InternalErrorBuilder()
               << "dm target too long: " << row.type << " " << row.params;
      }
      target.spec.sector_start = start;
      target.spec.length = row.sectors;
      // To the next one, from this one (include/uapi/linux/dm-ioctl.h).
      target.spec.next = sizeof(Target);
      row.type.copy(target.spec.target_type, row.type.size());
      row.params.copy(target.params, row.params.size());
      start += row.sectors;
    }
    RETURN_IF_ERROR(BackingIoctl<kRequest>(control_, &io.header).status());
    return io.header;
  }

  FileDescriptor control_;
  std::string name_;
  uint64_t sectors_;
  std::string path_;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_DM_DEVICE_H_
