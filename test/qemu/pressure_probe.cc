// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What run-qemu.sh asks of the host's pressure stall information (PSI), in
// the modes of main() below. The CPU file is $DCFS_PRESSURE_FILE (else
// /proc/pressure/cpu), the IO file $DCFS_IO_PRESSURE_FILE (else
// /proc/pressure/io); --taskset reads the sysfs directory it is given. A usage
// error: nothing on standard output, a reason on standard error and status 2. A
// file with no usable total is "not available" in the notes.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "test/qemu/environment.h"

namespace {

using ::dcfs::testonly::Environment;

constexpr double kStarvedPercent = 20;

int NoAnswer(const std::string &path, const std::string &reason) {
  std::fprintf(stderr, "pressure_probe: %s: %s\n", path.c_str(),
               reason.c_str());
  return 2;
}

std::string FileOr(const Environment &env, std::string_view name,
                   const char *fallback) {
  return env.Get(name).value_or(fallback);
}

std::string CpuFile(const Environment &env) {
  return FileOr(env, "DCFS_PRESSURE_FILE", "/proc/pressure/cpu");
}

std::string IoFile(const Environment &env) {
  return FileOr(env, "DCFS_IO_PRESSURE_FILE", "/proc/pressure/io");
}

// The "some" total of `path` in microseconds, or nothing: the file cannot be
// read, has no "some" line or total, or the total is not a non-negative
// integer that fits an int64 (SimpleAtoi checks the range).
std::optional<int64_t> ReadTotal(const std::string &path) {
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    std::string_view rest = line;
    if (!absl::ConsumePrefix(&rest, "some ")) {
      continue;
    }
    for (std::string_view field : absl::StrSplit(rest, ' ')) {
      if (absl::ConsumePrefix(&field, "total=")) {
        int64_t total = 0;
        if (absl::SimpleAtoi(field, &total) && total >= 0) {
          return total;
        }
        return std::nullopt;
      }
    }
    return std::nullopt;
  }
  return std::nullopt;
}

// The two totals of `state`, one per line; a line is empty for no total.
std::vector<std::optional<int64_t>> Totals(const std::string &state) {
  std::vector<std::optional<int64_t>> totals(2);
  std::ifstream in(state);
  std::string line;
  for (std::optional<int64_t> &total : totals) {
    int64_t value = 0;
    if (std::getline(in, line) && absl::SimpleAtoi(line, &value)) {
      total = value;
    }
  }
  return totals;
}

std::vector<std::string> Lines(const std::string &path) {
  std::vector<std::string> lines;
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line);
  }
  lines.resize(3);
  return lines;
}

std::string PlainLine(std::string_view line);

// The guest sampler's last ACTIVITY line in `log` without its first word, or
// "" (guest/mem_sampler.h: one a minute of the guest's uptime).
std::string LastActivity(const std::string &log) {
  constexpr std::string_view kActivity = "ACTIVITY ";
  std::string last;
  std::ifstream in(log);
  for (std::string line; std::getline(in, line);) {
    std::string plain = PlainLine(line);
    if (absl::StartsWith(plain, kActivity)) {
      last = plain.substr(kActivity.size());
      last.resize(std::min(last.size(), last.find('\0')));
    }
  }
  return last;
}

std::string Quoted(const std::string &text) {
  return absl::StrCat("'", absl::StrReplaceAll(text, {{"'", "'\\''"}}), "'");
}

// Sets *share (percent of the wall) and returns the note for `label`.
std::string Note(const char *label, const std::string &path,
                 std::optional<int64_t> before, double wall, double *share) {
  const std::optional<int64_t> after = ReadTotal(path);
  *share = 0;
  if (!before || !after) {
    return absl::StrCat(label, " not available (", path, ")");
  }
  const double moved = static_cast<double>(*after - *before) / 1e6;
  *share = 100 * moved / wall;
  return absl::StrFormat("%s %.1f s (%.0f%% of the wall)", label, moved,
                         *share);
}

int Begin(const Environment &env, const std::string &state) {
  std::error_code ignored;
  std::filesystem::remove(state + ".notes", ignored);
  std::ofstream out(state);
  for (const std::string &path : {CpuFile(env), IoFile(env)}) {
    const std::optional<int64_t> total = ReadTotal(path);
    out << (total ? absl::StrCat(*total) : "") << "\n";
  }
  return out ? 0 : NoAnswer(state, "cannot be written");
}

int End(const Environment &env, const std::string &state, double start,
        double end, const std::string &log) {
  const std::vector<std::optional<int64_t>> before = Totals(state);
  const double wall = end - start;
  double cpu_share = 0;
  double io_share = 0;
  const std::string cpu =
      Note("host CPU pressure", CpuFile(env), before[0], wall, &cpu_share);
  const std::string io =
      Note("IO pressure", IoFile(env), before[1], wall, &io_share);
  const bool starved = cpu_share >= kStarvedPercent;
  const std::string tag = starved ? " [load-starved]" : "";
  std::ofstream(state + ".notes") << cpu << "\n" << io << "\n" << tag << "\n";
  std::ofstream(state + ".activity") << LastActivity(log) << "\n";
  std::printf("LOAD_NOTE=%s\nLOAD_TAG=%s\n", Quoted(cpu).c_str(),
              Quoted(tag).c_str());
  if (starved) {
    const std::string message = absl::StrFormat(
        "run-qemu.sh: load-starved: the host had a task waiting for a CPU "
        "for %.0f%% or more of this run's wall time (%s): a timeout or a "
        "slow run here is the host's load",
        kStarvedPercent, cpu);
    std::fprintf(stderr, "%s\n", message.c_str());
    std::ofstream(log, std::ios::app) << message << "\n";
  }
  return 0;
}

// The Bazel test shard of this run (TEST_TOTAL_SHARDS, TEST_SHARD_INDEX), or
// nothing: Bazel gives an unsharded test no count or a count of 0.
struct Shard {
  int total;
  int index;  // from 0
  std::string Label() const { return absl::StrCat(index + 1, "/", total); }
};

// TEST_TOTAL_SHARDS, or 0 for a run that is not sharded.
int TotalShards(const Environment &env) {
  const std::optional<std::string> text = env.Get("TEST_TOTAL_SHARDS");
  int total = 0;
  return text && absl::SimpleAtoi(*text, &total) && total > 0 ? total : 0;
}

std::optional<Shard> ShardOfEnv(const Environment &env) {
  Shard shard{TotalShards(env), 0};
  if (shard.total == 0) return std::nullopt;
  const std::optional<std::string> index_text = env.Get("TEST_SHARD_INDEX");
  if (!index_text || !absl::SimpleAtoi(*index_text, &shard.index) ||
      shard.index < 0 || shard.index >= shard.total) {
    return std::nullopt;
  }
  return shard;
}

// Whether `budgets` (a file of lines that begin with a target) has a line for
// `target`.
bool HasLineFor(const std::string &budgets, std::string_view target) {
  std::ifstream in(budgets);
  std::string line;
  while (std::getline(in, line)) {
    if (absl::StartsWith(line, absl::StrCat(target, " "))) return true;
  }
  return false;
}

// --shard CPU_BUDGETS IO_BUDGETS: for a sharded run (the file Bazel names in
// TEST_SHARD_STATUS_FILE is touched first, which says the runner supports
// sharding),
// the kernel command-line words that give the guest's gtest its shard; for any
// other, nothing. Status 1 and the reason on standard error for a run of a
// target that has a line in a budgets file (an empty name: no such file): a
// budget is for the whole target, and a shard does a share of its work.
// Bazel's own values that are not a shard (an index out of the count) fail.
int ShardWords(const Environment &env, const std::string &cpu_budgets,
               const std::string &io_budgets) {
  if (TotalShards(env) == 0) return 0;
  // Touched before any refusal, so that Bazel reports the refusal and not
  // that the runner does not support sharding.
  if (const std::optional<std::string> status =
          env.Get("TEST_SHARD_STATUS_FILE")) {
    std::ofstream(*status, std::ios::app);
  }
  const std::optional<Shard> shard = ShardOfEnv(env);
  if (!shard) {
    std::fprintf(stderr,
                 "run-qemu.sh: TEST_SHARD_INDEX is not a shard of "
                 "TEST_TOTAL_SHARDS=%d\n",
                 TotalShards(env));
    return 1;
  }
  const std::optional<std::string> target = env.Get("TEST_TARGET");
  for (const std::string &file : {cpu_budgets, io_budgets}) {
    if (target && !file.empty() && HasLineFor(file, *target)) {
      std::fprintf(stderr,
                   "run-qemu.sh: %s has budget lines in %s and shard_count: "
                   "a budget is for the whole target, not for a shard of it\n",
                   target->c_str(),
                   std::filesystem::path(file).filename().c_str());
      return 1;
    }
  }
  std::printf(" GTEST_TOTAL_SHARDS=%d GTEST_SHARD_INDEX=%d", shard->total,
              shard->index);
  return 0;
}

int Verdict(const Environment &env, const std::string &state,
            std::string text) {
  const std::vector<std::string> notes = Lines(state + ".notes");
  std::string_view body = text;
  const bool not_passed = absl::StartsWith(body, "FAIL") ||
                          absl::StartsWith(body, "HANG-SUSPECTED");
  if (not_passed && !notes[0].empty() && absl::ConsumeSuffix(&body, ")")) {
    std::string activity;
    std::getline(std::ifstream(state + ".activity"), activity);
    text = absl::StrCat(body, "; ", notes[0], ", ", notes[1],
                        activity.empty() ? "" : "; last guest activity ",
                        activity, ")");
  }
  // A shard's verdict says which, so that the verdicts of one target are not
  // read as one run.
  const std::optional<Shard> shard = ShardOfEnv(env);
  const std::string which =
      shard ? absl::StrCat(" [shard ", shard->Label(), "]") : "";
  std::printf("%s%s%s\n", text.c_str(), which.c_str(), notes[2].c_str());
  return 0;
}

bool IsExecutableFile(const std::string &candidate) {
  std::error_code error;
  return std::filesystem::is_regular_file(candidate, error) &&
         access(candidate.c_str(), X_OK) == 0;
}

// Whether `program` is an executable file in a directory of $PATH, as the
// shell's `command -v` finds it (an empty element is the current directory).
bool OnPath(const Environment &env, std::string_view program) {
  const std::optional<std::string> path = env.Get("PATH");
  if (!path) {
    return false;
  }
  for (std::string_view dir : absl::StrSplit(*path, ':')) {
    if (IsExecutableFile(absl::StrCat(dir.empty() ? "." : dir, "/", program))) {
      return true;
    }
  }
  return false;
}

// The taskset to pin with: the file $DCFS_TASKSET names (run-qemu.sh's PATH
// is a directory of the declared busybox's applets, which has no taskset), or
// "taskset" when $PATH has one; empty when there is none.
std::string TasksetProgram(const Environment &env) {
  const std::optional<std::string> named = env.Get("DCFS_TASKSET");
  if (named && !named->empty()) {
    return IsExecutableFile(*named) ? *named : "";
  }
  return OnPath(env, "taskset") ? "taskset" : "";
}

// The first CPU of each thread_siblings_list under `sysfs` (cpu<N>/topology/),
// sorted numerically, each once: one logical CPU per physical core.
std::vector<int> NonSmtCpus(const std::string &sysfs) {
  std::vector<int> cpus;
  std::error_code error;
  std::filesystem::directory_iterator entries(sysfs, error);
  for (; !error && entries != std::filesystem::directory_iterator();
       entries.increment(error)) {
    const std::string name = entries->path().filename();
    if (!absl::StartsWith(name, "cpu") || name.size() < 4 ||
        !absl::ascii_isdigit(static_cast<unsigned char>(name[3]))) {
      continue;
    }
    std::ifstream in(entries->path() / "topology" / "thread_siblings_list");
    std::string line;
    int first = 0;
    if (!in || !std::getline(in, line)) {
      continue;
    }
    // sed 's/[,-].*//' of the old shell: the text before the first ',' or '-'.
    const std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAnyChar(",-"));
    if (absl::SimpleAtoi(fields[0], &first)) {
      cpus.push_back(first);
    }
  }
  absl::c_sort(cpus);
  cpus.erase(std::unique(cpus.begin(), cpus.end()), cpus.end());
  return cpus;
}

// The host's CPU, for the run's log: the first "model name" of the file
// DCFS_CPUINFO names (/proc/cpuinfo), and how many CPUs it lists. An emulated
// guest ran at under half speed in one run of eight on the executors with no
// CPU pressure (docs/plan/notes/test-times-2026-12-12.md); the machines
// differ, and a slow run could not say which it had.
std::string HostCpu(const Environment &env) {
  std::ifstream in(env.Get("DCFS_CPUINFO").value_or("/proc/cpuinfo"));
  std::string model = "unknown";
  int cpus = 0;
  for (std::string line; std::getline(in, line);) {
    if (!absl::StartsWith(line, "model name")) continue;
    const size_t colon = line.find(':');
    if (cpus++ == 0 && colon != line.npos) {
      model = std::string(absl::StripAsciiWhitespace(line.substr(colon + 1)));
    }
  }
  return absl::StrCat(model, " (", cpus, " listed)");
}

// --taskset SYSFS LOG: the prefix that pins QEMU to non-SMT cores (nothing
// unless DCFS_PIN_NON_SMT=1, there is a taskset (TasksetProgram) and SYSFS is
// a directory),
// and the lines the run's serial log gets, appended to LOG: the host's CPU
// and the pinning.
int Taskset(const Environment &env, const std::string &sysfs,
            const std::string &log) {
  std::vector<int> cpus;
  const std::string taskset = TasksetProgram(env);
  const std::optional<std::string> pin = env.Get("DCFS_PIN_NON_SMT");
  if (pin == "1" && !taskset.empty() && std::filesystem::is_directory(sysfs)) {
    cpus = NonSmtCpus(sysfs);
  }
  std::ofstream out(log, std::ios::app);
  out << "run-qemu.sh: host CPU: " << HostCpu(env) << "\n";
  if (cpus.empty()) {
    out << "run-qemu.sh: CPU affinity: unpinned\n";
    return 0;
  }
  const std::string list = absl::StrJoin(cpus, ",");
  out << "run-qemu.sh: CPU affinity: pinned to non-SMT cores (" << list
      << ")\n";
  std::printf("%s -c %s\n", taskset.c_str(), list.c_str());
  return 0;
}

// `line` without its ANSI control sequences (ESC [ ... and a final byte: the
// colours gtest gives its lines when the guest's console is a terminal, an
// erase-line) and without CRs.
std::string PlainLine(std::string_view line) {
  std::string plain;
  for (size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '\x1b' && i + 1 < line.size() && line[i + 1] == '[') {
      // A control sequence ends at its first byte from '@' to '~'.
      size_t end = i + 2;
      while (end < line.size() && (line[end] < '@' || line[end] > '~')) ++end;
      if (end < line.size()) {
        i = end;
        continue;
      }
    }
    if (line[i] != '\r') plain.push_back(line[i]);
  }
  return plain;
}

// The check a log line says was skipped, with the rest of the line as the
// reason, or nothing: "TEST NAME SKIP (reason)" of guest/lib.sh's skip, or
// gtest's "[  SKIPPED ] Suite.Test (N ms)" (its summary lines, "1 test,
// listed below:", name no test).
std::optional<std::pair<std::string, std::string>> SkippedCheck(
    std::string_view line) {
  constexpr std::string_view kGtest = "[  SKIPPED ] ";
  if (absl::ConsumePrefix(&line, kGtest)) {
    const size_t space = line.find(' ');
    const std::string_view name = line.substr(0, space);
    uint32_t count = 0;
    if (name.empty() || absl::SimpleAtoi(name, &count)) return std::nullopt;
    return std::make_pair(
        std::string(name),
        space == line.npos ? "" : std::string(line.substr(space + 1)));
  }
  if (!absl::ConsumePrefix(&line, "TEST ")) return std::nullopt;
  const size_t space = line.find(' ');
  std::string_view after = space == line.npos ? "" : line.substr(space);
  if (!absl::ConsumePrefix(&after, " SKIP")) return std::nullopt;
  if (!after.empty() && after[0] != ' ') return std::nullopt;
  return std::make_pair(std::string(line.substr(0, space)),
                        std::string(absl::StripPrefix(after, " ")));
}

// The gtest case a log line says started ("[ RUN      ] Suite.Test"), or "".
std::string_view RanCase(std::string_view line) {
  return absl::ConsumePrefix(&line, "[ RUN      ] ") ? line : "";
}

// --skips ARGS LOG|DIR...: whether the checks the logs say they skipped (see
// SkippedCheck) are the names run-qemu.sh's own arguments, ARGS, give in
// `--expected-skips=A,B` (none if absent; a "?A" may also not skip, which
// is reported). A DIR stands for its boot*.log
// files. Status 0 if so, else 1 and on standard error what differs, with the
// guest's reason for a skip. A check that skips in one boot and passes in
// another is skipped. The child of a run of several boots (it has --log-name)
// is not compared: its parent compares over all the boots. A log can hold NUL
// bytes, CRs and colours. A shard's run is held to its own cases (below).
int Skips(const Environment &env, const std::string &args,
          std::vector<std::string> logs) {
  std::string list;
  for (std::string_view word : absl::StrSplit(args, ' ', absl::SkipEmpty())) {
    if (word == "--log-name") return 0;
    if (absl::ConsumePrefix(&word, "--expected-skips=")) {
      list = std::string(word);
    }
  }
  std::vector<std::string> files;
  for (const std::string &log : logs) {
    if (!std::filesystem::is_directory(log)) {
      files.push_back(log);
      continue;
    }
    for (const auto &entry : std::filesystem::directory_iterator(log)) {
      const std::string name = entry.path().filename().string();
      if (absl::StartsWith(name, "boot") && absl::EndsWith(name, ".log")) {
        files.push_back(entry.path().string());
      }
    }
    absl::c_sort(files);
  }
  std::vector<std::pair<std::string, std::string>> seen;  // name, reason
  std::vector<std::string> ran;
  for (const std::string &file : files) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
      const std::string plain = PlainLine(line);
      if (auto skipped = SkippedCheck(plain)) {
        seen.push_back(*std::move(skipped));
      } else if (const std::string_view name = RanCase(plain); !name.empty()) {
        ran.emplace_back(name);
      }
    }
  }
  // In a sharded run (TEST_TOTAL_SHARDS) a listed name with no "[ RUN      ]"
  // line in the logs is another shard's case: it did not start here, so it is
  // not held to skip here.
  const bool sharded = TotalShards(env) > 0;
  auto ours = [&](const std::string &name) {
    return !sharded || absl::c_linear_search(ran, name);
  };
  std::vector<std::string> expected;
  std::vector<std::string> may_pass;  // "?NAME": may skip or pass
  for (std::string_view name : absl::StrSplit(list, ',', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&name, "?")) {
      may_pass.emplace_back(name);
    } else {
      expected.emplace_back(name);
    }
  }
  bool matches = true;
  std::vector<std::string> reported;
  for (const auto &[name, reason] : seen) {
    if (absl::c_linear_search(expected, name) ||
        absl::c_linear_search(may_pass, name) ||
        absl::c_linear_search(reported, name)) {
      continue;
    }
    reported.push_back(name);
    matches = false;
    std::fprintf(stderr,
                 "run-qemu.sh: skipped but not in expected_skips: %s %s\n",
                 name.c_str(), reason.c_str());
  }
  for (const std::string &name : expected) {
    if (absl::c_any_of(seen, [&](const auto &s) { return s.first == name; }) ||
        !ours(name)) {
      continue;
    }
    matches = false;
    std::fprintf(stderr, "run-qemu.sh: in expected_skips but not skipped: %s\n",
                 name.c_str());
  }
  for (const std::string &name : may_pass) {
    if (ours(name) &&
        absl::c_none_of(seen, [&](const auto &s) { return s.first == name; })) {
      std::fprintf(stderr,
                   "run-qemu.sh: listed as may pass, and did not skip: %s\n",
                   name.c_str());
    }
  }
  return matches ? 0 : 1;
}

// A line holding "BUG:" or "Oops:"/"Oops " at its start or after a space or
// a "]" (a kernel message after its timestamp).
bool HasBugOrOops(std::string_view line) {
  for (std::string_view word : {"BUG:", "Oops:", "Oops "}) {
    for (size_t at = line.find(word); at != line.npos;
         at = line.find(word, at + 1)) {
      if (at == 0 || line[at - 1] == ']' || line[at - 1] == ' ') return true;
    }
  }
  return false;
}

// --boot-check MEM LOG: run-qemu.sh's checks that the guest got to its
// verdict. Status 10 for a guest that ran out of memory (the lines are on
// standard error; the caller says FAIL), 11 for one that died booting or
// printed no MEM line (the same; the caller's failed()), else 0. A guest
// whose RAM is too small for its own initramfs dies in the kernel, before
// init, so the hint about mem= is for it, and not for one that oopsed first.
// (A truncated unpack can still leave an init that runs, so a failed unpack
// fails a run whatever else the log holds.)
int BootCheck(const std::string &mem, const std::string &log) {
  std::ifstream in(log, std::ios::binary);
  std::vector<std::string> oom, died;
  bool unpack_failed = false, mem_line = false, bug_or_oops = false;
  bool boot_died = false;
  std::string line;
  while (std::getline(in, line)) {
    const bool is_oom =
        absl::StartsWith(line, "MEM-OOM:") ||
        absl::StrContains(line, "System is deadlocked on memory") ||
        absl::StrContains(line, "Out of memory and no killable");
    if (is_oom) oom.push_back(line);
    const bool is_died =
        absl::StrContains(line, "Initramfs unpacking failed") ||
        absl::StrContains(line, "Unable to mount root fs") ||
        absl::StrContains(line, "Kernel panic");
    unpack_failed |= absl::StrContains(line, "Initramfs unpacking failed");
    mem_line |= absl::StartsWith(line, "MEM total=");
    const bool is_bug = HasBugOrOops(line);
    bug_or_oops |= is_bug;
    boot_died |= is_died;
    if ((is_died || is_bug) && died.size() < 5) died.push_back(line);
  }
  if (!oom.empty()) {
    std::fprintf(stderr,
                 "run-qemu.sh: ERROR: the guest ran out of memory (-m %s MiB); "
                 "the lines:\n",
                 mem.c_str());
    for (size_t i = 0; i < oom.size() && i < 10; ++i) {
      std::fprintf(stderr, "%s\n", oom[i].c_str());
    }
    std::fprintf(stderr,
                 "run-qemu.sh: raise this test's mem= "
                 "(test/qemu/qemu_test.bzl, README.md)\n");
    return 10;
  }
  if (!unpack_failed && mem_line) return 0;
  if (!boot_died) {
    std::fprintf(stderr,
                 "run-qemu.sh: no MEM line in the serial log (guest/init's "
                 "memory sampler)\n");
    return 11;
  }
  std::fprintf(
      stderr, "run-qemu.sh: ERROR: the guest died while booting; the lines:\n");
  for (const std::string &shown : died)
    std::fprintf(stderr, "%s\n", shown.c_str());
  if (unpack_failed || !bug_or_oops) {
    std::fprintf(stderr,
                 "run-qemu.sh: -m %s MiB is probably too little for the "
                 "initramfs (the unpacked archive lives in RAM); raise this "
                 "test's mem= (test/qemu/README.md)\n",
                 mem.c_str());
  }
  return 11;
}

// --now: the wall clock as seconds since the epoch and nine decimals, the form
// of `date +%s.%N`; --epoch: its whole seconds, that of `date +%s`.
int Now(bool whole) {
  const auto since_epoch = std::chrono::system_clock::now().time_since_epoch();
  const auto nanos =
      std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch);
  constexpr int64_t kNanosPerSecond = 1000000000;
  if (whole) {
    std::printf("%lld\n",
                static_cast<long long>(nanos.count() / kNanosPerSecond));
    return 0;
  }
  std::printf("%lld.%09lld\n",
              static_cast<long long>(nanos.count() / kNanosPerSecond),
              static_cast<long long>(nanos.count() % kNanosPerSecond));
  return 0;
}

}  // namespace

// --begin STATE: the totals of both files in STATE. --end STATE START END LOG:
// the shell assignments LOAD_NOTE and LOAD_TAG for how much of the wall (START
// to END, seconds) the pressure was since --begin, the notes in STATE.notes
// and, for a run the host's CPU starved, a message on standard error and in
// LOG. --verdict STATE TEXT: TEXT with the notes in a FAIL's or a
// HANG-SUSPECTED's parentheses and the tag at its end. --taskset SYSFS LOG: the
// `taskset -c LIST` prefix that pins QEMU to non-SMT cores, if
// DCFS_PIN_NON_SMT=1 asks for it, and its line in LOG. --shard,
// --skips and --boot-check: see ShardWords, Skips and BootCheck above. --now
// and --epoch: the wall clock (see Now).
int main(int argc, char **argv, char **envp) {
  std::vector<std::string_view> assignments;
  for (char **entry = envp; *entry != nullptr; ++entry) {
    assignments.emplace_back(*entry);
  }
  const Environment env = Environment::FromAssignments(assignments);
  const std::string mode = argc > 1 ? argv[1] : "";
  if ((mode == "--now" || mode == "--epoch") && argc == 2) {
    return Now(mode == "--epoch");
  }
  if (mode == "--begin" && argc == 3) {
    return Begin(env, argv[2]);
  }
  double start = 0;
  double end = 0;
  if (mode == "--end" && argc == 6 && absl::SimpleAtod(argv[3], &start) &&
      absl::SimpleAtod(argv[4], &end)) {
    return End(env, argv[2], start, end, argv[5]);
  }
  if (mode == "--verdict" && argc == 4) {
    return Verdict(env, argv[2], argv[3]);
  }
  if (mode == "--taskset" && argc == 4) {
    return Taskset(env, argv[2], argv[3]);
  }
  if (mode == "--shard" && argc == 4) {
    return ShardWords(env, argv[2], argv[3]);
  }
  if (mode == "--skips" && argc >= 3) {
    return Skips(env, argv[2], std::vector<std::string>(argv + 3, argv + argc));
  }
  if (mode == "--boot-check" && argc == 4) {
    return BootCheck(argv[2], argv[3]);
  }
  return NoAnswer(
      mode,
      "usage: --begin STATE | --end STATE START END LOG | --verdict "
      "STATE TEXT | --taskset SYSFS LOG | --shard CPU_BUDGETS IO_BUDGETS | "
      "--skips ARGS LOG... | --boot-check MEM LOG | --now | --epoch");
}
