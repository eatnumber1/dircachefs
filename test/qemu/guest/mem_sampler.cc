// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/mem_sampler.h"

#include <bits/time.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <initializer_list>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/syscalls.h"

namespace dcfs {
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
// The end of the target of the fd of a FUSE connection.
constexpr std::string_view kDevFuse = "/dev/fuse";
// proc_pid_stat(5): field 22, the start time, is the 20th after the command
// name (fields 3 to 22).
constexpr size_t kStartTimeAfterName = 20;
// chosen: 32 KiB of getdents64 records; the loop reads to the end, so any
// size lists the same pids.
constexpr size_t kDirentBytes = 32768;

// Marsaglia's xorshift64 (Journal of Statistical Software 8(14), 2003): the
// seed from his paper and the shifts 13, 7, 17.
constexpr uint64_t kXorshiftSeed = 88172645463325252ull;
constexpr int kXorshiftLeft = 13;
constexpr int kXorshiftRight = 7;
constexpr int kXorshiftLeftAgain = 17;
constexpr int64_t kMicrosPerSecond = 1000000;
constexpr int64_t kNanosPerMicro = 1000;

// A write to a volatile cannot be dropped, and the work with it.
volatile uint64_t calibration_sink = 0;

// The whole of the file at `path`; empty if it cannot be opened or read.
std::string ReadFile(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY);
  std::string contents;
  if (!fd.ok()) return contents;
  char buf[kReadChunkBytes];
  while (true) {
    absl::StatusOr<size_t> n = BackingRead(*fd, buf, sizeof(buf));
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
absl::btree_map<std::string, std::string> Fields(
    std::string_view path, std::initializer_list<std::string_view> wanted) {
  absl::btree_map<std::string, std::string> fields;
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

int64_t Number(const absl::btree_map<std::string, std::string> &fields,
               const std::string &key) {
  int64_t value = 0;
  auto it = fields.find(key);
  if (it == fields.end() || !absl::SimpleAtoi(it->second, &value)) return 0;
  return value;
}

// The names of the entries of the directory `dir`, in directory order, or why
// it cannot be listed (a process that exited has no fd directory).
absl::StatusOr<std::vector<std::string>> Entries(std::string_view dir) {
  std::vector<std::string> names;
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY);
  if (!fd.ok()) return fd.status();
  std::vector<char> buf(kDirentBytes);
  while (true) {
    absl::StatusOr<int64_t> n = BackingGetdents64(*fd, buf.data(), buf.size());
    if (!n.ok()) return n.status();
    if (*n == 0) break;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(*n)),
        [&](std::string_view name) { names.emplace_back(name); }));
  }
  return names;
}

// The names under `proc` that are all digits: the pids, in directory order.
std::vector<std::string> Pids(std::string_view proc) {
  std::vector<std::string> pids;
  for (std::string &name : Entries(proc).value_or(std::vector<std::string>())) {
    if (AllDigits(name)) pids.push_back(std::move(name));
  }
  return pids;
}

// Whether `path` is one of the files dcfs's daemon is run from.
bool IsDcfsProgram(std::string_view path) {
  std::string_view last = path.substr(path.rfind('/') + 1);
  return last == "dcfs" || last == "dcfs.real" || last == "mount.dcfs" ||
         last == "mount.fuse.dcfs";
}

// Whether the process `pid` was started as dcfs: its argv[0] is one of dcfs's
// programs, or is the dynamic loader (a sanitizer build runs through it,
// guest/init) whose arguments name one. Test programs that serve FUSE
// themselves (kernel_facts, raw_fuse.h) do not.
bool RunsDcfs(std::string_view proc, const std::string &pid) {
  std::string cmdline = ReadFile(absl::StrCat(proc, "/", pid, "/cmdline"));
  std::vector<std::string_view> argv = absl::StrSplit(cmdline, '\0');
  if (argv.empty()) return false;
  if (IsDcfsProgram(argv[0])) return true;
  std::string_view first = argv[0].substr(argv[0].rfind('/') + 1);
  if (!absl::StartsWith(first, "ld-linux")) return false;
  return absl::c_any_of(argv, IsDcfsProgram);
}

// Whether the process `pid` holds /dev/fuse open. The link is read from the
// sampler's root, so a process in a chroot (the xfstests guests, in /newroot)
// shows /newroot/dev/fuse. readlinkat(2) cuts a link that does not fit
// without saying so; the kernel builds one in a PATH_MAX buffer
// (fs/proc/base.c, do_proc_readlink), so a link that fills ours is cut off
// and not taken.
bool HoldsDevFuse(std::string_view proc, const std::string &pid) {
  std::string fds = absl::StrCat(proc, "/", pid, "/fd");
  std::vector<char> target(PATH_MAX);
  for (const std::string &fd :
       Entries(fds).value_or(std::vector<std::string>())) {
    absl::StatusOr<size_t> n = BackingReadlinkat(
        DirFd::kCwd, absl::StrCat(fds, "/", fd), target.data(), target.size());
    if (n.ok() && *n < target.size() &&
        absl::EndsWith(std::string_view(target.data(), *n), kDevFuse)) {
      return true;
    }
  }
  return false;
}

// Whether the process `pid` is a dcfs daemon, which `peaks` remembers: found
// by what it runs and its /dev/fuse descriptor, then known by its pid and
// start time for as long as it lives.
bool IsDaemon(std::string_view proc, const std::string &pid,
              MemPeaks *absl_nonnull peaks) {
  auto known = peaks->daemons.find(pid);
  if (known != peaks->daemons.end()) {
    if (StartTime(proc, pid) == known->second) return true;
    peaks->daemons.erase(known);  // the pid went to another process
  }
  if (!RunsDcfs(proc, pid) || !HoldsDevFuse(proc, pid)) return false;
  peaks->daemons[pid] = StartTime(proc, pid);
  return true;
}

// The memory figures and the uptime of one sample.
void SampleMemory(std::string_view proc, int64_t ramdisks_kib,
                  MemPeaks *absl_nonnull peaks) {
  absl::btree_map<std::string, std::string> mem = Fields(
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
  absl::btree_map<std::string, std::string> status = Fields(
      absl::StrCat(proc, "/", pid, "/status"), {"Name:", "Kthread:", "VmHWM:"});
  auto name = status.find("Name:");
  if (name == status.end()) return;  // it exited meanwhile
  if (!status.contains("VmHWM:")) {
    // No memory of its own: a kernel thread, which the kernel marks (Kthread,
    // PF_KTHREAD: fs/proc/array.c), or a process that is exiting or a
    // zombie, whose pid a process may take next and which is read again.
    auto kthread = status.find("Kthread:");
    bool kernel = kthread != status.end() && kthread->second == "1";
    if (full && kernel) peaks->kernel_threads.insert(pid);
    return;
  }
  int64_t hwm = Number(status, "VmHWM:");
  if (IsDaemon(proc, pid, peaks)) {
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
    absl::StatusOr<size_t> n = BackingWrite(fd, data.data(), data.size());
    if (!n.ok() || *n == 0) return false;
    data.remove_prefix(*n);
  }
  return true;
}

}  // namespace

// The start time of the process `pid` (field 22 of its stat, in clock ticks
// since boot; proc_pid_stat(5)): empty if it cannot be read. The command name
// (field 2) may hold spaces and parentheses, so the fields are counted from
// the last ')'.
std::string StartTime(std::string_view proc, std::string_view pid) {
  std::string stat = ReadFile(absl::StrCat(proc, "/", pid, "/stat"));
  size_t close = stat.rfind(')');
  if (close == std::string::npos) return "";
  // Fields 3 and on follow the name, so field 22 is the 20th of them.
  std::vector<std::string_view> fields =
      absl::StrSplit(std::string_view(stat).substr(close + 1),
                     absl::ByAsciiWhitespace(), absl::SkipEmpty());
  if (fields.size() < kStartTimeAfterName) return "";
  return std::string(fields[kStartTimeAfterName - 1]);
}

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
      BackingFstatat(DirFd::kCwd, ramdisks);
  absl::StatusOr<struct stat> on_root = BackingFstatat(DirFd::kCwd, root);
  if (!on_ramdisks.ok() || !on_root.ok() ||
      on_ramdisks->st_dev == on_root->st_dev) {
    return 0;
  }
  absl::StatusOr<FileDescriptor> dir =
      BackingOpenat(DirFd::kCwd, ramdisks, O_RDONLY | O_DIRECTORY);
  if (!dir.ok()) return 0;
  absl::StatusOr<struct statvfs> fs = BackingFstatvfs(*dir);
  if (!fs.ok()) return 0;
  return static_cast<int64_t>(fs->f_blocks - fs->f_bfree) *
         static_cast<int64_t>(fs->f_frsize) / kBytesPerKib;
}

namespace {

// The words of `line`, split at its spaces.
std::vector<std::string_view> Words(std::string_view line) {
  return absl::StrSplit(line, ' ', absl::SkipEmpty());
}

// The number after `name` on its line of `stat` (/proc/stat's "ctxt 123"),
// or 0 where there is none.
int64_t StatCount(std::string_view stat, std::string_view name) {
  for (std::string_view line : absl::StrSplit(stat, '\n')) {
    std::vector<std::string_view> words = Words(line);
    int64_t count = 0;
    if (words.size() >= 2 && words[0] == name &&
        absl::SimpleAtoi(words[1], &count)) {
      return count;
    }
  }
  return 0;
}

// The reads and writes completed by each device of `diskstats`: the fourth
// and eighth words of a line (major, minor, name, reads, three more, writes).
absl::btree_map<std::string, int64_t> DiskRequests(std::string_view diskstats) {
  constexpr size_t kName = 2;
  constexpr size_t kReads = 3;
  constexpr size_t kWrites = 7;
  absl::btree_map<std::string, int64_t> requests;
  for (std::string_view line : absl::StrSplit(diskstats, '\n')) {
    std::vector<std::string_view> words = Words(line);
    int64_t reads = 0;
    int64_t writes = 0;
    if (words.size() > kWrites && absl::SimpleAtoi(words[kReads], &reads) &&
        absl::SimpleAtoi(words[kWrites], &writes)) {
      requests[std::string(words[kName])] = reads + writes;
    }
  }
  return requests;
}

}  // namespace

Activity ReadActivity(std::string_view proc) {
  std::string stat = ReadFile(absl::StrCat(proc, "/stat"));
  return Activity{
      .switches = StatCount(stat, "ctxt"),
      .forks = StatCount(stat, "processes"),
      .requests = DiskRequests(ReadFile(absl::StrCat(proc, "/diskstats"))),
  };
}

std::string ActivityLine(std::string_view up, const Activity &before,
                         const Activity &now) {
  int64_t requests = 0;
  for (const auto &[device, count] : now.requests) {
    auto was = before.requests.find(device);
    // A device that was not there before did all of its count since; one
    // that was replaced by a new one of its name starts again from nothing.
    int64_t base = was == before.requests.end() ? 0 : was->second;
    requests += count >= base ? count - base : count;
  }
  return absl::StrFormat(
      "ACTIVITY up=%s switches=+%d forks=+%d disk_requests=+%d\n", up,
      now.switches - before.switches, now.forks - before.forks, requests);
}

uint64_t CalibrationWork(int64_t iterations) {
  uint64_t state = kXorshiftSeed;
  uint64_t sum = 0;
  for (int64_t round = 0; round < iterations; ++round) {
    state ^= state << kXorshiftLeft;
    state ^= state >> kXorshiftRight;
    state ^= state << kXorshiftLeftAgain;
    sum += state;
  }
  return sum;
}

std::string CalibrationLine(int64_t iterations, int64_t cpu_us) {
  return absl::StrFormat("CALIBRATION iterations=%d cpu_us=%d\n", iterations,
                         cpu_us);
}

std::string RunCalibration(int64_t iterations) {
  absl::StatusOr<struct timespec> start =
      syscalls::clock_gettime(CLOCK_THREAD_CPUTIME_ID);
  calibration_sink = CalibrationWork(iterations);
  absl::StatusOr<struct timespec> end =
      syscalls::clock_gettime(CLOCK_THREAD_CPUTIME_ID);
  if (!start.ok() || !end.ok()) return "";
  int64_t seconds = end->tv_sec - start->tv_sec;
  int64_t nanos = end->tv_nsec - start->tv_nsec;
  int64_t micros = seconds * kMicrosPerSecond;
  micros += nanos / kNanosPerMicro;
  return CalibrationLine(iterations, micros);
}

bool ReportFirstLine(bool announce, int64_t iterations, std::ostream &out,
                     std::ostream &err) {
  if (announce) {
    out << "first\n" << std::flush;
    if (out.fail()) return false;
  }
  err << RunCalibration(iterations) << std::flush;
  return true;
}

void Publish(std::string_view out, std::string_view line) {
  std::string beside = absl::StrCat(out, ".new");
  {
    absl::StatusOr<FileDescriptor> fd = BackingOpenat(
        DirFd::kCwd, beside, O_WRONLY | O_CREAT | O_TRUNC, kLineMode);
    // A line that is not there whole (no memory left for it) is not put in
    // the place of the last whole one.
    if (!fd.ok() || !WriteFully(*fd, line)) return;
  }
  BackingRenameat2(DirFd::kCwd, beside, DirFd::kCwd, out, 0).IgnoreError();
}

SamplerFlags ParseFlags(const std::vector<std::string_view> &args) {
  // chosen: the sampler's resolution; no verdict waits on it.
  constexpr absl::Duration kFastPeriod = absl::Milliseconds(100);
  constexpr absl::Duration kSlowPeriod = absl::Seconds(1);
  SamplerFlags flags;
  flags.period = kFastPeriod;
  if (args.size() > 1 && args[1] == "--announce") {
    flags.announce = true;
    ++flags.count;
  }
  if (args.size() > 1 + flags.count && args[1 + flags.count] == "--slow") {
    flags.period = kSlowPeriod;
    flags.slow = true;
    ++flags.count;
  }
  return flags;
}

namespace {
int64_t FilesystemType(const FileDescriptor &fd) {
  absl::StatusOr<struct statfs> fs = BackingFstatfs(fd);
  return fs.ok() ? static_cast<int64_t>(fs->f_type) : -1;
}
}  // namespace

bool SamplerMountsFusectl(std::string_view cmdline) {
  std::vector<std::string_view> words =
      absl::StrSplit(cmdline, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  return !absl::c_linear_search(words, "dcfs_no_sampler_fusectl=1");
}

bool HoldsFusectl(std::string_view proc, int64_t pid) {
  std::string fds = absl::StrCat(proc, "/", pid, "/fd");
  for (const std::string &fd :
       Entries(fds).value_or(std::vector<std::string>())) {
    absl::StatusOr<FileDescriptor> held = BackingOpenat(
        DirFd::kCwd, absl::StrCat(fds, "/", fd), O_RDONLY | O_DIRECTORY);
    // A descriptor that cannot be opened (a process that exited meanwhile)
    // is not fusectl.
    if (held.ok() && FilesystemType(*held) == kFusectlSuperMagic) return true;
  }
  return false;
}

}  // namespace dcfs
