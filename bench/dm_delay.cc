// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/dm_delay.h"

#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bench/process.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/span_of.h"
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
  if (fd.ok()) return *std::move(fd);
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

// What the dm ioctls read and write: the header, then the room for the table
// that follows it (data_start is where). The kernel is given the header's
// address and data_size, the size of all of it.
struct DmBuffer {
  dm_ioctl io;
  std::array<char, kIoctlBufBytes - sizeof(dm_ioctl)> table;
};
static_assert(sizeof(DmBuffer) == kIoctlBufBytes);

// A header for `name`, with an empty table.
void Init(DmBuffer &buffer, const std::string &name) {
  buffer = DmBuffer{};
  buffer.io.version[0] = kDmVersionMajor;
  buffer.io.data_size = static_cast<uint32_t>(sizeof(DmBuffer));
  buffer.io.data_start = sizeof(dm_ioctl);
  absl::SNPrintF(buffer.io.name, sizeof buffer.io.name, "%s", name);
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

  DmBuffer buffer{};

  Init(buffer, name);
  if (!Check(BackingIoctl<DM_DEV_CREATE>(control, &buffer.io),
             "DM_DEV_CREATE")) {
    return "";
  }
  const uint64_t dev = buffer.io.dev;

  Init(buffer, name);
  buffer.io.target_count = 1;
  // The table: one target spec, then its parameters (a string, cut to
  // kParamsBytes with its NUL, as snprintf did), the next spec's place
  // aligned.
  std::string params = absl::StrFormat("%s 0 %d", device, delay_ms);
  params.resize(std::min(params.size(), kParamsBytes - 1));
  dm_target_spec spec{};
  spec.length = bytes / kSectorBytes;
  absl::SNPrintF(spec.target_type, sizeof spec.target_type, "delay");
  size_t used = sizeof(dm_target_spec) + params.size() + 1;
  used = (used + kDmAlign - 1) & ~(kDmAlign - 1);
  spec.next = static_cast<uint32_t>(used);
  std::span<char> table = buffer.table;
  Store(table, spec);
  std::ranges::copy(params, table.subspan(sizeof(spec)).begin());
  if (!Check(BackingIoctl<DM_TABLE_LOAD>(control, &buffer.io),
             "DM_TABLE_LOAD")) {
    return "";
  }

  Init(buffer, name);
  // flags 0: resume
  if (!Check(BackingIoctl<DM_DEV_SUSPEND>(control, &buffer.io),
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
