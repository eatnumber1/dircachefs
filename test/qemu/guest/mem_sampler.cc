// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/mem_sampler.h"

#include <fcntl.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs::testonly {
namespace {

// chosen: one kernel thread in ten is read on each full scan (see Sample);
// 2026-12-12's cost, not a bound any verdict depends on.
constexpr int64_t kFullScanEvery = 10;
// KiB are 1024 bytes (the units of /proc/meminfo and statvfs).
constexpr int64_t kBytesPerKib = 1024;
// chosen: 0644, the mode of a MEM line a reader in the guest opens
// (guest/init).
constexpr mode_t kLineMode = 0644;
// chosen: 4 KiB, one page on x86-64; the contents read do not depend on it.
constexpr size_t kReadChunkBytes = 4096;
// chosen: 32 KiB of getdents64 records; the loop reads to the end, so any
// size lists the same pids.
constexpr size_t kDirentBytes = 32768;

// The whole of the file at `path`; empty if it cannot be opened or read.
std::string ReadFile(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd =
      backing::Openat(DirFd::Cwd(), path, O_RDONLY);
  std::string contents;
  if (!fd.ok()) return contents;
  char buf[kReadChunkBytes];
  while (true) {
    absl::StatusOr<size_t> n = backing::Read(*fd, buf, sizeof(buf));
    if (!n.ok() || *n == 0) break;
    contents.append(buf, *n);
  }
  return contents;
}

// Whether `name` is a pid: a non-empty run of digits.
bool AllDigits(std::string_view name) {
  return !name.empty() && absl::c_all_of(name, [](char c) {
    return absl::ascii_isdigit(static_cast<unsigned char>(c));
  });
}

// The second word of each line of `path` whose first word is one of `wanted`,
// by that first word: "MemTotal:" -> "123". Only those: a status file has
// some fifty lines, read for every process at every sample.
std::map<std::string, std::string> Fields(
    std::string_view path, std::initializer_list<std::string_view> wanted) {
  std::map<std::string, std::string> fields;
  std::string contents = ReadFile(path);
  for (std::string_view line : absl::StrSplit(contents, '\n')) {
    size_t end = line.find_first_of(" \t");
    if (end == std::string_view::npos) continue;
    std::string_view key = line.substr(0, end);
    if (!absl::c_linear_search(wanted, key)) continue;
    std::string_view rest = absl::StripLeadingAsciiWhitespace(line.substr(end));
    std::string_view value = rest.substr(0, rest.find_first_of(" \t\r\v\f"));
    if (!value.empty()) fields[std::string(key)] = value;
  }
  return fields;
}

int64_t Number(const std::map<std::string, std::string> &fields,
               const std::string &key) {
  int64_t value = 0;
  auto it = fields.find(key);
  if (it == fields.end() || !absl::SimpleAtoi(it->second, &value)) return 0;
  return value;
}

// The names under `proc` that are all digits: the pids, in directory order.
std::vector<std::string> Pids(std::string_view proc) {
  std::vector<std::string> pids;
  absl::StatusOr<FileDescriptor> dir =
      backing::Openat(DirFd::Cwd(), proc, O_RDONLY | O_DIRECTORY);
  if (!dir.ok()) return pids;
  std::vector<char> buf(kDirentBytes);
  while (true) {
    absl::StatusOr<ssize_t> n =
        backing::Getdents64(*dir, buf.data(), buf.size());
    if (!n.ok() || *n <= 0) break;
    for (ssize_t pos = 0; pos < *n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      std::string name(entry->d_name);
      if (AllDigits(name)) {
        pids.push_back(name);
      }
    }
  }
  return pids;
}

// The memory figures and the uptime of one sample.
void SampleMemory(std::string_view proc, int64_t ramdisks_kib,
                  MemPeaks *absl_nonnull peaks) {
  std::map<std::string, std::string> mem = Fields(
      absl::StrCat(proc, "/meminfo"), {"MemTotal:", "MemAvailable:", "Cached:",
                                       "AnonPages:", "Shmem:", "Slab:"});
  std::string uptime_file = ReadFile(absl::StrCat(proc, "/uptime"));
  std::vector<std::string_view> uptime = absl::StrSplit(
      uptime_file, absl::ByAnyChar(" \t\r\n\v\f"), absl::SkipEmpty());
  if (!uptime.empty()) peaks->up = uptime[0];
  peaks->total = Number(mem, "MemTotal:");
  int64_t avail = Number(mem, "MemAvailable:");
  if (peaks->min_avail < 0 || avail < peaks->min_avail) {
    peaks->min_avail = avail;
  }
  int64_t shmem = Number(mem, "Shmem:");
  peaks->peak_used = std::max(peaks->peak_used, peaks->total - avail);
  peaks->peak_cached = std::max(peaks->peak_cached, Number(mem, "Cached:"));
  peaks->peak_anon = std::max(peaks->peak_anon, Number(mem, "AnonPages:"));
  peaks->peak_shmem = std::max(peaks->peak_shmem, shmem);
  peaks->peak_slab = std::max(peaks->peak_slab, Number(mem, "Slab:"));
  peaks->peak_ramdisks = std::max(peaks->peak_ramdisks, ramdisks_kib);
  peaks->peak_shmem_other =
      std::max(peaks->peak_shmem_other, shmem - ramdisks_kib);
}

// Reads the status of the process `pid` (a name under `proc`). `full` says
// whether this sample reads the kernel threads again.
void ScanProcess(std::string_view proc, const std::string &pid, bool full,
                 MemPeaks *absl_nonnull peaks) {
  std::map<std::string, std::string> status = Fields(
      absl::StrCat(proc, "/", pid, "/status"), {"Name:", "State:", "VmHWM:"});
  auto name = status.find("Name:");
  if (name == status.end()) return;  // it exited meanwhile
  if (!status.contains("VmHWM:")) {
    auto state = status.find("State:");
    bool zombie = state != status.end() && state->second == "Z";
    if (full && !zombie) peaks->kernel_threads.insert(pid);
    return;
  }
  int64_t hwm = Number(status, "VmHWM:");
  if (absl::StartsWith(name->second, "dcfs") ||
      absl::StartsWith(name->second, "mount.dcfs")) {
    peaks->dcfs_hwm = std::max(peaks->dcfs_hwm, hwm);
  }
  if (hwm > peaks->top_hwm) {
    peaks->top_hwm = hwm;
    peaks->top_name = absl::StrFormat("%s:%s", name->second, pid);
  }
}

// Writes all of `data` to `fd`; false if the file system did not take it all.
bool WriteFully(const FileDescriptor &fd, std::string_view data) {
  while (!data.empty()) {
    absl::StatusOr<size_t> n = backing::Write(fd, data.data(), data.size());
    if (!n.ok() || *n == 0) return false;
    data.remove_prefix(*n);
  }
  return true;
}

}  // namespace

void Sample(std::string_view proc, int64_t ramdisks_kib,
            MemPeaks *absl_nonnull peaks) {
  SampleMemory(proc, ramdisks_kib, peaks);
  bool full = peaks->samples % kFullScanEvery == 0;
  if (full) peaks->kernel_threads.clear();
  for (const std::string &pid : Pids(proc)) {
    if (!peaks->kernel_threads.contains(pid)) {
      ScanProcess(proc, pid, full, peaks);
    }
  }
  ++peaks->samples;
}

std::string MemLine(const MemPeaks &peaks) {
  return absl::StrFormat(
      "MEM total=%d min_avail=%d peak_used=%d peak_cached=%d peak_anon=%d "
      "peak_shmem=%d peak_ramdisks=%d peak_shmem_other=%d peak_slab=%d "
      "dcfs_hwm=%d top=%s:%d samples=%d up=%s\n",
      peaks.total, peaks.min_avail, peaks.peak_used, peaks.peak_cached,
      peaks.peak_anon, peaks.peak_shmem, peaks.peak_ramdisks,
      peaks.peak_shmem_other, peaks.peak_slab, peaks.dcfs_hwm, peaks.top_name,
      peaks.top_hwm, peaks.samples, peaks.up);
}

int64_t RamdisksKib(std::string_view root, std::string_view ramdisks) {
  absl::StatusOr<struct stat> on_ramdisks =
      backing::Fstatat(DirFd::Cwd(), ramdisks);
  absl::StatusOr<struct stat> on_root = backing::Fstatat(DirFd::Cwd(), root);
  if (!on_ramdisks.ok() || !on_root.ok() ||
      on_ramdisks->st_dev == on_root->st_dev) {
    return 0;
  }
  absl::StatusOr<FileDescriptor> dir =
      backing::Openat(DirFd::Cwd(), ramdisks, O_RDONLY | O_DIRECTORY);
  if (!dir.ok()) return 0;
  absl::StatusOr<struct statvfs> fs = backing::Fstatvfs(*dir);
  if (!fs.ok()) return 0;
  return static_cast<int64_t>(fs->f_blocks - fs->f_bfree) *
         static_cast<int64_t>(fs->f_frsize) / kBytesPerKib;
}

void Publish(std::string_view out, std::string_view line) {
  std::string beside = absl::StrCat(out, ".new");
  {
    absl::StatusOr<FileDescriptor> fd = backing::Openat(
        DirFd::Cwd(), beside, O_WRONLY | O_CREAT | O_TRUNC, kLineMode);
    // A line that is not there whole (no memory left for it) is not put in
    // the place of the last whole one.
    if (!fd.ok() || !WriteFully(*fd, line)) return;
  }
  backing::Renameat2(DirFd::Cwd(), beside, DirFd::Cwd(), out, 0).IgnoreError();
}

}  // namespace dcfs::testonly
