// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_console.h"

// include-cleaner attributes CLOCK_MONOTONIC to this header, not <ctime>.
#include <bits/time.h>
// include-cleaner attributes POLLIN to this header, not <poll.h>.
#include <sys/poll.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/uml_host_procs.h"
#include "test/qemu/uml_mconsole.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {
namespace {

// How much of the console is read at once: 64 KiB, the default capacity of
// the pipe the console is (pipe(7)).
constexpr std::size_t kConsoleReadBytes = 65536;

// The host's /proc, where the guest's address spaces are processes.
constexpr std::string_view kHostProc = "/proc";

// /proc/PID/schedstat: cpu time, run-queue wait, timeslices.
constexpr std::size_t kSchedstatFields = 3;

// The clock the limit is read from, or why it could not be read (said here,
// and then there is no limit).
std::optional<absl::Duration> MonotonicNow() {
  absl::StatusOr<timespec> now = syscalls::clock_gettime(CLOCK_MONOTONIC);
  if (!now.ok()) {
    std::printf("uml_runner: no limit without a clock: %s\n",
                now.status().ToString().c_str());
    return std::nullopt;
  }
  return absl::DurationFromTimespec(*now);
}

// How long until the next deadline: the limit, then each look for progress,
// then the end of the dump's reading. Zero if it has passed, infinite if there
// is none.
absl::Duration UntilDeadline(const UmlLimitWatch &watch) {
  absl::Duration deadline = watch.limit_at;
  if (watch.expired) {
    deadline = watch.dump_end_at;
  } else if (watch.last_sample.has_value()) {
    deadline = std::min(watch.next_look_at, watch.bazel_end_at);
  }
  std::optional<absl::Duration> now = MonotonicNow();
  if (!now.has_value() || deadline == absl::InfiniteDuration()) {
    return absl::InfiniteDuration();
  }
  return std::max(deadline - *now, absl::ZeroDuration());
}

enum class Wait { kReadable, kTimeout, kFailed };

// Waits until the console has something to read or `timeout` passes.
Wait WaitForConsole(const FileDescriptor &console, absl::Duration timeout) {
  syscalls::PollEntry waiting[] = {{.fd = console, .events = POLLIN}};
  absl::StatusOr<int> ready = syscalls::poll(waiting, timeout);
  if (!ready.ok()) {
    std::printf("uml_runner: %s\n", ready.status().ToString().c_str());
    return Wait::kFailed;
  }
  return *ready == 0 ? Wait::kTimeout : Wait::kReadable;
}

// The limit passed: what the guest has half printed is the verdict's, and then
// the dump is asked for. False when asking failed.
bool OnLimit(UmlLimitWatch *watch, std::string *pending, UmlVerdict *verdict) {
  watch->expired = true;
  if (!pending->empty()) verdict->Feed(*pending);
  pending->clear();
  // The verdict is fixed here, before anything that may take long.
  if (watch->at_bazel_limit) {
    UmlAnnounce(
        "\numl_runner: PROGRESSING AT BAZEL'S LIMIT: the guest was still "
        "advancing when Bazel's limit came; asking it for its tasks\n");
  } else {
    UmlAnnounce(watch->expected
                    ? "\numl_runner: the guest reached its limit as expected; "
                      "asking it for its tasks\n"
                    : "\numl_runner: HANG-SUSPECTED: the guest passed its "
                      "limit; asking it for its tasks\n");
  }
  std::optional<absl::Duration> now = MonotonicNow();
  if (now.has_value()) watch->dump_end_at = *now + watch->dump_wait;
  // Before the dump is asked for: the sysrq work disturbs what is measured.
  if (watch->kernel_pid > 0) {
    std::optional<double> age;
    if (now.has_value() && watch->read_from.has_value()) {
      age = absl::ToDoubleSeconds(*now - *watch->read_from);
    }
    watch->host_procs = TakeHostProcSnapshot(kHostProc, watch->kernel_pid, age);
  }
  absl::Status sent = SendUmlDump(watch->directory);
  if (!sent.ok()) {
    watch->send_error = absl::StrCat("no dump: ", sent.ToString());
    UmlAnnounce(absl::StrCat("uml_runner: ", watch->send_error, "\n"));
  }
  return sent.ok();
}

// The three samples of a look as "virtual_time_ns A->B messages A->B
// cpu_ticks A->B" ("?" for unknown).
std::string SamplesText(const UmlProgress &before, const UmlProgress &after) {
  auto number = [](const std::optional<std::uint64_t> &value) {
    return value.has_value() ? absl::StrCat(*value) : std::string("?");
  };
  return absl::StrCat("virtual_time_ns ", number(before.time_ns), "->",
                      number(after.time_ns), " messages ",
                      number(before.messages), "->", number(after.messages),
                      " cpu_ticks ", before.cpu_ticks, "->", after.cpu_ticks);
}

// What a look at the guest past its limit decides.
enum class Look { kProgress, kStuck };

// Whether a look in which nothing moved is a hang: the tree's tasks did not
// wait for a CPU in it. False when they did (the host is starved) or when it
// cannot be told (no schedstat); LookAgain says which.
bool NothingWaited(const UmlProgress &before, const UmlProgress &after) {
  return before.wait_ns.has_value() && after.wait_ns.has_value() &&
         *after.wait_ns <= *before.wait_ns;
}

// A look in which nothing moved but the guest waited for a CPU, or in which
// that cannot be told, ends no guest: said, and looked at again a slice later.
Look LookAgain(UmlLimitWatch *watch, const UmlProgress &before,
               const UmlProgress &after) {
  if (before.wait_ns.has_value() && after.wait_ns.has_value()) {
    watch->starved_ns += *after.wait_ns - *before.wait_ns;
    UmlAnnounce(absl::StrCat(
        "uml_runner: starved: waited ", *after.wait_ns - *before.wait_ns,
        " ns for a CPU, so nothing moved (", SamplesText(before, after),
        ", wait_ns ", *before.wait_ns, "->", *after.wait_ns, ")\n"));
  } else {
    UmlAnnounce(
        absl::StrCat("uml_runner: cannot tell whether the guest waited "
                     "for a CPU (no schedstat), so nothing is decided "
                     "(",
                     SamplesText(before, after), ")\n"));
  }
  watch->slice = std::min(watch->slice * 2, watch->max_slice);
  std::optional<absl::Duration> at = MonotonicNow();
  if (at.has_value()) watch->next_look_at = *at + watch->slice;
  return Look::kProgress;
}

// The limit has passed and the guest may be looked at: the first call takes
// the baseline, each later one compares with the last look. kStuck when
// nothing changed, or at once for a tt-bound line the target did not declare
// (the run fails on it already); the decision and the samples are said.
Look LookAtGuest(UmlLimitWatch *watch, const UmlVerdict &verdict) {
  UmlProgress now = watch->sample();
  UmlProgress before = watch->last_sample.value_or(now);
  bool first = !watch->last_sample.has_value();
  watch->last_sample = now;
  if (verdict.UndeclaredBound()) {
    UmlAnnounce(absl::StrCat(
        "uml_runner: HANG-SUSPECTED: the kernel's tt-bound fired in a guest "
        "not declared to spin (",
        SamplesText(before, now), ")\n"));
    return Look::kStuck;
  }
  std::optional<absl::Duration> at = MonotonicNow();
  if (first) {
    UmlAnnounce(
        absl::StrCat("uml_runner: past the limit; looking for "
                     "progress, first look in ",
                     absl::ToDoubleSeconds(watch->slice), " s (",
                     SamplesText(now, now), ")\n"));
  } else if (now == before) {
    if (!NothingWaited(before, now)) {
      return LookAgain(watch, before, now);
    }
    UmlAnnounce(
        absl::StrCat("uml_runner: HANG-SUSPECTED: no progress across "
                     "a look: ",
                     SamplesText(before, now), "\n"));
    return Look::kStuck;
  } else {
    bool cpu_only =
        now.time_ns == before.time_ns && now.messages == before.messages;
    UmlAnnounce(absl::StrCat("uml_runner: past the limit and still ",
                             cpu_only ? "only CPU moved" : "progressing",
                             cpu_only ? ": " : " (", SamplesText(before, now),
                             cpu_only ? "\n" : ")\n"));
    watch->slice = std::min(watch->slice * 2, watch->max_slice);
  }
  if (at.has_value()) watch->next_look_at = *at + watch->slice;
  return Look::kProgress;
}

// Passes each whole line of `pending` to the dump once the limit has passed,
// else to the verdict, and removes it.
void FeedLines(std::string *pending, UmlLimitWatch *watch,
               UmlVerdict *verdict) {
  std::size_t newline = 0;
  while ((newline = pending->find('\n')) != std::string::npos) {
    std::string_view line = std::string_view(*pending).substr(0, newline);
    if (watch->expired) {
      watch->dump.Feed(line);
    } else {
      verdict->Feed(line);
    }
    pending->erase(0, newline + 1);
  }
}

// Reads what the console has to standard output and, by lines, to the dump or
// the verdict. False when the console has ended.
bool CopyChunk(const FileDescriptor &console, std::string *pending,
               UmlLimitWatch *watch, UmlVerdict *verdict) {
  char buffer[kConsoleReadBytes];
  absl::StatusOr<std::size_t> count =
      syscalls::read(console, buffer, sizeof buffer);
  if (!count.ok()) {
    std::printf("uml_runner: console: %s\n", count.status().ToString().c_str());
    return false;
  }
  if (*count == 0) return false;
  BorrowedFd out(STDOUT_FILENO);
  // The reader of our output may be gone: the verdict is still ours.
  syscalls::write(out.get(), buffer, *count).IgnoreError();
  pending->append(buffer, *count);
  FeedLines(pending, watch, verdict);
  return true;
}

enum class Step { kGo, kStop, kEnded };

// The guest is still progressing at Bazel's limit: one more sample, said with
// the last look's, and the load the looks saw.
void SayBazelLimit(UmlLimitWatch *watch, const UmlProgress &last) {
  UmlProgress at_end = watch->sample();
  watch->at_bazel_limit = true;
  auto wait_ns = [](std::optional<std::int64_t> value) {
    return value.has_value() ? absl::StrCat(*value) : std::string("?");
  };
  UmlAnnounce(absl::StrCat("uml_runner: still progressing at Bazel's limit (",
                           SamplesText(last, at_end), ", wait_ns ",
                           wait_ns(last.wait_ns), "->", wait_ns(at_end.wait_ns),
                           ")\n"));
  if (watch->starved_ns > 0) {
    UmlAnnounce(absl::StrCat("uml_runner: the guest waited ", watch->starved_ns,
                             " ns for a CPU\n"));
  }
}

// A look at the guest past its limit, or its end at Bazel's limit if it was
// still progressing at the last look. True when it goes on.
bool LookOrBazelLimit(UmlLimitWatch *watch, const UmlVerdict &verdict) {
  std::optional<absl::Duration> now = MonotonicNow();
  if (watch->last_sample.has_value() && now.has_value() &&
      *now >= watch->bazel_end_at) {
    SayBazelLimit(watch, *watch->last_sample);
    return false;
  }
  return LookAtGuest(watch, verdict) == Look::kProgress;
}

// One wait and what follows it: the limit passing (the dump is asked for), or
// a chunk of the console. kStop when asking or waiting failed, kEnded when
// the console ended.
Step OneStep(const FileDescriptor &console, std::string *pending,
             UmlLimitWatch *watch, UmlVerdict *verdict) {
  absl::Duration until = UntilDeadline(*watch);
  if (until == absl::ZeroDuration()) {
    if (watch->expired) {
      UmlAnnounce("uml_runner: the dump was cut short; the verdict stands\n");
      return Step::kStop;
    }
    // A guest not meant to hang, with a way to look at it, is looked at.
    if (watch->sample && !watch->expected &&
        LookOrBazelLimit(watch, *verdict)) {
      return Step::kGo;
    }
    return OnLimit(watch, pending, verdict) ? Step::kGo : Step::kStop;
  }
  Wait wait = WaitForConsole(console, until);
  if (wait == Wait::kFailed) return Step::kStop;
  if (wait == Wait::kTimeout) return Step::kGo;
  Step step =
      CopyChunk(console, pending, watch, verdict) ? Step::kGo : Step::kEnded;
  // A tt-bound line of a guest past its limit ends it now, not at the next
  // look: the next step looks at once.
  if (step == Step::kGo && watch->last_sample.has_value() && !watch->expired &&
      verdict->UndeclaredBound()) {
    watch->next_look_at = absl::ZeroDuration();
  }
  return step;
}

// Says what the host's processes of the guest were when the limit passed.
void AnnounceHostProcs(const UmlLimitWatch &watch) {
  if (!watch.host_procs.has_value()) return;
  for (const std::string &line : HostProcLines(*watch.host_procs)) {
    UmlAnnounce(absl::StrCat(line, "\n"));
  }
}

// The time the tasks of process `pid` have waited on a run queue, in ns: the
// second field of each task's /proc/PID/task/TID/schedstat, summed. nullopt
// when the process has no schedstat.
std::optional<std::int64_t> TaskWaitNs(pid_t pid) {
  std::string tasks = absl::StrCat(kHostProc, "/", pid, "/task");
  std::vector<std::string> tids =
      ListDirectory(tasks).value_or(std::vector<std::string>());
  std::int64_t total = 0;
  bool any = false;
  for (const std::string &tid : tids) {
    absl::StatusOr<std::string> text =
        ReadFileToString(absl::StrCat(tasks, "/", tid, "/schedstat"));
    std::string contents = text.value_or("");
    std::vector<std::string_view> fields =
        absl::StrSplit(contents, ' ', absl::SkipEmpty());
    std::int64_t waited = 0;
    if (fields.size() >= kSchedstatFields &&
        absl::SimpleAtoi(absl::StripAsciiWhitespace(fields[1]), &waited)) {
      total += waited;
      any = true;
    }
  }
  return any ? std::optional<std::int64_t>(total) : std::nullopt;
}

}  // namespace

UmlProgress ReadUmlProgress(const std::string &progress_file,
                            pid_t kernel_pid) {
  UmlProgress progress;
  absl::StatusOr<std::string> bytes =
      progress_file.empty()
          ? absl::StatusOr<std::string>(absl::NotFoundError("no progress file"))
          : ReadFileToString(progress_file);
  if (bytes.ok() && bytes->size() == 2 * sizeof(std::uint64_t)) {
    std::array<char, 2 * sizeof(std::uint64_t)> raw = {};
    std::ranges::copy(*bytes, raw.begin());
    auto words = std::bit_cast<std::array<std::uint64_t, 2>>(raw);
    progress.time_ns = words[0];
    progress.messages = words[1];
  }
  if (kernel_pid > 0) {
    progress.wait_ns = 0;
    bool root = true;
    for (const HostProcSample &process :
         TakeHostProcSnapshot(kHostProc, kernel_pid, std::nullopt).procs) {
      progress.cpu_ticks += process.cpu_ticks.value_or(0);
      std::optional<std::int64_t> waited = TaskWaitNs(process.pid);
      if (waited.has_value() && progress.wait_ns.has_value()) {
        *progress.wait_ns += *waited;
      } else if (root) {
        // The kernel keeps no schedstat (CONFIG_SCHED_INFO): cannot tell.
        progress.wait_ns = std::nullopt;
      }
      root = false;
    }
  }
  return progress;
}

void UmlAnnounce(std::string_view text) {
  BorrowedFd out(STDOUT_FILENO);
  syscalls::write(out.get(), text.data(), text.size()).IgnoreError();
}

void StreamUmlConsole(const FileDescriptor &console, UmlVerdict *verdict,
                      UmlLimitWatch *watch,
                      absl::FunctionRef<void()> kill_guest) {
  std::string pending;
  watch->read_from = MonotonicNow();
  Step step = Step::kGo;
  while (step == Step::kGo && !verdict->Rebooted() && !watch->dump.Ended()) {
    step = OneStep(console, &pending, watch, verdict);
  }
  AnnounceHostProcs(*watch);
  if (step != Step::kEnded) {
    if (watch->expired && watch->report_host) watch->report_host();
    kill_guest();
  } else if (!pending.empty()) {
    (watch->expired ? watch->dump.Feed(pending) : verdict->Feed(pending));
  }
}

}  // namespace dcfs
