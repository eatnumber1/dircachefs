// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/fault_disk.h"

#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <sys/mount.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/testonly/process.h"

namespace dcfs {
namespace {

// The initramfs's dmsetup.
constexpr std::string_view kDmsetup = "/usr/sbin/dmsetup";
// dmsetup(8) tables count 512-byte sectors.
constexpr uint64_t kSectorBytes = 512;

std::string Table(std::string_view device, uint64_t sectors,
                  FaultDisk::Mode mode) {
  // A flakey table with a zero up interval is always
  // in its down interval, so its features apply to every I/O.
  switch (mode) {
    case FaultDisk::Mode::kDropWrites:
      return absl::StrCat("0 ", sectors, " flakey ", device,
                          " 0 0 1 1 drop_writes");
    case FaultDisk::Mode::kErrorReads:
      return absl::StrCat("0 ", sectors, " flakey ", device,
                          " 0 0 1 1 error_reads");
    // dm-flakey's error_writes (Documentation/admin-guide/device-mapper/
    // dm-flakey.rst, Linux v7.3-rc7).
    case FaultDisk::Mode::kErrorWrites:
      return absl::StrCat("0 ", sectors, " flakey ", device,
                          " 0 0 1 1 error_writes");
    case FaultDisk::Mode::kErrorIo:
      return absl::StrCat("0 ", sectors, " flakey ", device,
                          " 0 0 1 2 error_reads error_writes");
    case FaultDisk::Mode::kDead:
      return absl::StrCat("0 ", sectors, " error");
    case FaultDisk::Mode::kHealthy:
      break;
  }
  return absl::StrCat("0 ", sectors, " linear ", device, " 0");
}

absl::StatusOr<uint64_t> Sectors(std::string_view device) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, device, O_RDONLY));
  uint64_t bytes = 0;
  RETURN_IF_ERROR(BackingIoctl<BLKGETSIZE64>(fd, &bytes).status());
  return bytes / kSectorBytes;
}

}  // namespace

FaultDisk::FaultDisk(std::string name, std::string device, uint64_t sectors)
    : name_(std::move(name)), device_(std::move(device)), sectors_(sectors) {}

absl::StatusOr<std::unique_ptr<FaultDisk> absl_nonnull> FaultDisk::Wrap(
    std::string_view name, std::string_view device) {
  ASSIGN_OR_RETURN(uint64_t sectors, Sectors(device));
  RETURN_IF_ERROR(RunCommand({std::string(kDmsetup), "create", "--noudevsync",
                              std::string(name), "--table",
                              Table(device, sectors, Mode::kHealthy)}));
  return std::unique_ptr<FaultDisk>(
      new FaultDisk(std::string(name), std::string(device), sectors));
}

FaultDisk::~FaultDisk() {
  absl::Status removed =
      RunCommand({std::string(kDmsetup), "remove", "--noudevsync", name_});
  if (!removed.ok()) LOG(ERROR) << "FaultDisk " << name_ << ": " << removed;
}

std::string FaultDisk::Path() const {
  return absl::StrCat("/dev/mapper/", name_);
}

// Suspend without freezing the filesystem (it would
// flush, and the point is to leave the mounted filesystem's writes in flight),
// load the table, resume.
absl::Status FaultDisk::Switch(Mode mode) {
  RETURN_IF_ERROR(RunCommand(
      {std::string(kDmsetup), "suspend", "--nolockfs", "--noudevsync", name_}));
  // A failed load still resumes the device, with its old table.
  absl::Cleanup resume_after_failure = [this] {
    absl::Status resumed =
        RunCommand({std::string(kDmsetup), "resume", "--noudevsync", name_});
    if (!resumed.ok()) {
      LOG(ERROR) << "FaultDisk " << name_
                 << " resume after failed load: " << resumed;
    }
  };
  RETURN_IF_ERROR(RunCommand({std::string(kDmsetup), "load", name_, "--table",
                              Table(device_, sectors_, mode)}));
  std::move(resume_after_failure).Cancel();
  return RunCommand({std::string(kDmsetup), "resume", "--noudevsync", name_});
}

}  // namespace dcfs
