// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_verdict.h"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs::uml {
namespace {

// run-qemu.sh's KERNEL_FAIL_RE: a line that starts with KERNEL-OOPS:, or has
// one of the kernel's failure words at its start or after a space or a closing
// bracket (the console's timestamp), not inside a test's output.
bool IsKernelFailure(std::string_view line) {
  if (absl::StartsWith(line, "KERNEL-OOPS:")) return true;
  static constexpr std::string_view kWords[] = {
      "BUG:",          "Oops:",       "Oops ",       "kernel BUG at",
      "WARNING: CPU:", "Call Trace:", "Kernel panic"};
  for (std::size_t at = 0; at < line.size(); ++at) {
    if (at != 0 && line[at - 1] != ']' && line[at - 1] != ' ') continue;
    for (std::string_view word : kWords) {
      if (absl::StartsWith(line.substr(at), word)) return true;
    }
  }
  return false;
}

// Whether `line` starts with `prefix`, or a NUL byte in it is followed by
// `prefix`: the greps of run-qemu.sh without -a (for the ^MEM-OOM:, ^MEM
// total=, ^ALL-TESTS-PASSED and ^TEST-FAILED lines) end a line at each NUL
// byte, so that `^` matches right after one.
bool StartsLineWith(std::string_view line, std::string_view prefix) {
  for (std::string_view piece : absl::StrSplit(line, '\0')) {
    if (absl::StartsWith(piece, prefix)) return true;
  }
  return false;
}

// run-qemu.sh's OOM_RE.
bool IsOutOfMemory(std::string_view line) {
  return StartsLineWith(line, "MEM-OOM:") ||
         absl::StrContains(line, "System is deadlocked on memory") ||
         absl::StrContains(line, "Out of memory and no killable");
}

// The rows of a file (`text`): non-comment lines split at `|` and trimmed.
std::vector<std::vector<std::string>> Rows(std::string_view text) {
  std::vector<std::vector<std::string>> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> row;
    for (std::string_view field : absl::StrSplit(line, '|')) {
      row.emplace_back(absl::StripAsciiWhitespace(field));
    }
    rows.push_back(std::move(row));
  }
  return rows;
}

}  // namespace

std::optional<std::uint64_t> ParseSize(std::string_view text) {
  std::uint64_t unit = 1;
  if (!text.empty() &&
      std::string_view("KMG").find(text.back()) != std::string_view::npos) {
    unit = text.back() == 'K'   ? 1ull << 10
           : text.back() == 'M' ? 1ull << 20
                                : 1ull << 30;
    text.remove_suffix(1);
  }
  std::uint64_t count;
  if (!absl::SimpleAtoi(text, &count) || count == 0) return std::nullopt;
  return count * unit;
}

bool ParseDisk(std::string_view spec, Disk *disk, std::string *error) {
  const std::vector<std::string> fields =
      absl::StrSplit(spec, absl::MaxSplits(':', 3));
  if (fields.size() < 3 || fields[0].size() != 3 ||
      !absl::StartsWith(fields[0], "vd") || fields[0][2] < 'a' ||
      fields[0][2] > 'z') {
    *error = absl::StrCat("'", spec, "' is not a disk (vd<letter>)");
    return false;
  }
  disk->letter = fields[0][2];
  disk->fstype = fields[1];
  const std::optional<std::uint64_t> bytes = ParseSize(fields[2]);
  if (!bytes.has_value()) {
    *error = absl::StrCat("'", fields[2], "' is not a size");
    return false;
  }
  disk->bytes = *bytes;
  if (fields.size() == 4) {
    if (disk->fstype != "ext4") {
      *error = absl::StrCat("mkfs options are for ext4 only: ", spec);
      return false;
    }
    disk->mkfs_options = absl::StrSplit(fields[3], ' ', absl::SkipEmpty());
  }
  return true;
}

bool RootfsLetter(const std::vector<Disk> &disks, char *letter,
                  std::string *error) {
  char highest = 'a' - 1;
  for (const Disk &disk : disks) highest = std::max(highest, disk.letter);
  if (highest >= 'z') {
    *error = "no disk letter is left for the rootfs (the disks reach vdz)";
    return false;
  }
  *letter = highest + 1;
  return true;
}

std::string ShellOptionsRefusal(bool has_script, bool has_rootfs,
                                bool has_append) {
  if (!has_script && (has_rootfs || has_append)) {
    return "--rootfs and --append are for a shell test (--e2e)";
  }
  return "";
}

std::vector<std::string> GuestWords(std::string_view script, char rootfs_letter,
                                    std::string_view append) {
  std::vector<std::string> words;
  if (!script.empty()) words.push_back(absl::StrCat("dcfs_test=", script));
  if (rootfs_letter != '\0') {
    words.push_back(
        absl::StrCat("dcfs_rootfs=/dev/vd", std::string(1, rootfs_letter)));
  }
  for (std::string_view word : absl::StrSplit(append, ' ', absl::SkipEmpty())) {
    words.emplace_back(word);
  }
  return words;
}

bool CopyDiskImage(const std::string &from, const std::string &to,
                   std::string *error) {
  const auto fail = [&](std::string_view what, int code) {
    *error = absl::StrCat("cannot copy the rootfs ", from, " to ", to, ": ",
                          what, ": ", std::strerror(code));
    return false;
  };
  const int in = open(from.c_str(), O_RDONLY);
  if (in < 0) return fail("open the source", errno);
  const int out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (out < 0) {
    const int code = errno;
    close(in);
    return fail("create the copy", code);
  }
  char buffer[1 << 16];
  int code = 0;
  for (;;) {
    const ssize_t count = read(in, buffer, sizeof buffer);
    if (count == 0) break;
    if (count < 0) {
      if (errno == EINTR) continue;
      code = errno;
      break;
    }
    for (ssize_t done = 0; done < count && code == 0;) {
      const ssize_t written = write(out, buffer + done, count - done);
      if (written < 0 && errno != EINTR) code = errno;
      if (written > 0) done += written;
    }
    if (code != 0) break;
  }
  close(in);
  if (close(out) != 0 && code == 0) code = errno;
  return code == 0 || fail("copy the bytes", code);
}

std::string MissingOption(
    const std::vector<std::pair<std::string, std::string>> &options) {
  for (const auto &[name, value] : options) {
    if (value.empty()) return absl::StrCat(name, " is missing");
  }
  return "";
}

std::string CpuBudgetRefusal(std::string_view label,
                             std::string_view cpu_budgets_text) {
  for (const auto &row : Rows(cpu_budgets_text)) {
    const std::vector<std::string> fields =
        absl::StrSplit(row[0], absl::ByAnyChar(" \t"), absl::SkipEmpty());
    if (fields.size() >= 2 && fields[0] == label && fields[1] == "cpu_us") {
      if (fields.size() == 2) {
        // run-qemu.sh's awk prints an empty $3 and does not hold the run;
        // such a row is malformed, and refusing it is the safe side.
        return absl::StrCat(label, " has a cpu_us row with no value");
      }
      return absl::StrCat(label,
                          " has a cpu_us budget, which run-qemu.sh holds "
                          "(it fails a run with no COST line) and UML does "
                          "not");
    }
  }
  return "";
}

std::string NeedsRefusal(std::string_view label, std::string_view needs_text,
                         std::string_view provides_text) {
  std::set<std::string> provided;
  for (const auto &row : Rows(provides_text)) provided.insert(row[0]);
  std::string refusal;
  for (const auto &row : Rows(needs_text)) {
    if (row.size() < 2 || row[0] != label) continue;
    if (!provided.contains(row[1])) {
      absl::StrAppend(&refusal, refusal.empty() ? "" : "; ", label, " needs ",
                      row[1], ", which UML does not provide");
    }
  }
  return refusal;
}

std::string TimeTravelRefusal(std::string_view label,
                              std::string_view needs_text) {
  for (const auto &row : Rows(needs_text)) {
    if (row.size() >= 2 && row[0] == label && row[1] == "real_time") {
      return absl::StrCat(label,
                          " needs real_time, which a guest booted with "
                          "time-travel does not provide");
    }
  }
  return "";
}

std::vector<std::string> KernelWords(bool time_travel) {
  return time_travel ? std::vector<std::string>{"time-travel"}
                     : std::vector<std::string>{};
}

std::string UnsupportedKnob(
    const std::function<std::optional<std::string>(std::string_view)> &get) {
  // DCFS_NOISY and DCFS_WALFRAMES are off at 0 (run-qemu.sh); the others are
  // off when unset.
  for (std::string_view knob : {"DCFS_NOISY", "DCFS_SEED", "DCFS_FORCE_CPUS",
                                "DCFS_MEM", "DCFS_WALFRAMES"}) {
    const std::optional<std::string> value = get(knob);
    if (!value.has_value() || value->empty()) continue;
    if (*value == "0" && (knob == "DCFS_NOISY" || knob == "DCFS_WALFRAMES")) {
      continue;
    }
    return absl::StrCat(knob, "=", *value,
                        " is set; uml_runner does not honour it (run the "
                        "QEMU target, or unset it)");
  }
  return "";
}

void Verdict::Feed(std::string_view line) {
  line = absl::StripSuffix(line, "\r");
  if (line == kBootMarker) ++boots_;
  if (absl::StartsWith(line, "DCFS-TEST-EXIT=")) last_exit_ = std::string(line);
  if (StartsLineWith(line, "ALL-TESTS-PASSED")) saw_passed_ = true;
  if (StartsLineWith(line, "TEST-FAILED")) saw_failed_ = true;
  if (StartsLineWith(line, "MEM total=")) saw_mem_ = true;
  if (absl::StrContains(line, "Initramfs unpacking failed")) {
    initramfs_failed_ = true;
  }
  if (first_failure_.empty() && IsKernelFailure(line)) {
    first_failure_ = std::string(line);
  }
  if (oom_.empty() && IsOutOfMemory(line)) oom_ = std::string(line);
  if (invariant_.empty() &&
      absl::StartsWith(line, "DCFS-INVARIANT-VIOLATION ")) {
    invariant_ = std::string(line);
  }
}

std::string Verdict::FailureReason(int wait_status) const {
  if (Rebooted()) return "the guest rebooted (its /init ran twice)";
  if (!oom_.empty()) return absl::StrCat("guest out of memory: ", oom_);
  if (initramfs_failed_ || !saw_mem_) {
    return "no MEM line in the console (guest/init's memory sampler)";
  }
  if (!first_failure_.empty()) {
    return absl::StrCat("kernel failure in the guest: ", first_failure_);
  }
  if (!invariant_.empty()) {
    return absl::StrCat("dcfs invariant violated: ", invariant_);
  }
  if (wait_status < 0) return "UML could not be waited for";
  if (WIFSIGNALED(wait_status)) {
    return absl::StrCat("UML died of signal ", WTERMSIG(wait_status));
  }
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    return absl::StrCat("UML exited with status ", WEXITSTATUS(wait_status));
  }
  // run-qemu.sh without --unit: `grep -q ^ALL-TESTS-PASSED && ! grep -q
  // ^TEST-FAILED`.
  if (mode_ == Mode::kShell) {
    if (saw_failed_) return "the guest printed TEST-FAILED";
    if (!saw_passed_) return "no ALL-TESTS-PASSED line";
    return "";
  }
  // run-qemu.sh: the last DCFS-TEST-EXIT= line, and it passes when that line
  // starts with DCFS-TEST-EXIT=0 (so "DCFS-TEST-EXIT=0x" passes there too).
  // The one difference: its grep takes a log with a NUL byte for binary and
  // prints no lines of it, which fails the run; this reads the lines.
  if (last_exit_.empty()) return "no DCFS-TEST-EXIT line";
  if (!absl::StartsWith(last_exit_, "DCFS-TEST-EXIT=0")) return last_exit_;
  return "";
}

}  // namespace dcfs::uml
