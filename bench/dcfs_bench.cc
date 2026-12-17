// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs benchmarks (phase 10): google/benchmark cases run inside the QEMU
// guest (test/qemu/guest/bench_*.sh start it), plus two helper subcommands
// the guest scripts use:
//
//   dcfs_bench mktree ROOT ENTRIES BIG     create the benchmark tree
//   dcfs_bench dm-delay NAME DEV MS        dm "delay" device over DEV; prints
//                                          the device node
//
// Anything else is a benchmark run; this binary's own flags (below) are
// removed before google/benchmark sees the command line (--dcfs_flags=A,B
// gives the daemons of SetupBench extra flags, e.g. --v=2 for the request log).
//
// Write and SetidWrite overwrite a MiB of a plain file, and of one with
// setuid and setgid, which the kernel checks for privileges to remove
// before every write.
//
// Targets: the same operations run on the backing filesystem directly
// ("backing"), through dcfs with the default one-hour kernel timeouts
// ("dcfs": the kernel answers repeats itself) and through dcfs with both
// timeouts zero ("dcfs0": every operation reaches dcfs and its cache). With
// --slow_src there are three more, "slow_*", over a backing filesystem on a
// device-mapper delay device. Cycling operations walk the entries in an
// order that touches a new inode block each time and drop the kernel's
// caches (untimed) whenever they wrap, so the direct cases on the slow
// device pay its latency and the cached dcfs cases must not.
#include <benchmark/benchmark.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bench/dm_delay.h"
#include "bench/process.h"
#include "bench/tree.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs {
namespace {

// /proc/sys/vm/drop_caches takes a bit set: 1 frees the page cache, 2 the
// dentries and inodes, 3 both (Documentation/admin-guide/sysctl/vm.rst).
constexpr int kDropCachesSlab = 2;
constexpr int kDropCachesAll = 3;
// The modes of a new directory and file under umask 022 (umask(2): 0777 &
// ~022 = 0755, 0666 & ~022 = 0644).
constexpr mode_t kDirMode = 0755;
constexpr mode_t kFileMode = 0644;
// The base the decimal flags are read in (strtoull(3)).
constexpr int kDecimalBase = 10;
// chosen: a prime above the 16 inodes of an ext4 block (see Stride).
constexpr uint64_t kFirstStride = 97;
// chosen: one page, far more than kBenchFileBytes.
constexpr size_t kReadBufBytes = 4096;
// chosen: one getdents64 call's worth of records.
constexpr size_t kDirentBufBytes = 32768;
// chosen: the write size WriteMiB uses.
constexpr size_t kWriteChunkBytes = size_t{64} << 10;
// IEC 80000-13: 1 MiB is 2^20 bytes.
constexpr off_t kMiB = off_t{1} << 20;
// chosen: the wait for a daemon to mount; a start in a benchmark gets more,
// and the replay after a crash more still.
constexpr int kMountTimeoutSec = 60;
constexpr int kStartupTimeoutSec = 120;
constexpr int kRecoveryTimeoutSec = 300;
// chosen: these cases drop the caches on every iteration, so they fix their
// count rather than let google/benchmark time it.
constexpr int kLookupIterations = 200;
constexpr int kReaddirIterations = 20;
// chosen: the whole-daemon cases each run this many times.
constexpr int kWholeDaemonRuns = 3;
// chosen: the time for a daemon's RSS to settle after the inode cache drop.
constexpr int64_t kRssSettleMicros = 2'000'000;

struct Config {
  std::string dcfs = "/bin/dcfs";
  std::string src = "/src";
  std::string slow_src;
  std::string mnt_dir = "/mnt";
  std::string cache_dir = "/cache";
  uint64_t entries = 100000;
  uint64_t slow_entries = 2000;
  uint64_t big = 10000;
  uint64_t dirty = 10000;
  bool smoke = false;
  // Extra flags for the daemons SetupBench starts (--dcfs_flags=--v=2,...).
  std::vector<std::string> dcfs_flags;
};
Config cfg;

struct Target {
  std::string name;
  std::string root;  // where the operations run
  uint64_t entries;
};
std::vector<Target> targets;
std::vector<std::unique_ptr<BenchDcfsProcess>> bench_daemons;
std::map<std::string, BenchDcfsProcess *> by_name;

uint64_t Stride(uint64_t n) {
  // Coprime to n, larger than an inode block's worth of entries (a 4 KiB
  // block holds 16 256-byte ext4 inodes), so consecutive operations hit
  // different blocks.
  uint64_t s = kFirstStride;
  while (n % s == 0) s += 2;
  return s;
}

// Calls `visit(name)` for every entry of the directory `dir_fd` except "."
// and "..", read with getdents64. Returns false if the directory cannot be
// read.
template <typename Visit>
bool ForEachEntry(const FileDescriptor &dir_fd, Visit visit) {
  std::vector<char> buf(kDirentBufBytes);
  while (true) {
    absl::StatusOr<ssize_t> n =
        backing::BackingGetdents64(dir_fd, buf.data(), buf.size());
    if (!n.ok()) return false;
    if (*n == 0) return true;
    for (ssize_t pos = 0; pos < *n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      const std::string_view name(entry->d_name);
      if (name == "." || name == "..") continue;
      visit(name);
    }
  }
}

// The objects at and below directory `dir_fd`, each lstat'ed as nftw's
// FTW_PHYS walk does; adds them to `walked`.
void WalkDir(const FileDescriptor &dir_fd, uint64_t &walked) {
  std::vector<std::string> subdirs;
  ForEachEntry(dir_fd, [&](std::string_view name) {
    ++walked;
    absl::StatusOr<struct stat> st =
        backing::BackingFstatat(dir_fd, name, AT_SYMLINK_NOFOLLOW);
    if (st.ok() && S_ISDIR(st->st_mode)) subdirs.emplace_back(name);
  });
  for (const std::string &name : subdirs) {
    absl::StatusOr<FileDescriptor> sub = backing::BackingOpenat(
        dir_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (sub.ok()) WalkDir(*sub, walked);
  }
}

// `find ROOT` through the filesystem under test; returns the number of
// objects found.
uint64_t Walk(const std::string &root) {
  uint64_t walked = 1;  // ROOT itself
  absl::StatusOr<FileDescriptor> dir =
      backing::BackingOpenat(DirFd::Cwd(), root, O_RDONLY | O_DIRECTORY);
  if (dir.ok()) WalkDir(*dir, walked);
  return walked;
}

bool StartDcfs(const std::string &name, const std::string &src,
               const std::vector<std::string> &flags, bool fresh_db = true) {
  auto d = std::make_unique<BenchDcfsProcess>();
  std::string mnt = cfg.mnt_dir + "/" + name;
  std::string db = cfg.cache_dir + "/" + name + ".db";
  if (fresh_db) {
    for (const char *suffix : {"", "-wal", "-shm"}) {
      backing::BackingUnlinkat(DirFd::Cwd(), db + suffix, 0).IgnoreError();
    }
  }
  backing::BackingMkdirat(DirFd::Cwd(), mnt, kDirMode).IgnoreError();
  if (!d->Start(cfg.dcfs, src, db, mnt, flags) ||
      !d->WaitMounted(kMountTimeoutSec)) {
    fprintf(stderr, "dcfs %s did not mount (see /tmp/dcfs-bench.log)\n",
            name.c_str());
    return false;
  }
  by_name[name] = d.get();
  bench_daemons.push_back(std::move(d));
  return true;
}

// The files BM_Write and BM_SetidWrite write, at the top of each backing
// tree, and their modes: an ordinary one, and one with setuid and setgid but
// not group execute, which the kernel never marks S_NOSEC
// (docs/design.md "Caller credentials").
constexpr std::pair<std::string_view, mode_t> kWriteFiles[] = {
    {"write_plain", 0666},
    {"write_setid", 06666},
};

// Creates kWriteFiles in the directory `src`; false if one cannot be made.
bool MakeWriteFiles(const std::string &src) {
  for (const auto &[name, mode] : kWriteFiles) {
    absl::StatusOr<FileDescriptor> fd =
        backing::BackingOpenat(DirFd::Cwd(), absl::StrCat(src, "/", name),
                               O_WRONLY | O_CREAT | O_TRUNC, kFileMode);
    if (!fd.ok() || !backing::BackingFchmod(*fd, mode).ok()) return false;
  }
  return true;
}

bool SetupBench() {
  struct Backing {
    std::string prefix, src;
    uint64_t entries;
  };
  std::vector<Backing> backings = {
      {.prefix = "", .src = cfg.src, .entries = cfg.entries}};
  if (!cfg.slow_src.empty()) {
    backings.push_back(
        {.prefix = "slow_", .src = cfg.slow_src, .entries = cfg.slow_entries});
  }
  for (const auto &b : backings) {
    uint64_t big = std::min(cfg.big, b.entries);
    if (!MakeBenchTree(b.src, b.entries, big) || !MakeWriteFiles(b.src)) {
      return false;
    }
    syscalls::sync();
    targets.push_back(
        {.name = b.prefix + "backing", .root = b.src, .entries = b.entries});
    for (const char *kind : {"dcfs", "dcfs0"}) {
      std::string name = b.prefix + kind;
      std::vector<std::string> flags;
      if (std::string(kind) == "dcfs0") {
        flags = {"--attr_timeout_sec=0", "--entry_timeout_sec=0"};
      }
      flags.insert(flags.end(), cfg.dcfs_flags.begin(), cfg.dcfs_flags.end());
      if (!StartDcfs(name, b.src, flags)) return false;
      std::string mnt = cfg.mnt_dir + "/" + name;
      Walk(mnt);  // warm: dcfs's database now has every entry.
      targets.push_back({.name = name, .root = mnt, .entries = b.entries});
    }
  }
  return true;
}

// -- cycling operations -------------------------------------------------

template <typename Op>
void Cycle(benchmark::State &state, const Target &t, Op op) {
  const uint64_t n = t.entries;
  const uint64_t stride = Stride(n);
  uint64_t i = 0, count = 0;
  BenchDropCaches(kDropCachesAll);
  for (auto _ : state) {
    std::string path = t.root + "/" + BenchEntryPath((i * stride) % n);
    if (!op(path)) {
      state.SkipWithError("operation failed on " + path);
      return;
    }
    ++i;
    if (++count % n == 0) {
      state.PauseTiming();
      BenchDropCaches(kDropCachesAll);
      state.ResumeTiming();
    }
  }
}

void BM_Stat(benchmark::State &state, const Target *t) {
  Cycle(state, *t, [](const std::string &p) {
    return backing::BackingFstatat(DirFd::Cwd(), p).ok();
  });
}

void BM_OpenClose(benchmark::State &state, const Target *t) {
  Cycle(state, *t, [](const std::string &p) {
    return backing::BackingOpenat(DirFd::Cwd(), p, O_RDONLY).ok();
  });
}

void BM_SmallRead(benchmark::State &state, const Target *t) {
  Cycle(state, *t, [](const std::string &p) {
    absl::StatusOr<FileDescriptor> fd =
        backing::BackingOpenat(DirFd::Cwd(), p, O_RDONLY);
    if (!fd.ok()) return false;
    char buf[kReadBufBytes];
    absl::StatusOr<size_t> r = backing::BackingPread(*fd, buf, sizeof buf, 0);
    return r.ok() && *r == kBenchFileBytes;
  });
}

// An eight-component path walk, cold in the kernel (and the backing
// filesystem's) caches each time.
void BM_Lookup(benchmark::State &state, const Target *t) {
  std::string p = t->root + "/" + BenchDeepPath();
  for (auto _ : state) {
    state.PauseTiming();
    BenchDropCaches(kDropCachesAll);
    state.ResumeTiming();
    if (!backing::BackingFstatat(DirFd::Cwd(), p).ok()) {
      state.SkipWithError("stat failed");
      return;
    }
  }
}

// readdir of the large directory, cold.
void BM_Readdir(benchmark::State &state, const Target *t) {
  std::string p = t->root + "/big";
  uint64_t seen = 0;
  for (auto _ : state) {
    state.PauseTiming();
    BenchDropCaches(kDropCachesAll);
    state.ResumeTiming();
    absl::StatusOr<FileDescriptor> d =
        backing::BackingOpenat(DirFd::Cwd(), p, O_RDONLY | O_DIRECTORY);
    if (!d.ok()) {
      state.SkipWithError("opening the directory failed");
      return;
    }
    seen = 2;  // "." and ".."
    if (!ForEachEntry(*d, [&](std::string_view) { ++seen; })) {
      state.SkipWithError("getdents64 failed");
      return;
    }
  }
  state.counters["entries"] = static_cast<double>(seen);
}

// Opens `name` (one of kWriteFiles) for writing, once (dcfs chooses
// passthrough at the open), and overwrites its first MiB in 64 KiB writes
// per iteration, as root (who keeps setuid and setgid, so the mode stays).
// The wall time per iteration is the MiB's: the CPU time is this
// process's alone, without the daemon's.
void WriteMiB(benchmark::State &state, const Target &t, std::string_view name) {
  std::string path = absl::StrCat(t.root, "/", name);
  std::string chunk(kWriteChunkBytes, 'x');
  absl::StatusOr<FileDescriptor> fd =
      backing::BackingOpenat(DirFd::Cwd(), path, O_WRONLY);
  if (!fd.ok()) {
    state.SkipWithError(absl::StrCat("open ", path, " failed"));
    return;
  }
  for (auto _ : state) {
    for (off_t off = 0; off < kMiB; off += std::ssize(chunk)) {
      absl::StatusOr<size_t> n =
          backing::BackingPwrite(*fd, chunk.data(), chunk.size(), off);
      if (!n.ok()) {
        state.SkipWithError(absl::StrCat("write ", path, " failed"));
        return;
      }
      if (*n != chunk.size()) {
        state.SkipWithError(absl::StrCat("short write to ", path));
        return;
      }
    }
  }
}

void BM_Write(benchmark::State &state, const Target *t) {
  WriteMiB(state, *t, kWriteFiles[0].first);
}

void BM_SetidWrite(benchmark::State &state, const Target *t) {
  WriteMiB(state, *t, kWriteFiles[1].first);
}

// -- whole-daemon cases --------------------------------------------------

// Time from exec to the first stat served, on the warm database of the
// "dcfs" instance (cfg.entries entries).
void BM_Startup(benchmark::State &state) {
  BenchDcfsProcess *d = by_name["dcfs"];
  std::string db = cfg.cache_dir + "/dcfs.db";
  std::string mnt = d->mnt();
  d->Stop();
  for (auto _ : state) {
    BenchDcfsProcess p;
    bool ok =
        p.Start(cfg.dcfs, cfg.src, db, mnt, {}) &&
        p.WaitMounted(kStartupTimeoutSec) &&
        backing::BackingFstatat(DirFd::Cwd(), mnt + "/" + BenchDeepPath()).ok();
    state.PauseTiming();
    p.Stop();
    state.ResumeTiming();
    if (!ok) {
      state.SkipWithError("startup failed");
      return;
    }
  }
  state.counters["entries"] = static_cast<double>(cfg.entries);
}

// Time to restart after SIGKILL with `dirty` mutations not yet synced.
void BM_Recovery(benchmark::State &state) {
  std::string mnt = cfg.mnt_dir + "/recovery";
  std::string db = cfg.cache_dir + "/recovery.db";
  backing::BackingMkdirat(DirFd::Cwd(), mnt, kDirMode).IgnoreError();
  backing::BackingUnlinkat(DirFd::Cwd(), db, 0).IgnoreError();
  int round = 0;
  for (auto _ : state) {
    state.PauseTiming();
    BenchDcfsProcess p;
    bool ok =
        p.Start(cfg.dcfs, cfg.src, db, mnt, {"--sync_interval_sec=100000"}) &&
        p.WaitMounted(kStartupTimeoutSec);
    if (ok) {
      std::string dir = mnt + "/recovery" + std::to_string(round++);
      ok = backing::BackingMkdirat(DirFd::Cwd(), dir, kDirMode).ok();
      for (uint64_t i = 0; ok && i < cfg.dirty; ++i) {
        ok =
            backing::BackingOpenat(DirFd::Cwd(), dir + "/f" + std::to_string(i),
                                   O_WRONLY | O_CREAT, kFileMode)
                .ok();
      }
    }
    p.Crash();
    state.ResumeTiming();
    BenchDcfsProcess q;
    ok = ok && q.Start(cfg.dcfs, cfg.src, db, mnt, {}) &&
         q.WaitMounted(kRecoveryTimeoutSec) &&
         backing::BackingFstatat(DirFd::Cwd(), mnt).ok();
    state.PauseTiming();
    q.Stop();
    state.ResumeTiming();
    if (!ok) {
      state.SkipWithError("recovery run failed");
      return;
    }
  }
  state.counters["dirty"] = static_cast<double>(cfg.dirty);
}

// Memory: RSS after `find`, and after the kernel drops its inode cache.
void BM_Memory(benchmark::State &state) {
  for (auto _ : state) {
    state.PauseTiming();
    if (!StartDcfs("memory", cfg.src, {})) {
      state.SkipWithError("mount failed");
      return;
    }
    BenchDcfsProcess *d = by_name["memory"];
    uint64_t rss0 = BenchRssBytes(d->pid());
    state.ResumeTiming();
    uint64_t found = Walk(d->mnt());
    state.PauseTiming();
    uint64_t rss1 = BenchRssBytes(d->pid());
    BenchDropCaches(kDropCachesSlab);
    BenchSleepMicros(kRssSettleMicros);
    uint64_t rss2 = BenchRssBytes(d->pid());
    d->Stop();
    state.counters["rss_mount_MiB"] = static_cast<double>(rss0) / kMiB;
    state.counters["rss_find_MiB"] = static_cast<double>(rss1) / kMiB;
    state.counters["rss_dropped_MiB"] = static_cast<double>(rss2) / kMiB;
    state.counters["bytes_per_inode"] =
        static_cast<double>(rss1 - rss0) / static_cast<double>(found);
    state.counters["objects"] = static_cast<double>(found);
    state.ResumeTiming();
  }
}

void RegisterBenchmarks() {
  using Fn = void (*)(benchmark::State &, const Target *);
  struct Case {
    const char *name;
    Fn fn;
    int full_iterations;  // 0: let google/benchmark choose
  };
  const Case cases[] = {
      {.name = "Stat", .fn = BM_Stat, .full_iterations = 0},
      {.name = "OpenClose", .fn = BM_OpenClose, .full_iterations = 0},
      {.name = "SmallRead", .fn = BM_SmallRead, .full_iterations = 0},
      {.name = "Lookup", .fn = BM_Lookup, .full_iterations = kLookupIterations},
      {.name = "Readdir",
       .fn = BM_Readdir,
       .full_iterations = kReaddirIterations},
      {.name = "Write", .fn = BM_Write, .full_iterations = 0},
      {.name = "SetidWrite", .fn = BM_SetidWrite, .full_iterations = 0},
  };
  for (const Case &c : cases) {
    for (const Target &t : targets) {
      auto *b = benchmark::RegisterBenchmark(std::string(c.name) + "/" + t.name,
                                             c.fn, &t);
      b->Unit(benchmark::kMicrosecond);
      if (cfg.smoke) {
        b->Iterations(1);
      } else if (c.full_iterations != 0) {
        b->Iterations(c.full_iterations);
      }
    }
  }
  auto whole = [](const char *name, void (*fn)(benchmark::State &), int n) {
    auto *b = benchmark::RegisterBenchmark(name, fn);
    b->Unit(benchmark::kMillisecond)->Iterations(cfg.smoke ? 1 : n);
  };
  whole("Startup", BM_Startup, kWholeDaemonRuns);
  whole("Recovery", BM_Recovery, kWholeDaemonRuns);
  whole("Memory", BM_Memory, 1);
}

// Removes `--name=value` flags this file owns from argv; true if `name`
// matched.
bool TakeFlag(const char *arg, const char *name, std::string *value) {
  size_t n = strlen(name);
  if (strncmp(arg, "--", 2) != 0 || strncmp(arg + 2, name, n) != 0) {
    return false;
  }
  const char *rest = arg + 2 + n;  // what follows "--name"
  if (*rest == '=') {
    *value = rest + 1;
    return true;
  }
  if (*rest == '\0') {
    value->clear();
    return true;
  }
  return false;
}

void ParseBenchFlags(int *argc, char **argv) {
  int out = 1;
  for (int i = 1; i < *argc; ++i) {
    std::string v;
    if (TakeFlag(argv[i], "dcfs", &v)) {
      cfg.dcfs = v;
    } else if (TakeFlag(argv[i], "src", &v)) {
      cfg.src = v;
    } else if (TakeFlag(argv[i], "slow_src", &v)) {
      cfg.slow_src = v;
    } else if (TakeFlag(argv[i], "mnt_dir", &v)) {
      cfg.mnt_dir = v;
    } else if (TakeFlag(argv[i], "cache_dir", &v)) {
      cfg.cache_dir = v;
    } else if (TakeFlag(argv[i], "entries", &v)) {
      cfg.entries = strtoull(v.c_str(), nullptr, kDecimalBase);
    } else if (TakeFlag(argv[i], "slow_entries", &v)) {
      cfg.slow_entries = strtoull(v.c_str(), nullptr, kDecimalBase);
    } else if (TakeFlag(argv[i], "big", &v)) {
      cfg.big = strtoull(v.c_str(), nullptr, kDecimalBase);
    } else if (TakeFlag(argv[i], "dirty", &v)) {
      cfg.dirty = strtoull(v.c_str(), nullptr, kDecimalBase);
    } else if (TakeFlag(argv[i], "dcfs_flags", &v)) {
      cfg.dcfs_flags = absl::StrSplit(v, ',', absl::SkipEmpty());
    } else if (TakeFlag(argv[i], "smoke", &v)) {
      cfg.smoke = true;
    } else {
      argv[out++] = argv[i];
    }
  }
  *argc = out;
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  // The helpers are argv[0], the subcommand argv[1], then three arguments:
  // "mktree ROOT ENTRIES BIG" and "dm-delay NAME DEV MS".
  constexpr int kHelperArgc = 5;
  constexpr int kHelperFirstArg = 2;   // ROOT, or NAME
  constexpr int kHelperSecondArg = 3;  // ENTRIES, or DEV
  constexpr int kHelperThirdArg = 4;   // BIG, or MS
  if (argc == kHelperArgc && strcmp(argv[1], "mktree") == 0) {
    return dcfs::MakeBenchTree(
               argv[kHelperFirstArg],
               strtoull(argv[kHelperSecondArg], nullptr, dcfs::kDecimalBase),
               strtoull(argv[kHelperThirdArg], nullptr, dcfs::kDecimalBase))
               ? 0
               : 1;
  }
  if (argc == kHelperArgc && strcmp(argv[1], "dm-delay") == 0) {
    std::string node =
        dcfs::CreateDelayDevice(argv[kHelperFirstArg], argv[kHelperSecondArg],
                                atoi(argv[kHelperThirdArg]));
    if (node.empty()) return 1;
    printf("%s\n", node.c_str());
    return 0;
  }
  dcfs::ParseBenchFlags(&argc, argv);
  benchmark::Initialize(&argc, argv);
  int rc = 0;
  if (!dcfs::SetupBench()) {
    rc = 1;
  } else {
    dcfs::RegisterBenchmarks();
    benchmark::RunSpecifiedBenchmarks();
  }
  for (auto &d : dcfs::bench_daemons) d->Stop();
  benchmark::Shutdown();
  return rc;
}
