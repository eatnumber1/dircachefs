// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_verdict.h"

#include <fcntl.h>
// WIFEXITED, WIFSIGNALED, WEXITSTATUS and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"
#include "test/qemu/cut_boot.h"
#include "test/qemu/deadlock_verdict.h"
#include "test/qemu/kernel_warning.h"
#include "test/qemu/skip_check.h"
#include "test/qemu/uml_boot_marker.h"
#include "test/qemu/uml_start.h"

namespace dcfs {
namespace {

// The shifts of the suffixes of a size: K, M and G are 1024, 1024^2 and 1024^3
// (truncate(1), "SIZE may also be prefixed by one of the following
// multiplicative suffixes: K=1024, M=1024*1024, G=1024*1024*1024").
constexpr int kKibibyteShift = 10;
constexpr int kMebibyteShift = 20;
constexpr int kGibibyteShift = 30;

// A disk-spec has at most four fields (<device>:<fstype>:<size>[:<mkfs
// options>]), of which the first three are required, and a device is "vd"
// and a letter.
constexpr std::size_t kDiskSpecFields = 4;
constexpr std::size_t kDiskSpecRequiredFields = 3;
constexpr std::size_t kDeviceNameLength = 3;

// The mode of the copy of a disk image: read and write for the owner, read
// for everyone else (what 0644 spells; open(2), "mode").
constexpr mode_t kImageMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;

// The size of the reads that copy a disk image: 64 KiB, the default capacity
// of a pipe (pipe(7)), a size at which read(2) and write(2) calls are few.
constexpr std::size_t kCopyBufferBytes = 65536;

// run-qemu.sh's KERNEL_FAIL_RE: a line that starts with KERNEL-OOPS:, or has
// one of the kernel's failure words at its start or after a space or a closing
// bracket (the console's timestamp), not inside a test's output.
bool IsKernelFailure(std::string_view line) {
  if (absl::StartsWith(line, "KERNEL-OOPS:")) return true;
  static constexpr std::string_view kWords[] = {
      "BUG:", "Oops:", "Oops ", "kernel BUG at", "Call Trace:", "Kernel panic"};
  for (std::size_t at = 0; at < line.size(); ++at) {
    if (at != 0 && line[at - 1] != ']' && line[at - 1] != ' ') continue;
    if (StartsWithKernelWarning(line.substr(at))) return true;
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

// Writes all of `buffer` to `out`; 0, or the errno that stopped it.
int WriteAll(int out, std::string_view buffer) {
  int code = 0;
  while (!buffer.empty() && code == 0) {
    ssize_t written = write(out, buffer.data(), buffer.size());
    if (written < 0 && errno != EINTR) code = errno;
    if (written > 0) buffer.remove_prefix(static_cast<std::size_t>(written));
  }
  return code;
}

// Copies `in` to `out` to the end of `in`; 0, or the errno that stopped it.
int CopyBytes(int in, int out) {
  char buffer[kCopyBufferBytes];
  for (;;) {
    ssize_t count = read(in, buffer, sizeof buffer);
    if (count == 0) return 0;
    if (count < 0) {
      if (errno == EINTR) continue;
      return errno;
    }
    int code = WriteAll(
        out, std::string_view(buffer, static_cast<std::size_t>(count)));
    if (code != 0) return code;
  }
}

// Why UML's end, `wait_status` (from waitpid), is no pass; "" when it is one.
std::string WaitStatusFailure(int wait_status) {
  if (wait_status < 0) return "UML could not be waited for";
  if (WIFSIGNALED(wait_status)) {
    return absl::StrCat("UML died of signal ", WTERMSIG(wait_status));
  }
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    return absl::StrCat("UML exited with status ", WEXITSTATUS(wait_status));
  }
  return "";
}

}  // namespace

std::optional<std::uint64_t> ParseUmlSize(std::string_view text) {
  std::uint64_t unit = 1;
  if (!text.empty() && absl::StrContains("KMG", text.back())) {
    switch (text.back()) {
      case 'K':
        unit = 1ull << kKibibyteShift;
        break;
      case 'M':
        unit = 1ull << kMebibyteShift;
        break;
      default:
        unit = 1ull << kGibibyteShift;
        break;
    }
    text.remove_suffix(1);
  }
  std::uint64_t count = 0;
  if (!absl::SimpleAtoi(text, &count) || count == 0) return std::nullopt;
  return count * unit;
}

bool ParseUmlDisk(std::string_view spec, UmlDisk *disk, std::string *error) {
  std::vector<std::string> fields =
      absl::StrSplit(spec, absl::MaxSplits(':', kDiskSpecFields - 1));
  if (fields.size() < kDiskSpecRequiredFields ||
      fields[0].size() != kDeviceNameLength ||
      !absl::StartsWith(fields[0], "vd") || fields[0][2] < 'a' ||
      fields[0][2] > 'z') {
    *error = absl::StrCat("'", spec, "' is not a disk (vd<letter>)");
    return false;
  }
  disk->letter = fields[0][2];
  disk->fstype = fields[1];
  std::optional<std::uint64_t> bytes = ParseUmlSize(fields[2]);
  if (!bytes.has_value()) {
    *error = absl::StrCat("'", fields[2], "' is not a size");
    return false;
  }
  disk->bytes = *bytes;
  if (fields.size() == kDiskSpecFields) {
    if (disk->fstype != "ext4") {
      *error = absl::StrCat("mkfs options are for ext4 only: ", spec);
      return false;
    }
    disk->mkfs_options =
        absl::StrSplit(fields[kDiskSpecFields - 1], ' ', absl::SkipEmpty());
  }
  return true;
}

std::optional<char> UmlRootfsLetter(const std::vector<UmlDisk> &disks,
                                    std::string *error) {
  char highest = static_cast<char>('a' - 1);
  for (const UmlDisk &disk : disks) highest = std::max(highest, disk.letter);
  if (highest >= 'z') {
    *error = "no disk letter is left for the rootfs (the disks reach vdz)";
    return std::nullopt;
  }
  return static_cast<char>(highest + 1);
}

std::string_view XfsOptionsRefusal(const UmlDisk &disk,
                                   std::string_view mkfs_xfs_options) {
  if (disk.fstype == "xfs" && mkfs_xfs_options.empty()) {
    return "an xfs disk needs --mkfs-xfs-options (xfs_mkfs_options.bzl)";
  }
  return "";
}

std::optional<std::string> UmlUbdWord(bool time_travel_ext, char letter,
                                      std::string_view image) {
  if (time_travel_ext) return std::nullopt;
  return absl::StrCat("ubd", letter - 'a', "=", image);
}

std::string_view ShellOptionsRefusal(bool has_script, bool has_rootfs,
                                     bool has_append) {
  if (!has_script && (has_rootfs || has_append)) {
    return "--rootfs and --append are for a shell test (--e2e)";
  }
  return "";
}

std::vector<std::string> UmlGuestWords(std::string_view script,
                                       char rootfs_letter,
                                       std::string_view append,
                                       std::string_view filter_word) {
  std::vector<std::string> words;
  if (!script.empty()) words.push_back(absl::StrCat("dcfs_test=", script));
  if (rootfs_letter != '\0') {
    words.push_back(
        absl::StrCat("dcfs_rootfs=/dev/vd", std::string(1, rootfs_letter)));
  }
  for (std::string_view word : absl::StrSplit(append, ' ', absl::SkipEmpty())) {
    words.emplace_back(word);
  }
  if (!filter_word.empty()) words.emplace_back(filter_word);
  return words;
}

bool UmlCopyDiskImage(const std::string &from, const std::string &to,
                      std::string *error) {
  auto fail = [&](std::string_view what, int code) {
    *error = absl::StrCat(
        "cannot copy the rootfs ", from, " to ", to, ": ", what, ": ",
        std::error_code(code, std::generic_category()).message());
    return false;
  };
  int in = open(from.c_str(), O_RDONLY);
  if (in < 0) return fail("open the source", errno);
  int out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC, kImageMode);
  if (out < 0) {
    int code = errno;
    close(in);
    return fail("create the copy", code);
  }
  int code = CopyBytes(in, out);
  close(in);
  if (close(out) != 0 && code == 0) code = errno;
  return code == 0 || fail("copy the bytes", code);
}

std::string UmlMissingOption(
    const std::vector<std::pair<std::string, std::string>> &options) {
  for (const auto &[name, value] : options) {
    if (value.empty()) return absl::StrCat(name, " is missing");
  }
  return "";
}

std::string NeedsRefusal(std::string_view label, std::string_view needs_text,
                         std::string_view provides_text) {
  absl::btree_set<std::string> provided;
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

std::string UmlProvidesText(std::string_view general_text,
                            std::string_view ext_text, bool time_travel_ext) {
  if (!time_travel_ext) return std::string(general_text);
  return absl::StrCat(general_text, "\n", ext_text);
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

std::vector<std::string> UmlKernelWords(bool time_travel, bool noisy) {
  std::vector<std::string> words;
  if (time_travel) words.emplace_back("time-travel");
  if (noisy) words.emplace_back("dcfs_noisy=1");
  return words;
}

std::vector<std::string> UmlExtKernelWords(
    std::string_view time_travel_socket,
    const std::vector<std::string> &vhost_user_sockets, std::string_view seed,
    bool cut_boot, bool noisy) {
  // VIRTIO_ID_BLOCK (include/uapi/linux/virtio_ids.h).
  constexpr int kVirtioBlock = 2;
  std::vector<std::string> words = {
      absl::StrCat(kUmlTimeTravelExtWord, time_travel_socket)};
  for (const std::string &socket : vhost_user_sockets) {
    words.push_back(
        absl::StrCat("virtio_uml.device=", socket, ":", kVirtioBlock));
  }
  words.push_back(
      absl::StrCat("dcfs_disk_read_ns=", kUmlExtDiskLatencies.read_ns));
  words.push_back(
      absl::StrCat("dcfs_disk_write_ns=", kUmlExtDiskLatencies.write_ns));
  words.push_back(
      absl::StrCat("dcfs_disk_flush_ns=", kUmlExtDiskLatencies.flush_ns));
  // Linux v6.18 fs/proc/proc_sysctl.c, process_sysctl_arg: `sysctl.<name>=
  // <value>` is written to /proc/sys/<name> right before init runs. The
  // kernel's defaults are percentages of the free and reclaimable memory, so
  // with them the writeback batches, and the disk requests they make, follow
  // the guest's memory and the size of its initramfs (README.md, "Disk
  // request counts"): 10 MiB and 20 MiB, what 10% and 20% of the 100 MiB
  // free in a 256 MiB guest come to. Not in a noisy guest, which keeps the
  // kernel's defaults. guest/guest.cc DirtyPinProblems has the same numbers.
  if (!noisy) {
    words.emplace_back("sysctl.vm.dirty_background_bytes=10485760");
    words.emplace_back("sysctl.vm.dirty_bytes=20971520");
  }
  if (!seed.empty()) words.push_back(absl::StrCat("dcfs_seed=", seed));
  // Linux v6.18 kernel/panic.c: core_param(panic_on_warn, ...), read by
  // check_panic_on_warn: a WARNING panics ("panic_on_warn=1 panic() instead
  // of WARN()", Documentation/admin-guide/kernel-parameters.txt).
  if (cut_boot) words.emplace_back("panic_on_warn=1");
  return words;
}

std::string UmlExtDiskRefusal(const std::vector<UmlDisk> &disks,
                              bool has_rootfs) {
  if (disks.size() + (has_rootfs ? 1 : 0) > kUmlExtMaxDisks) {
    return absl::StrCat("time-travel=ext serves at most ", kUmlExtMaxDisks,
                        " disks", has_rootfs ? " with the rootfs image" : "");
  }
  std::vector<char> letters;
  letters.reserve(disks.size());
  for (const UmlDisk &disk : disks) letters.push_back(disk.letter);
  std::ranges::sort(letters);
  for (std::size_t index = 0; index < letters.size(); ++index) {
    char expected = static_cast<char>('a' + index);
    if (letters[index] == expected) continue;
    if (index > 0 && letters[index] == letters[index - 1]) {
      return absl::StrCat("time-travel=ext: vd", std::string(1, letters[index]),
                          " is named twice");
    }
    return absl::StrCat(
        "time-travel=ext's disks are /dev/vda, vdb, ... with no gap: vd",
        std::string(1, expected), " is missing");
  }
  return "";
}

std::string UmlRunFailureReason(std::string_view guest_reason,
                                std::optional<int> host_wait_status) {
  if (!guest_reason.empty()) return std::string(guest_reason);
  if (!host_wait_status.has_value()) return "";
  if (WIFEXITED(*host_wait_status) && WEXITSTATUS(*host_wait_status) == 0) {
    return "";
  }
  return absl::StrCat("the time-travel host failed (wait status ",
                      *host_wait_status, ")");
}

bool UmlHostCut(std::optional<int> host_wait_status) {
  return host_wait_status.has_value() && WIFEXITED(*host_wait_status) &&
         WEXITSTATUS(*host_wait_status) == kUmlHostCutExitStatus;
}

std::string UmlBootFailureReason(const UmlVerdict &verdict, int wait_status,
                                 std::optional<int> host_wait_status) {
  if (UmlHostCut(host_wait_status)) return verdict.CutFailureReason();
  return UmlRunFailureReason(verdict.FailureReason(wait_status),
                             host_wait_status);
}

std::string UmlCutBootsProblem(const std::vector<bool> &cuts) {
  if (cuts.empty() || !cuts.back()) return "";
  return absl::StrCat("boot ", cuts.size(),
                      " was cut, and no boot after it checked its images");
}

std::string UmlVerdict::StartFailureReason() const {
  if (Rebooted()) return "the guest rebooted (its /init ran twice)";
  if (!oom_.empty()) return absl::StrCat("guest out of memory: ", oom_);
  if (std::string bound = BoundFailureReason(); !bound.empty()) return bound;
  if (!memory_gap_.empty()) {
    return absl::StrCat(
        "the kernel added the host's brk gap to the guest's memory ('",
        memory_gap_,
        "'); fix: build the kernel with "
        "third_party/linux/0003-um-no-exec-shield-gap.patch; see "
        "test/qemu/README.md, \"A UML guest with time travel\"");
  }
  return "";
}

std::string UmlVerdict::CutFailureReason() const {
  if (std::string start = StartFailureReason(); !start.empty()) return start;
  // A kernel failure first: one ArmCut found is printed before the marker.
  if (!first_failure_.empty() &&
      !absl::StrContains(first_failure_, kUmlDeadLinkPanic)) {
    return absl::StrCat("kernel failure in the guest: ", first_failure_);
  }
  if (!armed_) {
    return absl::StrCat("the cut fired before the test armed it (no ",
                        kUmlCutArmedMarker, " line before the panic)");
  }
  if (first_failure_.empty()) {
    return "the guest did not panic on the dead time-travel link";
  }
  if (!invariant_.empty()) {
    return absl::StrCat("dcfs invariant violated: ", invariant_);
  }
  if (!first_gtest_failure_.empty()) return first_gtest_failure_;
  if (saw_failed_) return "the guest printed TEST-FAILED";
  // The test's end is after the cut's request, which never completes.
  if (!last_exit_.empty()) {
    return absl::StrCat("the guest's test ended before the cut: ", last_exit_);
  }
  return "";
}

namespace {

// The first difference between the boots' lines (`kind` names them in the
// messages), or "".
std::string FirstLinesDifference(
    const std::vector<std::vector<std::string>> &logs, std::string_view kind) {
  if (logs.empty()) return "no boots to compare";
  if (logs[0].empty()) {
    return absl::StrCat("boot 1 printed no ", kind, " lines");
  }
  for (std::size_t boot = 1; boot < logs.size(); ++boot) {
    if (logs[boot].size() != logs[0].size()) {
      return absl::StrCat("boot ", boot + 1, " has ", logs[boot].size(),
                          " lines, boot 1 has ", logs[0].size());
    }
    for (std::size_t line = 0; line < logs[0].size(); ++line) {
      if (logs[boot][line] == logs[0][line]) continue;
      return absl::StrCat("boot ", boot + 1, " line ", line + 1, " differs: '",
                          logs[boot][line], "' against '", logs[0][line], "'");
    }
  }
  return "";
}

}  // namespace

std::string UmlBootLogsDifference(
    const std::vector<std::vector<std::string>> &logs) {
  return FirstLinesDifference(logs, "TT-LOG");
}

std::vector<std::string> UmlRequestLines(std::string_view text) {
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (!absl::StartsWith(line, "TT-")) continue;
    // "TT-REQ boot=1 index=...": the field is the second word.
    std::size_t first = line.find(' ');
    std::string_view rest =
        first == std::string_view::npos ? "" : line.substr(first + 1);
    if (absl::StartsWith(rest, "boot=")) {
      std::size_t end = rest.find(' ');
      rest = end == std::string_view::npos ? "" : rest.substr(end + 1);
      lines.push_back(absl::StrCat(line.substr(0, first), " ", rest));
    } else {
      lines.emplace_back(line);
    }
  }
  return lines;
}

std::string UmlBootRequestsDifference(
    const std::vector<std::vector<std::string>> &requests) {
  return FirstLinesDifference(requests, "TT-REQ");
}

namespace {

// "TT-LOG <test> <step> <value> [<unit>]" as the row "<step> | <unit> |
// <value>" (unit "count" for none); a line of another shape is a row that
// says so, so that it fails the comparison.
std::string LogRow(const std::string &line) {
  constexpr std::size_t kWordsWithoutUnit = 4;
  constexpr std::size_t kStep = 2;
  constexpr std::size_t kValue = 3;
  constexpr std::size_t kUnit = 4;
  std::vector<std::string_view> words =
      absl::StrSplit(line, ' ', absl::SkipEmpty());
  if (words.size() < kWordsWithoutUnit) {
    return absl::StrCat("unparsed | line | ", line);
  }
  return absl::StrCat(words[kStep], " | ",
                      words.size() > kUnit ? words[kUnit] : "count", " | ",
                      words[kValue]);
}

// The disk, kind, first sector, bytes and submission instant of a TT-REQ line
// ("?", 0 and nullopt for what it lacks).
struct RequestFields {
  std::string disk = "?";
  std::string kind = "?";
  std::uint64_t bytes = 0;
  std::optional<std::uint64_t> sector;
  std::optional<std::uint64_t> submit_ns;
};

RequestFields ReadRequest(const std::string &line) {
  RequestFields fields;
  for (std::string_view word : absl::StrSplit(line, ' ')) {
    if (absl::ConsumePrefix(&word, "disk=")) fields.disk = std::string(word);
    if (absl::ConsumePrefix(&word, "kind=")) fields.kind = std::string(word);
    std::uint64_t number = 0;
    if (absl::ConsumePrefix(&word, "bytes=")) {
      static_cast<void>(absl::SimpleAtoi(word, &fields.bytes));
    } else if (absl::ConsumePrefix(&word, "sector=")) {
      if (absl::SimpleAtoi(word, &number)) fields.sector = number;
    } else if (absl::ConsumePrefix(&word, "submit_ns=") &&
               absl::SimpleAtoi(word, &number)) {
      fields.submit_ns = number;
    }
  }
  return fields;
}

constexpr std::uint64_t kSectorBytes = 512;

// How many requests a disk's lines of one kind count. Where the block layer
// cuts a write or a read into requests follows where the guest's pages lie
// (a bio ends where its pages stop being adjacent, and each is cut at the
// ring's 254 segments from its own start), so the same run of sectors,
// submitted at one instant, was 4 requests on one host and 5 on another. A run
// counts once: requests of one disk and kind with one submission instant, each
// starting where another ends, taken in order of sector (then size), so the
// count follows continuity and not the order of the log. A flush, a request
// that lacks a field and one that overlaps another are each their own run.
std::uint64_t CountRuns(std::vector<RequestFields> requests) {
  std::uint64_t runs = 0;
  std::ranges::sort(requests,
                    [](const RequestFields &a, const RequestFields &b) {
                      return std::tie(a.submit_ns, a.sector, a.bytes) <
                             std::tie(b.submit_ns, b.sector, b.bytes);
                    });
  const RequestFields *previous = nullptr;
  for (const RequestFields &request : requests) {
    bool joins =
        previous != nullptr && request.kind != "flush" && request.bytes > 0 &&
        previous->bytes > 0 && request.sector.has_value() &&
        previous->sector.has_value() && request.submit_ns.has_value() &&
        request.submit_ns == previous->submit_ns &&
        *request.sector == *previous->sector + (previous->bytes / kSectorBytes);
    if (!joins) ++runs;
    previous = &request;
  }
  return runs;
}

// The rows of the totals of `requests` (TT-REQ lines): the runs of requests
// (CountRuns) and the bytes of each disk and kind, in the order each first
// appears.
std::vector<std::string> RequestRows(const std::vector<std::string> &requests) {
  std::vector<std::string> names;
  absl::btree_map<std::string, std::vector<RequestFields>> by_name;
  for (const std::string &line : requests) {
    if (!absl::StartsWith(line, "TT-REQ ")) continue;
    RequestFields fields = ReadRequest(line);
    std::string name = absl::StrCat("disk", fields.disk, "-", fields.kind);
    auto [place, fresh] = by_name.try_emplace(name);
    if (fresh) names.push_back(name);
    place->second.push_back(std::move(fields));
  }
  std::vector<std::string> rows;
  rows.reserve(names.size() * 2);
  for (const std::string &name : names) {
    std::uint64_t bytes = 0;
    for (const RequestFields &fields : by_name[name]) bytes += fields.bytes;
    rows.push_back(absl::StrCat(name, " | runs | ", CountRuns(by_name[name])));
    rows.push_back(absl::StrCat(name, " | bytes | ", bytes));
  }
  return rows;
}

// A row's step and metric: what names its value within a build.
std::string RowKey(std::string_view row) {
  std::size_t last = row.rfind(" | ");
  return std::string(last == std::string_view::npos ? row
                                                    : row.substr(0, last));
}

// The rows of an expectation file by the build column ("plain", "cost" or
// "max"), each "step | metric | value", or why the file cannot be read
// (`problem`).
using ExpectedByBuild = absl::btree_map<std::string, std::vector<std::string>>;

// Whether a max row of `step` and `metric` bounds a disk's requests of a
// kind: "diskN-read", "diskN-write" or "diskN-flush", metric "runs".
bool IsDiskRequestBound(std::string_view step, std::string_view metric) {
  if (metric != "runs" || !absl::ConsumePrefix(&step, "disk")) return false;
  std::size_t digits = step.find_first_not_of("0123456789");
  if (digits == 0 || digits == std::string_view::npos) return false;
  step.remove_prefix(digits);
  return step == "-read" || step == "-write" || step == "-flush";
}

ExpectedByBuild ExpectedRows(std::string_view file_name,
                             std::string_view file_text, std::string *problem) {
  constexpr std::size_t kFields = 4;
  ExpectedByBuild rows;
  absl::btree_map<std::string, int> seen;
  int number = 0;
  for (std::string_view line : absl::StrSplit(file_text, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, " | ");
    if (fields.size() != kFields) {
      *problem = absl::StrCat(file_name, " line ", number,
                              " is not '<build> | <step> | <metric> | "
                              "<value>'");
      rows.clear();
      return rows;
    }
    auto [place, fresh] = seen.try_emplace(
        absl::StrCat(fields[0], " | ", fields[1], " | ", fields[2]), number);
    if (!fresh) {
      *problem = absl::StrCat(file_name, " line ", number,
                              " repeats the row of line ", place->second);
      rows.clear();
      return rows;
    }
    if (fields[0] == "max" && !IsDiskRequestBound(fields[1], fields[2])) {
      *problem = absl::StrCat(
          file_name, " line ", number,
          ": a max row bounds the requests of a disk and kind: diskN-read, "
          "diskN-write or diskN-flush with the metric runs; see ",
          "test/qemu/README.md, \"Expected numbers\"");
      rows.clear();
      return rows;
    }
    if (fields[0] != "plain" && fields[0] != "cost" && fields[0] != "max") {
      *problem =
          absl::StrCat(file_name, " line ", number, ": the build '", fields[0],
                       "' has no rows: only plain, cost and max do; see "
                       "test/qemu/README.md, \"Expected numbers\"");
      rows.clear();
      return rows;
    }
    rows[std::string(fields[0])].push_back(
        absl::StrCat(fields[1], " | ", fields[2], " | ", fields.back()));
  }
  return rows;
}

// The "-" and "+" lines of the rows of `build` that `expected` and `measured`
// disagree on; `differing` counts them.
std::string DifferingLines(std::string_view build,
                           const std::vector<std::string> &expected,
                           const std::vector<std::string> &measured,
                           int *differing) {
  absl::btree_map<std::string, std::string> wanted;
  for (const std::string &row : expected) wanted[RowKey(row)] = row;
  absl::btree_map<std::string, std::string> got;
  for (const std::string &row : measured) got[RowKey(row)] = row;
  std::string lines;
  for (const std::string &row : expected) {
    auto found = got.find(RowKey(row));
    if (found != got.end() && found->second == row) continue;
    ++*differing;
    absl::StrAppend(&lines, "\n-", build, " | ", row);
    if (found != got.end()) {
      absl::StrAppend(&lines, "\n+", build, " | ", found->second);
    }
  }
  for (const std::string &row : measured) {
    if (wanted.contains(RowKey(row))) continue;
    ++*differing;
    absl::StrAppend(&lines, "\n+", build, " | ", row);
  }
  return lines;
}

constexpr std::string_view kDaemonStep = "daemon";
constexpr std::string_view kSeparator = " | ";

}  // namespace

std::vector<std::string> UmlMeasurements(
    const std::vector<std::string> &log,
    const std::vector<std::string> &requests, std::string_view cost_daemon) {
  std::vector<std::string> rows;
  rows.reserve(log.size());
  for (const std::string &line : log) rows.push_back(LogRow(line));
  for (std::string &row : RequestRows(requests)) {
    rows.push_back(std::move(row));
  }
  for (std::string_view word : absl::StrSplit(cost_daemon, ' ')) {
    if (!absl::ConsumePrefix(&word, "daemon_")) continue;
    std::pair<std::string_view, std::string_view> count =
        absl::StrSplit(word, '=');
    rows.push_back(
        absl::StrCat(kDaemonStep, " | ", count.first, " | ", count.second));
  }
  return rows;
}

namespace {

bool IsDaemonRow(std::string_view row) {
  return absl::StartsWith(row, absl::StrCat(kDaemonStep, " | "));
}

// The value of a row, its last field.
std::string_view RowValue(std::string_view row) {
  std::size_t last = row.rfind(" | ");
  return last == std::string_view::npos ? row
                                        : row.substr(last + kSeparator.size());
}

// Whether some measured row is of the disk the step `step` names
// ("disk2-read" is of "disk2-"): a bound on a disk that made no request at
// all would otherwise pass on a lost or renumbered disk.
bool DiskIsMeasured(std::string_view step,
                    const std::vector<std::string> &measured) {
  std::size_t dash = step.find('-');
  return std::ranges::any_of(measured, [&](const std::string &row) {
    return absl::StartsWith(row, step.substr(0, dash + 1));
  });
}

// Why the max row `row` cannot be compared with `measured` ("" when it can),
// and its `bound` and the measured `value`. A kind of request a measured disk
// made none of is 0.
std::string BoundNote(const std::string &row,
                      const absl::btree_map<std::string, std::string> &got,
                      const std::vector<std::string> &measured,
                      std::uint64_t *bound, std::uint64_t *value) {
  std::string key = RowKey(row);
  if (!absl::SimpleAtoi(RowValue(row), bound)) {
    return "the bound is not a number";
  }
  auto found = got.find(key);
  if (found != got.end()) {
    if (absl::SimpleAtoi(RowValue(found->second), value)) return "";
    return absl::StrCat("the measurement is not a number: ",
                        RowValue(found->second));
  }
  std::string_view step = std::string_view(key).substr(0, key.find(kSeparator));
  if (DiskIsMeasured(step, measured)) return "";
  return absl::StrCat("the boot measured nothing of '", step,
                      "': that disk made no requests, or is not the disk "
                      "that was meant");
}

// The lines for the max rows of `bounds` that `measured` exceeds or cannot be
// compared with (`exceeded` counts them): "-" the bound and "+" the
// measurement, or a note; when `offer_lower` a bound above its measurement is
// also offered lower.
std::string BoundLines(const std::vector<std::string> &bounds,
                       const std::vector<std::string> &measured,
                       bool offer_lower, int *exceeded) {
  absl::btree_map<std::string, std::string> got;
  for (const std::string &row : measured) got[RowKey(row)] = row;
  std::string lines;
  for (const std::string &row : bounds) {
    std::uint64_t bound = 0;
    std::uint64_t value = 0;
    std::string note = BoundNote(row, got, measured, &bound, &value);
    if (!note.empty()) {
      ++*exceeded;
      absl::StrAppend(&lines, "\n-max | ", row, "\nmax | ", RowKey(row), ": ",
                      note);
    } else if (value > bound || (value < bound && offer_lower)) {
      if (value > bound) ++*exceeded;
      absl::StrAppend(&lines, "\n-max | ", row, "\n+max | ", RowKey(row), " | ",
                      value);
    }
  }
  return lines;
}

}  // namespace

namespace {

constexpr std::string_view kSeeReadme =
    "test/qemu/README.md, \"Expected numbers\"";

// "" when no row of `measurements` repeats a step and metric, else the
// refusal: one row of the file cannot hold both values.
std::string RepeatedRowProblem(std::string_view file_name,
                               const std::vector<std::string> &measurements) {
  absl::btree_set<std::string> keys;
  for (const std::string &row : measurements) {
    if (keys.insert(RowKey(row)).second) continue;
    return absl::StrCat(file_name, ": the boot measured '", RowKey(row),
                        "' twice, and one row of the file cannot hold both; "
                        "fix: make the guest print each step once; see ",
                        kSeeReadme);
  }
  return "";
}

// The refusal for a set of exact rows (`name`) the file lacks, with the
// `measured` rows to add, or "".
std::string NoRowsProblem(std::string_view file_name, std::string_view name,
                          const std::vector<std::string> &expected,
                          const std::vector<std::string> &measured) {
  if (!expected.empty()) return "";
  std::string problem = absl::StrCat(file_name, " has no rows for build ", name,
                                     "; fix: add these lines to ", file_name,
                                     "; see ", kSeeReadme);
  for (const std::string &row : measured) {
    absl::StrAppend(&problem, "\n+", name, " | ", row);
  }
  return problem;
}

// The rows of the plain build and of the cost build that the boot's
// measurements do not match by count, or "".
std::string CountProblem(std::string_view file_name, ExpectedByBuild &file,
                         const std::vector<std::string> &others,
                         const std::vector<std::string> &daemon) {
  std::string problem =
      NoRowsProblem(file_name, "plain", file["plain"], others);
  if (problem.empty()) {
    problem = NoRowsProblem(file_name, "cost", file["cost"], daemon);
  }
  return problem;
}

// What UmlExpectationProblem says of the rows of `file` against the boot's
// measurements, once the file and the measurements are each well formed.
std::string RowsProblem(std::string_view file_name, ExpectedByBuild &file,
                        std::string_view build,
                        const std::vector<std::string> &measurements,
                        bool noisy) {
  if (build != "plain" && build != "asan" && build != "ubsan" &&
      build != "coverage") {
    // A configuration that is none of the four has no rows to hold.
    return NoRowsProblem(file_name, build, {}, measurements);
  }
  // Counts and bounds are judged in the plain build only (russ, 2026-12-20);
  // asan, ubsan and coverage check each test's own assertions.
  // A noisy kernel's rows are not the quiet kernel's (UmlRowsNotJudgedNote).
  if (build != "plain" || noisy) return "";
  std::vector<std::string> daemon;
  std::vector<std::string> others;
  for (const std::string &row : measurements) {
    (IsDaemonRow(row) ? daemon : others).push_back(row);
  }
  if (std::string problem = CountProblem(file_name, file, others, daemon);
      !problem.empty()) {
    return problem;
  }
  int differing = 0;
  std::string lines =
      DifferingLines("plain", file["plain"], others, &differing);
  absl::StrAppend(&lines,
                  DifferingLines("cost", file["cost"], daemon, &differing));
  // A failing run offers the lower bounds too, as the budgets do.
  std::string bounds = BoundLines(file["max"], measurements, true, &differing);
  if (differing == 0) return "";
  absl::StrAppend(&lines, bounds);
  return absl::StrCat(file_name, ": build ", build, ": ", differing,
                      differing == 1 ? " row differs" : " rows differ",
                      " from the boot's measurement; fix: paste the + lines in"
                      " place of the - lines of ",
                      file_name, " (a - line with no + line is deleted); see ",
                      kSeeReadme, lines);
}

}  // namespace

std::string UmlExpectationProblem(std::string_view file_name,
                                  std::string_view file_text,
                                  std::string_view build,
                                  const std::vector<std::string> &measurements,
                                  bool noisy) {
  std::string problem;
  ExpectedByBuild file = ExpectedRows(file_name, file_text, &problem);
  if (problem.empty()) problem = RepeatedRowProblem(file_name, measurements);
  if (problem.empty()) {
    problem = RowsProblem(file_name, file, build, measurements, noisy);
  }
  return problem;
}

std::string UmlBootsDifference(
    const std::vector<std::vector<std::string>> &requests,
    const std::vector<std::vector<std::string>> &logs, bool compare_requests) {
  if (compare_requests) {
    std::string difference = UmlBootRequestsDifference(requests);
    if (!difference.empty()) {
      return absl::StrCat("the boots' requests differ: ", difference);
    }
    // A shell test logs no TT-LOG lines: the requests are its whole log.
    if (std::ranges::all_of(logs,
                            [](const auto &log) { return log.empty(); })) {
      return "";
    }
  }
  std::string difference = UmlBootLogsDifference(logs);
  return difference.empty() ? ""
                            : absl::StrCat("the boots differ: ", difference);
}

std::string_view UmlUnseededBootsProblem(
    const std::vector<std::vector<std::string>> &logs) {
  if (logs.size() < 2) return "fewer than two boots to compare";
  if (logs[0].empty()) return "boot 1 printed no TT-LOG lines";
  for (std::size_t boot = 1; boot < logs.size(); ++boot) {
    if (logs[boot] != logs[0]) return "";
  }
  return "every boot logged the same bytes";
}

std::string_view UmlExpectOptionsRefusal(std::string_view expect,
                                         std::string_view build,
                                         bool request_log, int boots) {
  if (expect.empty() && build.empty()) return "";
  if (expect.empty() || build.empty()) {
    return "--expect and --build go together";
  }
  if (!request_log || boots < 2) {
    return "--expect needs --time-travel-request-log and --boots of 2 or "
           "more: the numbers are a deterministic guest's";
  }
  return "";
}

std::string_view UmlScheduleOptionsRefusal(bool time_travel_ext,
                                           std::string_view schedule) {
  if (!time_travel_ext && !schedule.empty()) {
    return "--schedule needs --time-travel=ext";
  }
  return "";
}

std::string UmlRequestLogOptionRefusal(bool time_travel_ext,
                                       std::string_view value) {
  if (value.empty()) return "";
  if (value != "1") {
    return absl::StrCat("--time-travel-request-log '", value,
                        "' is not 1 (or absent)");
  }
  if (!time_travel_ext) {
    return "--time-travel-request-log needs --time-travel=ext";
  }
  return "";
}

std::vector<std::string> UmlTimeTravelHostArguments(
    const UmlHostCommand &command) {
  std::vector<std::string> argv = {
      command.program, absl::StrCat("--tt=", command.time_travel_socket),
      absl::StrCat("--vu=", absl::StrJoin(command.vhost_user_sockets, ",")),
      absl::StrCat("--image=", absl::StrJoin(command.images, ",")),
      // absl flags are named with underscores.
      absl::StrCat("--latency_read_ns=", kUmlExtDiskLatencies.read_ns),
      absl::StrCat("--latency_write_ns=", kUmlExtDiskLatencies.write_ns),
      absl::StrCat("--latency_flush_ns=", kUmlExtDiskLatencies.flush_ns),
      absl::StrCat("--epoch=", command.epoch_ns)};
  if (!command.schedule.empty()) {
    argv.push_back(absl::StrCat("--schedule=", command.schedule));
  }
  if (command.unscheduled_disks > 0) {
    argv.push_back(
        absl::StrCat("--unscheduled_disks=", command.unscheduled_disks));
  }
  if (!command.progress_file.empty()) {
    argv.push_back(absl::StrCat("--progress=", command.progress_file));
  }
  if (command.request_log) {
    argv.emplace_back("--request_log");
    argv.push_back(absl::StrCat("--request_log_boot=", command.boot));
  }
  return argv;
}

std::string UmlSkipsProblem(std::string_view expected, const SkipReport &seen,
                            std::vector<std::string> *notes) {
  // Not sharded: the runner boots the whole test, every case of it.
  SkipComparison comparison = CompareSkips(false, expected, seen, {});
  if (notes != nullptr) *notes = std::move(comparison.notes);
  if (comparison.problems.empty()) return "";
  return absl::StrCat("skipped checks differ from expected_skips: ",
                      absl::StrJoin(comparison.problems, "; "));
}

std::string_view UmlSeedOptionsRefusal(bool time_travel_ext,
                                       std::string_view seed, bool unseeded,
                                       int boots) {
  if (!time_travel_ext && !seed.empty()) {
    return "--seed needs --time-travel=ext";
  }
  if (!time_travel_ext && unseeded) {
    return "--unseeded needs --time-travel=ext";
  }
  if (unseeded && !seed.empty()) return "--unseeded excludes --seed";
  if (unseeded && boots < 2) {
    return "--unseeded needs --boots 2 or more: it checks they differ";
  }
  return "";
}

bool UmlNoisyRequested(
    absl::FunctionRef<std::optional<std::string>(std::string_view)> get) {
  return get("DCFS_NOISY") == "1";
}

std::string UnsupportedKnob(
    absl::FunctionRef<std::optional<std::string>(std::string_view)> get) {
  // DCFS_WALFRAMES is off at 0 (run-qemu.sh); the others are off when unset.
  for (std::string_view knob :
       {"DCFS_SEED", "DCFS_FORCE_CPUS", "DCFS_MEM", "DCFS_WALFRAMES"}) {
    std::optional<std::string> value = get(knob);
    if (!value.has_value() || value->empty()) continue;
    if (*value == "0" && knob == "DCFS_WALFRAMES") {
      continue;
    }
    return absl::StrCat(knob, "=", *value,
                        " is set; uml_runner does not honour it (run the "
                        "QEMU target, or unset it)");
  }
  return "";
}

void UmlVerdict::FeedCutLine(std::string_view line) {
  // gtest's lines for a failed test, the one that names an assertion first
  // (a cut boot never prints its summary): "[  FAILED  ] Suite.Test" and
  // "file:line: Failure".
  if (first_gtest_failure_.empty() && (absl::StartsWith(line, "[  FAILED  ]") ||
                                       absl::EndsWith(line, ": Failure"))) {
    first_gtest_failure_ = std::string(line);
  }
  // Armed only before the kernel's first failure: a marker after the
  // panic is no proof that the test reached the cut's request.
  if (line == kUmlCutArmedMarker && first_failure_.empty()) armed_ = true;
}

// What the kernel's bound prints (third_party/linux/0008).
constexpr std::string_view kTtBoundMarker = "tt-bound: ";

void UmlVerdict::FeedBoundLine(std::string_view line) {
  size_t at = line.find(kTtBoundMarker);
  if (at == std::string_view::npos) return;
  std::string_view bound = line.substr(at);
  if (first_bound_.empty()) first_bound_ = std::string(bound);
  bound_matched_ = bound_matched_ || (!bound_pattern_.empty() &&
                                      RE2::PartialMatch(bound, bound_pattern_));
}

void UmlVerdict::FeedRunLine(std::string_view line) {
  if (absl::StrContains(line, "[ RUN      ]")) saw_run_ = true;
}

void UmlVerdict::Feed(std::string_view line) {
  line = absl::StripSuffix(line, "\r");
  if (line == kUmlBootMarker) ++boots_;
  FeedDeadlockLine(line);
  if (absl::StartsWith(line, "DCFS-TEST-EXIT=")) last_exit_ = std::string(line);
  if (absl::StartsWith(line, "ALL-TESTS-PASSED")) saw_passed_ = true;
  if (absl::StartsWith(line, "TEST-FAILED")) saw_failed_ = true;
  FeedRunLine(line);
  FeedCutLine(line);
  if (absl::StartsWith(line, "TT-LOG ")) time_log_.emplace_back(line);
  if (absl::StartsWith(line, "MEM total=")) saw_mem_ = true;
  if (absl::StrContains(line, "Initramfs unpacking failed")) {
    initramfs_failed_ = true;
  }
  if (first_failure_.empty() && IsKernelFailure(line)) {
    first_failure_ = std::string(line);
  }
  if (oom_.empty() && IsOutOfMemory(line)) oom_ = std::string(line);
  FeedBoundLine(line);
  if (memory_gap_.empty() && absl::StartsWith(line, "Adding ") &&
      absl::EndsWith(line,
                     " bytes to physical memory to account for "
                     "exec-shield gap")) {
    memory_gap_ = std::string(line);
  }
  if (invariant_.empty() &&
      absl::StartsWith(line, "DCFS-INVARIANT-VIOLATION ")) {
    invariant_ = std::string(line);
  }
  FeedCostLine(line);
  FeedCoverageLine(line);
  FeedSkipLine(line);
}

void UmlVerdict::FeedDeadlockLine(std::string_view line) {
  // The guest's own verdict of a deadlock: its header, then a line for each
  // task (deadlock_verdict.h).
  if (line == kDeadlockHeader) {
    in_deadlock_ = deadlock_.empty();
    return;
  }
  if (!in_deadlock_) return;
  std::optional<DeadlockedTask> task = ParseDeadlockTask(line);
  if (task.has_value()) {
    deadlock_.push_back(*task);
  } else {
    in_deadlock_ = false;
  }
}

void UmlVerdict::FeedCostLine(std::string_view line) {
  // run-qemu.sh judges the last `^COST ` line of the log.
  std::string plain = PlainLine(line);
  if (absl::StartsWith(plain, "COST ")) {
    cost_no_disk_counts_ = absl::StrContains(plain, " reads=?");
  }
  if (absl::StartsWith(plain, "COST-DAEMON ") &&
      absl::StrContains(plain, " daemon_steps=")) {
    cost_daemon_ = plain;
  }
}

void UmlVerdict::FeedSkipLine(std::string_view line) {
  if (std::optional<SkippedName> skipped = SkippedCheck(PlainLine(line))) {
    skips_.push_back(*std::move(skipped));
  }
}

void UmlVerdict::FeedCoverageLine(std::string_view line) {
  // The profile runtime's error for a profile it could not write (run-qemu.sh
  // greps its serial log for the same words).
  if (lost_profile_.empty() && absl::StrContains(line, "LLVM Profile Error")) {
    lost_profile_ = std::string(line);
  }
}

std::string UmlVerdict::BoundFailureReason() const {
  if (bound_pattern_.empty()) {
    if (first_bound_.empty()) return "";
    return absl::StrCat(
        "the kernel's time-travel bound fired in a guest not declared to "
        "spin (expect_bound): ",
        first_bound_);
  }
  if (bound_matched_) return "";
  return absl::StrCat(
      "the guest is declared to spin but no tt-bound line "
      "matched ",
      bound_pattern_,
      first_bound_.empty() ? " (none came)" : absl::StrCat(": ", first_bound_));
}

std::string UmlVerdict::HangFailureReason(bool require_run) const {
  if (std::string start = StartFailureReason(); !start.empty()) return start;
  if (!first_failure_.empty()) {
    return absl::StrCat("kernel failure in the guest: ", first_failure_);
  }
  if (!invariant_.empty()) {
    return absl::StrCat("dcfs invariant violated: ", invariant_);
  }
  if (UndeclaredBound()) return BoundFailureReason();
  if (require_run && !saw_run_) {
    return "the guest hung before its test ran (no [ RUN ] line)";
  }
  return "";
}

std::string UmlLimitRefusal(std::string_view limit_text,
                            std::int64_t default_seconds,
                            std::int64_t *seconds) {
  *seconds = default_seconds;
  if (!limit_text.empty() &&
      (!absl::SimpleAtoi(limit_text, seconds) || *seconds < 1)) {
    return absl::StrCat("--limit '", limit_text, "' is not a count of seconds");
  }
  return "";
}

std::string UmlExpectHangRefusal(bool expect_hang, int boots,
                                 std::int64_t limit_seconds,
                                 std::int64_t minimum_seconds) {
  if (expect_hang && boots > 1) {
    return "--expect-hang is for a guest booted once";
  }
  if (expect_hang && limit_seconds <= minimum_seconds) {
    return absl::StrCat("--expect-hang needs a limit over ", minimum_seconds,
                        " s");
  }
  return "";
}

std::string UmlEndedReason(bool expect_hang, std::string_view reason) {
  if (expect_hang && reason.empty()) {
    return "the guest ended before its limit (--expect-hang)";
  }
  return std::string(reason);
}

std::string UmlHangReason(const UmlVerdict &verdict, bool expect_hang,
                          std::string_view send_error,
                          std::string_view dump_problem,
                          std::int64_t limit_seconds) {
  std::vector<std::string_view> problems;
  std::string guest = verdict.HangFailureReason(expect_hang);
  if (!guest.empty()) problems.push_back(guest);
  if (!send_error.empty()) {
    problems.push_back(send_error);
  } else if (!dump_problem.empty()) {
    problems.push_back(dump_problem);
  }
  std::string joined = absl::StrJoin(problems, "; ");
  if (!expect_hang) {
    joined =
        absl::StrCat("HANG-SUSPECTED (guest limit ", limit_seconds, " s",
                     joined.empty() ? "" : absl::StrCat("; ", joined), ")");
  }
  return joined;
}

std::string UmlBazelLimitReason(const UmlVerdict &verdict,
                                std::string_view send_error,
                                std::string_view dump_problem,
                                std::int64_t limit_seconds,
                                std::int64_t starved_ns) {
  std::vector<std::string> problems;
  std::string guest = verdict.HangFailureReason(false);
  if (!guest.empty()) problems.push_back(guest);
  if (starved_ns > 0) {
    problems.emplace_back(
        absl::StrCat("the guest waited ", starved_ns, " ns for a CPU"));
  }
  if (!send_error.empty()) {
    problems.emplace_back(send_error);
  } else if (!dump_problem.empty()) {
    problems.emplace_back(dump_problem);
  }
  return absl::StrCat("PROGRESSING AT BAZEL'S LIMIT (guest limit ",
                      limit_seconds, " s", problems.empty() ? "" : "; ",
                      absl::StrJoin(problems, "; "), ")");
}

std::string UmlVerdict::FailureReason(int wait_status) const {
  if (std::string start = StartFailureReason(); !start.empty()) return start;
  // The guest ends itself at a deadlock, before its MEM line: its verdict is
  // the reason, not that missing line.
  if (!deadlock_.empty()) return DeadlockVerdictText(deadlock_);
  if (initramfs_failed_ || !saw_mem_) {
    return "no MEM line in the console (guest/init's memory sampler)";
  }
  if (!first_failure_.empty()) {
    return absl::StrCat("kernel failure in the guest: ", first_failure_);
  }
  if (!invariant_.empty()) {
    return absl::StrCat("dcfs invariant violated: ", invariant_);
  }
  // run-qemu.sh's COST_FAIL: after the invariant, before the exit line.
  if (cost_no_disk_counts_) {
    return "the COST line has no disk counts (reads=?) for a test that names "
           "a disk: the counters found none (test/qemu/cost_report.cc)";
  }
  if (std::string ended = WaitStatusFailure(wait_status); !ended.empty()) {
    return ended;
  }
  // run-qemu.sh without --unit: `grep -q ^ALL-TESTS-PASSED && ! grep -q
  // ^TEST-FAILED`.
  if (mode_ == UmlMode::kShell) {
    if (saw_failed_) return "the guest printed TEST-FAILED";
    if (!saw_passed_) return "no ALL-TESTS-PASSED line";
    return "";
  }
  // run-qemu.sh: the last DCFS-TEST-EXIT= line, and it passes when that line
  // starts with DCFS-TEST-EXIT=0 (so "DCFS-TEST-EXIT=0x" passes there too).
  // A NUL byte in the log is a byte of its line, there (grep -a) and here.
  if (last_exit_.empty()) return "no DCFS-TEST-EXIT line";
  if (!absl::StartsWith(last_exit_, "DCFS-TEST-EXIT=0")) return last_exit_;
  return "";
}

std::string_view UmlRowsNotJudgedNote(bool noisy) {
  if (!noisy) return "";
  return "the expected rows were not judged: the run is noisy (DCFS_NOISY=1) "
         "and they are the quiet kernel's";
}

}  // namespace dcfs
