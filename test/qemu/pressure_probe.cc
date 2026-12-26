// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What run-qemu.sh asks of the host's pressure stall information (PSI), in
// the modes of main() below. The CPU file is $DCFS_PRESSURE_FILE (else
// /proc/pressure/cpu), the IO file $DCFS_IO_PRESSURE_FILE (else
// /proc/pressure/io); --taskset reads the sysfs directory it is given. A usage
// error: nothing on standard output, a reason on standard error and status 2. A
// file with no usable total is "not available" in the notes.
// include-cleaner attributes CLOCK_REALTIME to this header,
// not <ctime>.
#include <bits/time.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "test/qemu/deadlock_verdict.h"
#include "test/qemu/environment.h"
#include "test/qemu/gtest_filter_word.h"
#include "test/qemu/null_terminated_span.h"
#include "test/qemu/seeded_uuid.h"
#include "test/qemu/skip_check.h"
#include "test/qemu/sysrq_dump.h"

namespace {

using ::dcfs::Environment;

// The "some" total of a PSI file is in microseconds (the kernel's
// Documentation/accounting/psi.rst).
constexpr double kMicrosPerSecond = 1e6;
// A percent of the wall: a hundredth of it (the definition of a percent).
constexpr double kPercent = 100;
constexpr double kStarvedPercent = 20;
// The notes file has three lines: the CPU note, the IO note and the tag.
constexpr size_t kNotesLines = 3;
// The sysfs name of a CPU directory is this prefix and then its number.
constexpr std::string_view kCpuPrefix = "cpu";
// BootCheck prints at most this many lines of each kind: chosen, so that a
// log that is all OOM does not flood the run's output.
constexpr size_t kMaxOomLines = 10;
constexpr size_t kMaxDiedLines = 5;
// A kernel oops block (registers, Code:, Call Trace) is about 60 lines;
// twice that bounds a log that never prints the end marker.
constexpr size_t kMaxOopsBlockLines = 120;
// BootCheck's statuses: out of memory (run-qemu.sh tests for this one) and a
// guest that died or printed no MEM line (run-qemu.sh's failed()).
constexpr int kExitOutOfMemory = 10;
constexpr int kExitNoVerdict = 11;

// The argc of each mode counts argv[0] (the program) and the mode itself; an
// index is an argv position. Chosen: the usage line in main lists the operands
// of each mode in this order.
constexpr size_t kBeginArgc = 3;
constexpr size_t kMkfsMinArgc = 4;
constexpr size_t kMkfsFstypeIndex = 2;
constexpr size_t kMkfsImageIndex = 3;
constexpr size_t kMkfsFirstWordIndex = 4;
// The seed of the ext4 disks' UUIDs, the UML runner's default (uml_seed), and
// the end of an image's file name.
constexpr std::string_view kDiskSeed = "dcf5";
constexpr std::string_view kImageSuffix = ".img";
constexpr size_t kEndArgc = 6;
constexpr size_t kEndStartIndex = 3;
constexpr size_t kEndEndIndex = 4;
constexpr size_t kEndLogIndex = 5;
constexpr size_t kVerdictArgc = 4;
constexpr size_t kVerdictTextIndex = 3;
constexpr size_t kTasksetArgc = 4;
constexpr size_t kTasksetLogIndex = 3;
constexpr size_t kShardArgc = 3;
constexpr size_t kBootLineArgc = 3;
constexpr size_t kSkipsMinArgc = 3;
constexpr size_t kSkipsFirstLogIndex = 3;
constexpr size_t kBootCheckArgc = 4;
constexpr size_t kBootCheckLogIndex = 3;

int NoAnswer(const std::string &path, std::string_view reason) {
  absl::FPrintF(stderr, "pressure_probe: %s: %s\n", path, reason);
  return 2;
}

std::string FileOr(const Environment &env, std::string_view name,
                   std::string_view fallback) {
  return env.Get(name).value_or(std::string(fallback));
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
  lines.resize(kNotesLines);
  return lines;
}

using ::dcfs::PlainLine;
using ::dcfs::RanCase;
using ::dcfs::SkippedCheck;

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
std::string Note(std::string_view label, const std::string &path,
                 std::optional<int64_t> before, double wall, double *share) {
  std::optional<int64_t> after = ReadTotal(path);
  *share = 0;
  if (!before || !after) {
    return absl::StrCat(label, " not available (", path, ")");
  }
  double moved = static_cast<double>(*after - *before) / kMicrosPerSecond;
  *share = kPercent * moved / wall;
  return absl::StrFormat("%s %.1f s (%.0f%% of the wall)", label, moved,
                         *share);
}

// The file run-qemu.sh makes when a run's limit passes (sysrq_dump.h): beside
// STATE.
std::string TimedOutOf(const std::string &state) {
  return absl::StrCat(state.substr(0, state.rfind('/')), "/timed-out");
}

int Begin(const Environment &env, const std::string &state) {
  // An earlier boot's limit and dump (boots share the directory) are not this
  // one's.
  if (absl::Status forgotten = dcfs::ForgetLimit(TimedOutOf(state));
      !forgotten.ok()) {
    return NoAnswer(state, forgotten.ToString());
  }
  std::error_code ignored;
  std::filesystem::remove(state + ".notes", ignored);
  std::ofstream out(state);
  for (const std::string &path : {CpuFile(env), IoFile(env)}) {
    std::optional<int64_t> total = ReadTotal(path);
    out << (total ? absl::StrCat(*total) : "") << "\n";
  }
  return out ? 0 : NoAnswer(state, "cannot be written");
}

int End(const Environment &env, const std::string &state, double start,
        double end, const std::string &log) {
  // A run that timed out is judged by its log as of the limit (sysrq_dump.h);
  // the lines of what is cut off that run-qemu.sh must still see go back at
  // the end, with the starved note.
  std::vector<std::string> kept;
  absl::StatusOr<std::vector<std::string>> cut =
      dcfs::CutLogAtLimit(TimedOutOf(state), log);
  if (cut.ok()) {
    kept = *std::move(cut);
  } else {
    absl::FPrintF(stderr, "pressure_probe: cutting the log: %s\n",
                  cut.status().ToString());
  }
  std::vector<std::optional<int64_t>> before = Totals(state);
  double wall = end - start;
  double cpu_share = 0;
  double io_share = 0;
  std::string cpu =
      Note("host CPU pressure", CpuFile(env), before[0], wall, &cpu_share);
  std::string io = Note("IO pressure", IoFile(env), before[1], wall, &io_share);
  bool starved = cpu_share >= kStarvedPercent;
  std::string tag = starved ? " [load-starved]" : "";
  std::ofstream(state + ".notes") << cpu << "\n" << io << "\n" << tag << "\n";
  std::ofstream(state + ".activity") << LastActivity(log) << "\n";
  absl::PrintF("LOAD_NOTE=%s\nLOAD_TAG=%s\n", Quoted(cpu), Quoted(tag));
  std::string appended = absl::StrJoin(kept, "\n");
  if (!appended.empty()) appended.push_back('\n');
  if (starved) {
    std::string message = absl::StrFormat(
        "run-qemu.sh: load-starved: the host had a task waiting for a CPU "
        "for %.0f%% or more of this run's wall time (%s): a timeout or a "
        "slow run here is the host's load",
        kStarvedPercent, cpu);
    absl::FPrintF(stderr, "%s\n", message);
    absl::StrAppend(&appended, message, "\n");
  }
  if (!appended.empty()) std::ofstream(log, std::ios::app) << appended;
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
  std::optional<std::string> text = env.Get("TEST_TOTAL_SHARDS");
  int total = 0;
  return text && absl::SimpleAtoi(*text, &total) && total > 0 ? total : 0;
}

std::optional<Shard> ShardOfEnv(const Environment &env) {
  Shard shard{.total = TotalShards(env), .index = 0};
  if (shard.total == 0) return std::nullopt;
  std::optional<std::string> index_text = env.Get("TEST_SHARD_INDEX");
  if (!index_text || !absl::SimpleAtoi(*index_text, &shard.index) ||
      shard.index < 0 || shard.index >= shard.total) {
    return std::nullopt;
  }
  return shard;
}

// For a sharded run (the file Bazel names in TEST_SHARD_STATUS_FILE is touched
// first, which says the runner supports sharding), the kernel command-line
// words that give the guest's gtest its shard; for any other, nothing.
// Bazel's own values that are not a shard (an index out of the count) fail
// with status 1 and the reason on standard error.
int ShardWordsOfRun(const Environment &env) {
  if (TotalShards(env) == 0) return 0;
  // Touched before the refusal, so that Bazel reports it and not that the
  // runner does not support sharding.
  if (std::optional<std::string> status = env.Get("TEST_SHARD_STATUS_FILE")) {
    std::ofstream(*status, std::ios::app);
  }
  std::optional<Shard> shard = ShardOfEnv(env);
  if (!shard) {
    absl::FPrintF(stderr,
                  "run-qemu.sh: TEST_SHARD_INDEX is not a shard of "
                  "TEST_TOTAL_SHARDS=%d\n",
                  TotalShards(env));
    return 1;
  }
  absl::PrintF(" GTEST_TOTAL_SHARDS=%d GTEST_SHARD_INDEX=%d", shard->total,
               shard->index);
  return 0;
}

// --shard unit=0|unit=1: the words Bazel's sharding and `bazel test
// --test_filter` (TESTBRIDGE_TEST_ONLY, F1560) add to the guest's kernel
// command line, a leading space on each; the operand is run-qemu.sh's UNIT,
// and unit=0 is a script guest (a filter then has nothing to filter). Status 1
// and the reason on standard error when the run cannot be given them.
int ShardWords(const Environment &env, std::string_view guest) {
  int status = ShardWordsOfRun(env);
  if (status != 0) return status;
  absl::StatusOr<std::string> filter =
      dcfs::GuestFilterWord(env.Get("TESTBRIDGE_TEST_ONLY"), guest == "unit=0");
  if (!filter.ok()) {
    absl::FPrintF(stderr, "run-qemu.sh: %s\n", filter.status().ToString());
    return 1;
  }
  if (!filter->empty()) absl::PrintF(" %s", *filter);
  return 0;
}

// --boot-line LINE: LINE, the guest's whole kernel command line, and the words
// that keep the kernel's own timers out of a test's verdict (kNoKernelTimers),
// or status 1 and why. x86's COMMAND_LINE_SIZE is 2048, with the NUL (Linux
// v6.18 arch/x86/include/asm/setup.h), and the kernel copies that many bytes of
// the line QEMU hands it and no more (arch/x86/kernel/head64.c copies
// COMMAND_LINE_SIZE; setup.c's strscpy cuts the rest), so a longer line loses
// its last words without a word: a run of the wrong cases, or of none.
constexpr size_t kCommandLineSize = 2048;

// No kernel timer judges a test (F4064, test/qemu/README.md, "A quiet
// kernel"): no clocksource watchdog (tsc=reliable) and no RCU stall report
// (normal, expedited and tasks). They stand in front of a " -- " should a
// boot line ever have one, or they would go to init (none does today).
constexpr std::string_view kNoKernelTimers =
    " tsc=reliable rcupdate.rcu_cpu_stall_suppress=1"
    " rcupdate.rcu_task_stall_timeout=0";

int BootLine(std::string_view line) {
  if (line.size() + kNoKernelTimers.size() >= kCommandLineSize) {
    absl::FPrintF(stderr,
                  "run-qemu.sh: the guest's kernel command line is %d bytes; "
                  "the kernel keeps %d of them (x86 COMMAND_LINE_SIZE = 2048 "
                  "with the NUL, Linux arch/x86/include/asm/setup.h) and cuts "
                  "the rest without a word: shorten --test_filter or the "
                  "target's words\n",
                  line.size() + kNoKernelTimers.size(), kCommandLineSize - 1);
    return 1;
  }
  absl::PrintF("%s%s", line, kNoKernelTimers);
  return 0;
}

// run-qemu.sh's plain "FAIL (see LOG)" for a log in which the guest found its
// own deadlock says so, with the tasks and what to do (deadlock_verdict.h); any
// other failure keeps its words.
std::string WithDeadlock(const Environment &env, std::string text) {
  std::optional<std::string> log = env.Get("LOG");
  if (!log.has_value() || text != absl::StrCat("FAIL (see ", *log, ")")) {
    return text;
  }
  std::optional<std::vector<dcfs::DeadlockedTask>> tasks =
      dcfs::DeadlockInLog(dcfs::ReadProcFile(*log).value_or(""));
  if (!tasks.has_value()) return text;
  return absl::StrCat("FAIL (", dcfs::DeadlockVerdictText(*tasks), "; see ",
                      *log, ")");
}

int Verdict(const Environment &env, const std::string &state,
            std::string text) {
  text = WithDeadlock(env, std::move(text));
  std::vector<std::string> notes = Lines(state + ".notes");
  std::string_view body = text;
  bool not_passed = absl::StartsWith(body, "FAIL") ||
                    absl::StartsWith(body, "HANG-SUSPECTED");
  // That the verdict was a hang is what a test meant to hang needs of its run.
  if (absl::StartsWith(body, "HANG-SUSPECTED")) {
    dcfs::NoteHang(TimedOutOf(state));
  }
  // What a time limit is, and what a healthy test it stops needs.
  if (absl::StartsWith(body, "HANG-SUSPECTED (guest limit ")) {
    absl::FPrintF(stderr,
                  "run-qemu.sh: this is a time limit, the test's timeout "
                  "class, set in test/qemu/guest_limits.bzl; a healthy slow "
                  "test is raised there, with its measured run time\n");
  }
  if (not_passed && !notes[0].empty() && absl::ConsumeSuffix(&body, ")")) {
    std::string activity;
    std::getline(std::ifstream(state + ".activity"), activity);
    text = absl::StrCat(body, "; ", notes[0], ", ", notes[1],
                        activity.empty() ? "" : "; last guest activity ",
                        activity, ")");
  }
  // A shard's verdict says which, so that the verdicts of one target are not
  // read as one run.
  std::optional<Shard> shard = ShardOfEnv(env);
  std::string which =
      shard ? absl::StrCat(" [shard ", shard->Label(), "]") : "";
  absl::PrintF("%s%s%s\n", text, which, notes[2]);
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
  std::optional<std::string> path = env.Get("PATH");
  if (!path) {
    return false;
  }
  return absl::c_any_of(absl::StrSplit(*path, ':'), [&](std::string_view dir) {
    return IsExecutableFile(
        absl::StrCat(dir.empty() ? "." : dir, "/", program));
  });
}

// The taskset to pin with: the file $DCFS_TASKSET names (run-qemu.sh's PATH
// is a directory of the declared busybox's applets, which has no taskset), or
// "taskset" when $PATH has one; empty when there is none.
std::string TasksetProgram(const Environment &env) {
  std::optional<std::string> named = env.Get("DCFS_TASKSET");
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
    std::string name = entries->path().filename().string();
    if (!absl::StartsWith(name, kCpuPrefix) ||
        name.size() <= kCpuPrefix.size() ||
        !absl::ascii_isdigit(
            static_cast<unsigned char>(name[kCpuPrefix.size()]))) {
      continue;
    }
    std::ifstream in(entries->path() / "topology" / "thread_siblings_list");
    std::string line;
    int first = 0;
    if (!in || !std::getline(in, line)) {
      continue;
    }
    // sed 's/[,-].*//' of the old shell: the text before the first ',' or '-'.
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAnyChar(",-"));
    if (absl::SimpleAtoi(fields[0], &first)) {
      cpus.push_back(first);
    }
  }
  // Sorted and unique through a set: Abseil has no container form of unique.
  absl::btree_set<int> sorted(cpus.begin(), cpus.end());
  return {sorted.begin(), sorted.end()};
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
    size_t colon = line.find(':');
    if (cpus++ == 0 && colon != std::string::npos) {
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
  std::string taskset = TasksetProgram(env);
  std::optional<std::string> pin = env.Get("DCFS_PIN_NON_SMT");
  if (pin == "1" && !taskset.empty() && std::filesystem::is_directory(sysfs)) {
    cpus = NonSmtCpus(sysfs);
  }
  std::ofstream out(log, std::ios::app);
  out << "run-qemu.sh: host CPU: " << HostCpu(env) << "\n";
  if (cpus.empty()) {
    out << "run-qemu.sh: CPU affinity: unpinned\n";
    return 0;
  }
  std::string list = absl::StrJoin(cpus, ",");
  out << "run-qemu.sh: CPU affinity: pinned to non-SMT cores (" << list
      << ")\n";
  absl::PrintF("%s -c %s\n", taskset, list);
  return 0;
}

// The --expected-skips list of a --skips ARGS into `list`. False for a child
// run (it has --log-name): its parent compares over all the boots.
bool ExpectedSkipsOf(const std::string &args, std::string *list) {
  for (std::string_view word : absl::StrSplit(args, ' ', absl::SkipEmpty())) {
    if (word == "--log-name") return false;
    if (absl::ConsumePrefix(&word, "--expected-skips=")) {
      *list = std::string(word);
    }
  }
  return true;
}

// The files of `logs`: a file is itself, and a directory stands for its
// boot*.log files, sorted.
std::vector<std::string> BootLogFiles(const std::vector<std::string> &logs) {
  std::vector<std::string> files;
  for (const std::string &log : logs) {
    if (!std::filesystem::is_directory(log)) {
      files.push_back(log);
      continue;
    }
    for (const auto &entry : std::filesystem::directory_iterator(log)) {
      std::string name = entry.path().filename().string();
      if (absl::StartsWith(name, "boot") && absl::EndsWith(name, ".log")) {
        files.push_back(entry.path().string());
      }
    }
    absl::c_sort(files);
  }
  return files;
}

// Adds to `seen` the checks `file` says it skipped (name, reason), and to `ran`
// the cases it says started.
void ScanSkipLog(const std::string &file, dcfs::SkipReport *seen,
                 std::vector<std::string> *ran) {
  std::ifstream in(file, std::ios::binary);
  for (std::string line; std::getline(in, line);) {
    std::string plain = PlainLine(line);
    if (auto skipped = SkippedCheck(plain)) {
      seen->push_back(*std::move(skipped));
    } else if (std::string_view name = RanCase(plain); !name.empty()) {
      ran->emplace_back(name);
    }
  }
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
          const std::vector<std::string> &logs) {
  std::string list;
  if (!ExpectedSkipsOf(args, &list)) return 0;
  dcfs::SkipReport seen;
  std::vector<std::string> ran;
  for (const std::string &file : BootLogFiles(logs)) {
    ScanSkipLog(file, &seen, &ran);
  }
  dcfs::SkipComparison comparison =
      dcfs::CompareSkips(TotalShards(env) > 0, list, seen, ran);
  for (const std::string &problem : comparison.problems) {
    absl::FPrintF(stderr, "run-qemu.sh: %s\n", problem);
  }
  for (const std::string &note : comparison.notes) {
    absl::FPrintF(stderr, "run-qemu.sh: %s\n", note);
  }
  return comparison.problems.empty() ? 0 : 1;
}

// A line holding "BUG:" or "Oops:"/"Oops " at its start or after a space or
// a "]" (a kernel message after its timestamp).
bool HasBugOrOops(std::string_view line) {
  for (std::string_view word : {"BUG:", "Oops:", "Oops "}) {
    for (size_t at = line.find(word); at != std::string_view::npos;
         at = line.find(word, at + 1)) {
      if (at == 0 || line[at - 1] == ']' || line[at - 1] == ' ') return true;
    }
  }
  return false;
}

// What BootCheck reads from a guest's serial log, line by line.
struct BootLog {
  std::vector<std::string> oom;
  std::vector<std::string> died;
  bool unpack_failed = false;
  bool mem_line = false;
  bool bug_or_oops = false;
  bool boot_died = false;
  bool in_oops_block = false;
  bool oops_block_done = false;
  size_t oops_block_lines = 0;
};

void AddBootLine(const std::string &line, BootLog *boot) {
  bool is_oom = absl::StartsWith(line, "MEM-OOM:") ||
                absl::StrContains(line, "System is deadlocked on memory") ||
                absl::StrContains(line, "Out of memory and no killable");
  if (is_oom) boot->oom.push_back(line);
  bool is_died = absl::StrContains(line, "Initramfs unpacking failed") ||
                 absl::StrContains(line, "Unable to mount root fs") ||
                 absl::StrContains(line, "Kernel panic");
  boot->unpack_failed |= absl::StrContains(line, "Initramfs unpacking failed");
  boot->mem_line |= absl::StartsWith(line, "MEM total=");
  bool is_bug = HasBugOrOops(line);
  boot->bug_or_oops |= is_bug;
  boot->boot_died |= is_died;
  if (is_bug && !boot->in_oops_block && !boot->oops_block_done) {
    boot->in_oops_block = true;
  }
  if (boot->in_oops_block) {
    // The whole block, from the first oops to the panic's end marker: its
    // RIP, Code: and Call Trace say which instruction died.
    boot->died.push_back(line);
    if (++boot->oops_block_lines >= kMaxOopsBlockLines ||
        absl::StrContains(line, "end Kernel panic")) {
      boot->in_oops_block = false;
      boot->oops_block_done = true;
    }
    return;
  }
  if ((is_died || is_bug) && boot->died.size() < kMaxDiedLines) {
    boot->died.push_back(line);
  }
}

void ReportOom(const std::string &mem, const std::vector<std::string> &oom) {
  absl::FPrintF(stderr,
                "run-qemu.sh: ERROR: the guest ran out of memory (-m %s MiB); "
                "the lines:\n",
                mem);
  for (size_t i = 0; i < oom.size() && i < kMaxOomLines; ++i) {
    absl::FPrintF(stderr, "%s\n", oom[i]);
  }
  absl::FPrintF(stderr,
                "run-qemu.sh: raise this test's mem= "
                "(test/qemu/qemu_test.bzl, README.md)\n");
}

void ReportDied(const std::string &mem, const BootLog &boot) {
  absl::FPrintF(
      stderr, "run-qemu.sh: ERROR: the guest died while booting; the lines:\n");
  for (const std::string &shown : boot.died) {
    absl::FPrintF(stderr, "%s\n", shown);
  }
  if (boot.unpack_failed || !boot.bug_or_oops) {
    absl::FPrintF(stderr,
                  "run-qemu.sh: -m %s MiB is probably too little for the "
                  "initramfs (the unpacked archive lives in RAM); raise this "
                  "test's mem= (test/qemu/README.md)\n",
                  mem);
  }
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
  BootLog boot;
  for (std::string line; std::getline(in, line);) {
    AddBootLine(line, &boot);
  }
  if (!boot.oom.empty()) {
    ReportOom(mem, boot.oom);
    return kExitOutOfMemory;
  }
  if (!boot.unpack_failed && boot.mem_line) return 0;
  if (!boot.boot_died) {
    absl::FPrintF(stderr,
                  "run-qemu.sh: no MEM line in the serial log (guest/init's "
                  "memory sampler)\n");
    return kExitNoVerdict;
  }
  ReportDied(mem, boot);
  return kExitNoVerdict;
}

// --guest-limit TEST_TIMEOUT: the guest's time limit in seconds
// (GuestLimitSeconds), which run-qemu.sh takes for its own.
constexpr size_t kGuestLimitArgc = 3;

// --limit-wrapper LIMIT: the words of the `timeout` that wraps the guest's
// command, "timeout LIMIT", or nothing for a limit that --sysrq-at kills at
// itself after the dump (KillsAfterDump), where a timer would cut the dump.
constexpr size_t kLimitWrapperArgc = 3;

// --now: the wall clock as seconds since the epoch and nine decimals, the form
// of `date +%s.%N`; --epoch: its whole seconds, that of `date +%s`.
int Now(bool whole) {
  constexpr int64_t kNanosPerSecond = 1000000000;
  absl::StatusOr<timespec> clock =
      dcfs::syscalls::clock_gettime(CLOCK_REALTIME);
  if (!clock.ok()) {
    absl::FPrintF(stderr, "pressure_probe: clock_gettime: %s\n",
                  clock.status().ToString());
    return 1;
  }
  int64_t nanos = (int64_t{clock->tv_sec} * kNanosPerSecond) + clock->tv_nsec;
  if (whole) {
    absl::PrintF("%d\n", nanos / kNanosPerSecond);
    return 0;
  }
  absl::PrintF("%d.%09d\n", nanos / kNanosPerSecond, nanos % kNanosPerSecond);
  return 0;
}

// --mkfs FSTYPE IMAGE WORD...: the arguments of the mkfs tool for a scratch
// disk (row F4017): -q and the rest, WORD..., and the file system's UUID (and
// ext4's directory hash seed) from the seed and the device that IMAGE's name
// gives (/x/vdb.img is "vdb"), on one line. 2 for another FSTYPE.
int Mkfs(std::span<const std::string_view> args) {
  std::string_view device = args[kMkfsImageIndex];
  device = device.substr(device.rfind('/') + 1);
  device.remove_suffix(std::min(device.size(), kImageSuffix.size()));
  std::vector<std::string> words(args.begin() + kMkfsFirstWordIndex,
                                 args.end());
  std::optional<std::vector<std::string>> mkfs =
      dcfs::UmlMkfsWords(kDiskSeed, args[kMkfsFstypeIndex], device, words);
  if (!mkfs.has_value()) {
    return NoAnswer(std::string(args[kMkfsFstypeIndex]), "not a mkfs fstype");
  }
  absl::PrintF("%s\n", absl::StrJoin(*mkfs, " "));
  return 0;
}

// --limit-wrapper: prints the `timeout` words for `limit`, if it has any.
std::optional<int> LimitWrapper(std::string_view limit) {
  double seconds = 0;
  if (!absl::SimpleAtod(limit, &seconds)) return std::nullopt;
  if (!dcfs::KillsAfterDump(absl::Seconds(seconds))) {
    absl::PrintF("timeout %s\n", limit);
  }
  return 0;
}

// The modes that take the clock, a STATE or a verdict, or nothing of them;
// nothing if `mode` is none of those or its operands do not fit.
std::optional<int> RunStateModes(const Environment &env, std::string_view mode,
                                 std::span<const std::string_view> args) {
  if ((mode == "--now" || mode == "--epoch") && args.size() == 2) {
    return Now(mode == "--epoch");
  }
  if (mode == "--mkfs" && args.size() >= kMkfsMinArgc) {
    return Mkfs(args);
  }
  if (mode == "--guest-limit" && args.size() == kGuestLimitArgc) {
    absl::PrintF("%d\n", dcfs::GuestLimitSeconds(args[2]));
    return 0;
  }
  if (mode == "--limit-wrapper" && args.size() == kLimitWrapperArgc) {
    return LimitWrapper(args[2]);
  }
  if (mode == "--begin" && args.size() == kBeginArgc) {
    return Begin(env, std::string(args[2]));
  }
  if (mode == "--verdict" && args.size() == kVerdictArgc) {
    return Verdict(env, std::string(args[2]),
                   std::string(args[kVerdictTextIndex]));
  }
  return std::nullopt;
}

// --end STATE START END LOG, or nothing if `mode` is not --end or the operands
// do not fit.
std::optional<int> RunEnd(const Environment &env, std::string_view mode,
                          std::span<const std::string_view> args) {
  double start = 0;
  double end = 0;
  if (mode != "--end" || args.size() != kEndArgc ||
      !absl::SimpleAtod(args[kEndStartIndex], &start) ||
      !absl::SimpleAtod(args[kEndEndIndex], &end)) {
    return std::nullopt;
  }
  return End(env, std::string(args[2]), start, end,
             std::string(args[kEndLogIndex]));
}

// The modes that read a file or the sysfs or the environment of a run, or
// nothing if `mode` is none of those or its operands do not fit.
std::optional<int> RunFileModes(const Environment &env, std::string_view mode,
                                std::span<const std::string_view> args) {
  if (mode == "--taskset" && args.size() == kTasksetArgc) {
    return Taskset(env, std::string(args[2]),
                   std::string(args[kTasksetLogIndex]));
  }
  if (mode == "--shard" && args.size() == kShardArgc) {
    return ShardWords(env, args[2]);
  }
  if (mode == "--boot-line" && args.size() == kBootLineArgc) {
    return BootLine(args[2]);
  }
  if (mode == "--skips" && args.size() >= kSkipsMinArgc) {
    std::vector<std::string> logs;
    for (std::string_view log : args.subspan(kSkipsFirstLogIndex)) {
      logs.emplace_back(log);
    }
    return Skips(env, std::string(args[2]), logs);
  }
  if (mode == "--boot-check" && args.size() == kBootCheckArgc) {
    return BootCheck(std::string(args[2]),
                     std::string(args[kBootCheckLogIndex]));
  }
  return std::nullopt;
}

// --failed-status STATE: the exit status of a run that did not pass, from the
// log on standard input: 1, or 0 if DCFS_EXPECT_HANG is set and the run hung
// as meant (HungAsExpected), or DCFS_EXPECT_DEADLOCK is set and the guest found
// a deadlock; --sysrq-at LIMIT COMMAND...: COMMAND, with the
// guest's sysrq dump sent to it before the end of LIMIT seconds (see
// sysrq_dump.h; the files are $WORKDIR/timed-out and $LOG, which run-qemu.sh
// exports, and none are made without them); nothing if `mode` is neither or
// its operands do not fit.
std::optional<int> RunSysrqMode(const Environment &env, std::string_view mode,
                                std::span<const std::string_view> args) {
  constexpr size_t kSysrqMinArgc = 4;
  constexpr size_t kSysrqCommandIndex = 3;
  constexpr size_t kFailedStatusArgc = 3;
  if (mode == "--failed-status" && args.size() == kFailedStatusArgc) {
    std::string log((std::istreambuf_iterator<char>(std::cin)),
                    std::istreambuf_iterator<char>());
    // The pattern is the script's own KERNEL_FAIL_RE, which it exports; with
    // none no hang is as meant.
    std::optional<std::string> failure = env.Get("KERNEL_FAIL_RE");
    bool expected =
        env.Get("DCFS_EXPECT_HANG").has_value() && failure.has_value() &&
        dcfs::HungAsExpected(TimedOutOf(std::string(args[2])), log, *failure);
    if (expected) {
      absl::FPrintF(stderr,
                    "run-qemu.sh: the hang was expected: the test "
                    "passes (DCFS_EXPECT_HANG)\n");
    }
    // A test that deadlocks on purpose (DCFS_EXPECT_DEADLOCK) passes when the
    // guest found the deadlock: its verdict lines are in the log.
    if (env.Get("DCFS_EXPECT_DEADLOCK").has_value() &&
        dcfs::DeadlockInLog(log).has_value()) {
      expected = true;
      absl::FPrintF(stderr,
                    "run-qemu.sh: the deadlock was expected: the test "
                    "passes (DCFS_EXPECT_DEADLOCK)\n");
    }
    absl::PrintF("%d\n", expected ? 0 : 1);
    return 0;
  }
  double seconds = 0;
  if (mode != "--sysrq-at" || args.size() < kSysrqMinArgc ||
      !absl::SimpleAtod(args[2], &seconds)) {
    return std::nullopt;
  }
  std::vector<std::string> command;
  for (std::string_view word : args.subspan(kSysrqCommandIndex)) {
    command.emplace_back(word);
  }
  std::optional<std::string> workdir = env.Get("WORKDIR");
  std::optional<std::string> log = env.Get("LOG");
  if (!workdir.has_value() || !log.has_value()) seconds = 0;
  return dcfs::SysrqAt(absl::Seconds(seconds),
                       absl::Seconds(dcfs::DumpReadSeconds(
                           env.Get("TEST_TIMEOUT").value_or(""))),
                       absl::StrCat(workdir.value_or(""), "/timed-out"),
                       log.value_or(""), command, env.Get("PATH").value_or(""));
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
  for (std::string_view entry : dcfs::NullTerminatedSpan(envp)) {
    assignments.emplace_back(entry);
  }
  Environment env = Environment::FromAssignments(assignments);
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  std::string_view mode = args.size() > 1 ? args[1] : std::string_view();
  if (std::optional<int> status = RunStateModes(env, mode, args)) {
    return *status;
  }
  if (std::optional<int> status = RunEnd(env, mode, args)) {
    return *status;
  }
  if (std::optional<int> status = RunFileModes(env, mode, args)) {
    return *status;
  }
  if (std::optional<int> status = RunSysrqMode(env, mode, args)) {
    return *status;
  }
  return NoAnswer(
      std::string(mode),
      "usage: --begin STATE | --end STATE START END LOG | --verdict "
      "STATE TEXT | --taskset SYSFS LOG | --shard unit=0|1 | --boot-line LINE "
      "| "
      "--skips ARGS LOG... | --boot-check MEM LOG | --now | --epoch | "
      "--guest-limit TEST_TIMEOUT | --limit-wrapper LIMIT | --mkfs FSTYPE "
      "IMAGE WORD... | "
      "--failed-status STATE < LOG | --sysrq-at LIMIT COMMAND...");
}
