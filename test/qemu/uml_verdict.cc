// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_verdict.h"

#include <sys/wait.h>

#include <cstddef>
#include <cstdint>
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

// run-qemu.sh's OOM_RE.
bool IsOutOfMemory(std::string_view line) {
  return absl::StartsWith(line, "MEM-OOM:") ||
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
  if (absl::StartsWith(line, "MEM total=")) saw_mem_ = true;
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
  // run-qemu.sh: the last DCFS-TEST-EXIT= line, and it passes when that line
  // starts with DCFS-TEST-EXIT=0 (so "DCFS-TEST-EXIT=0x" passes there too).
  // The one difference: its grep takes a log with a NUL byte for binary and
  // prints no lines of it, which fails the run; this reads the lines.
  if (last_exit_.empty()) return "no DCFS-TEST-EXIT line";
  if (!absl::StartsWith(last_exit_, "DCFS-TEST-EXIT=0")) return last_exit_;
  return "";
}

}  // namespace dcfs::uml
