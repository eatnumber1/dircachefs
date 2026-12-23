// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/dm_delay.h"

#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bench/process.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/testonly/files.h"

namespace dcfs {
namespace {

// The dm ioctl interface version this code speaks: DM_VERSION_MAJOR 4 in
// include/uapi/linux/dm-ioctl.h:288 (Linux v6.8 UAPI header).
constexpr uint32_t kDmVersionMajor = 4;
// The control node is a misc device: MISC_MAJOR 10 in
// include/uapi/linux/major.h:26 (Linux v6.8 UAPI header).
constexpr unsigned kMiscMajor = 10;
// chosen: the directory the control node goes in, under umask 022 (umask(2):
// 0777 & ~022 = 0755).
constexpr mode_t kDirMode = 0755;
// chosen: root only, since dcfs runs as root (docs/design.md root-required).
constexpr mode_t kNodeMode = 0600;
// Device-mapper lengths are in 512-byte sectors, the unit of BLKGETSIZE
// ("return device size /512"): include/uapi/linux/fs.h:147 (Linux v6.8).
constexpr uint64_t kSectorBytes = 512;
// The 8-byte alignment of dm records: include/uapi/linux/dm-ioctl.h:200
// (dm_name_list); dm_target_spec's padding (dm-ioctl.h:174-175) keeps it too.
constexpr size_t kDmAlign = 8;
// chosen: the ioctl buffer, far larger than one dm_ioctl and one target spec.
constexpr size_t kIoctlBufBytes = 16384;
// chosen: the delay target's parameter string ("<device> 0 <ms>") fits.
constexpr size_t kParamsBytes = 256;
// chosen: room for "/dev/dm-N" with a 10-digit minor.
constexpr size_t kNodeNameBytes = 64;
// chosen: wait up to 5 s for the node (100 polls, 50 ms apart), for devtmpfs.
constexpr int kNodePolls = 100;
constexpr int64_t kNodePollMicros = 50'000;

absl::StatusOr<FileDescriptor> OpenControl() {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::Cwd(), "/dev/mapper/control", O_RDWR);
  if (fd.ok()) return fd;
  // devtmpfs makes the node for the misc device on its own; this is the
  // fallback for a guest where it did not.
  absl::StatusOr<std::string> misc = ReadFileToString("/proc/misc");
  if (!misc.ok()) return fd.status();
  for (std::string_view line :
       absl::StrSplit(*misc, '\n', absl::SkipWhitespace())) {
    // "<minor> <name>"
    const std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipWhitespace());
    unsigned minor = 0;
    if (fields.size() != 2 || !absl::SimpleAtoi(fields[0], &minor)) continue;
    if (fields[1] == "device-mapper") {
      BackingMkdirat(DirFd::Cwd(), "/dev/mapper", kDirMode).IgnoreError();
      absl::Status made =
          BackingMknodat(DirFd::Cwd(), "/dev/mapper/control",
                         S_IFCHR | kNodeMode, makedev(kMiscMajor, minor));
      if (!made.ok()) return made;
      return BackingOpenat(DirFd::Cwd(), "/dev/mapper/control", O_RDWR);
    }
  }
  return fd.status();
}

void Init(dm_ioctl *io, size_t size, const std::string &name) {
  absl::c_fill(std::span<char>(reinterpret_cast<char *>(io), size), 0);
  io->version[0] = kDmVersionMajor;
  io->version[1] = 0;
  io->version[2] = 0;
  io->data_size = static_cast<uint32_t>(size);
  io->data_start = sizeof(dm_ioctl);
  absl::SNPrintF(io->name, sizeof io->name, "%s", name);
}

bool Exists(const char *path) {
  return BackingFstatat(DirFd::Cwd(), path).ok();
}

// Reports a failed step on stderr; true when `rc` is ok.
template <typename T>
bool Check(const absl::StatusOr<T> &rc, const char *what) {
  if (!rc.ok()) {
    absl::FPrintF(stderr, "%s: %s\n", what, rc.status().ToString());
  }
  return rc.ok();
}

}  // namespace

std::string CreateDelayDevice(const std::string &name,
                              const std::string &device, int delay_ms) {
  uint64_t bytes = 0;
  {
    absl::StatusOr<FileDescriptor> dev =
        BackingOpenat(DirFd::Cwd(), device, O_RDONLY);
    if (!Check(dev, ("open " + device).c_str())) return "";
    if (!Check(BackingIoctl<BLKGETSIZE64>(*dev, &bytes),
               ("BLKGETSIZE64 " + device).c_str())) {
      return "";
    }
  }
  absl::StatusOr<FileDescriptor> control_fd = OpenControl();
  if (!Check(control_fd, "no /dev/mapper/control")) return "";
  const FileDescriptor &control = *control_fd;

  std::vector<char> buf(kIoctlBufBytes);
  auto *io = reinterpret_cast<dm_ioctl *>(buf.data());

  Init(io, buf.size(), name);
  if (!Check(BackingIoctl<DM_DEV_CREATE>(control, io), "DM_DEV_CREATE")) {
    return "";
  }
  const uint64_t dev = io->dev;

  Init(io, buf.size(), name);
  io->target_count = 1;
  auto *spec = reinterpret_cast<dm_target_spec *>(buf.data() + io->data_start);
  spec->sector_start = 0;
  spec->length = bytes / kSectorBytes;
  spec->status = 0;
  absl::SNPrintF(spec->target_type, sizeof spec->target_type, "delay");
  char *params = reinterpret_cast<char *>(spec + 1);
  int n = absl::SNPrintF(params, kParamsBytes, "%s 0 %d", device, delay_ms);
  size_t used = sizeof(dm_target_spec) + static_cast<size_t>(n) + 1;
  used = (used + kDmAlign - 1) & ~(kDmAlign - 1);
  spec->next = static_cast<uint32_t>(used);
  if (!Check(BackingIoctl<DM_TABLE_LOAD>(control, io), "DM_TABLE_LOAD")) {
    return "";
  }

  Init(io, buf.size(), name);
  // flags 0: resume
  if (!Check(BackingIoctl<DM_DEV_SUSPEND>(control, io),
             "DM_DEV_SUSPEND (resume)")) {
    return "";
  }
  std::move(*control_fd).Close().IgnoreError();

  char node[kNodeNameBytes];
  snprintf(node, sizeof node, "/dev/dm-%u", minor(dev));
  for (int i = 0; i < kNodePolls && !Exists(node); ++i) {
    BenchSleepMicros(kNodePollMicros);
  }
  if (!Exists(node)) {
    BackingMknodat(DirFd::Cwd(), node, S_IFBLK | kNodeMode, dev).IgnoreError();
  }
  return node;
}

}  // namespace dcfs
