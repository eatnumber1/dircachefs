// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The decisions of uml_runner.cc that need no UML: the verdict of a guest's
// console (as test/qemu/scripts/run-qemu.sh --unit reads its serial log), the
// refusals of a run, and the parsing of a disk-spec. Separate from the runner
// so that a host test (uml_verdict_test.cc) feeds them canned logs.
#ifndef TEST_QEMU_UML_VERDICT_H_
#define TEST_QEMU_UML_VERDICT_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "test/qemu/uml_boot_marker.h"

namespace dcfs {

// run-qemu.sh's disk-spec: <device>:<fstype>:<size>[:<mkfs options>].
struct UmlDisk {
  char letter;
  std::string fstype;
  std::uint64_t bytes;
  std::vector<std::string> mkfs_options;
};

// "320M" as bytes: a number with an optional K, M or G of 1024 (truncate's).
std::optional<std::uint64_t> ParseUmlSize(std::string_view text);

// Fills `disk`; on a bad spec returns false and says why in `error`.
bool ParseUmlDisk(std::string_view spec, UmlDisk *disk, std::string *error);

// run-qemu.sh's rootfs disk: the letter after the highest of `disks` (a, with
// none). nullopt, and why in `error`, when the letters run out.
std::optional<char> UmlRootfsLetter(const std::vector<UmlDisk> &disks,
                                    std::string *error);

// "" when `disk` can be made with the --mkfs-xfs-options the runner was given
// (xfs_mkfs_options.bzl, a comma list): an xfs disk without them would be a
// plain xfs, which lacks the features dcfs's tests need and fails nothing.
std::string XfsOptionsRefusal(const UmlDisk &disk,
                              std::string_view mkfs_xfs_options);

// "" when the options of a shell test are consistent: --rootfs and --append
// are for a test with a script (--e2e), else why not.
std::string ShellOptionsRefusal(bool has_script, bool has_rootfs,
                                bool has_append);

// The words a shell test adds to the guest's kernel command line, in
// run-qemu.sh's order: dcfs_test=<script> (when there is a script),
// dcfs_rootfs=/dev/vd<letter> (when `rootfs_letter` is not '\0'), then the
// words of `append` (split at spaces; empty words dropped).
std::vector<std::string> UmlGuestWords(std::string_view script,
                                       char rootfs_letter,
                                       std::string_view append);

// Copies the file `from` to `to` (replacing it) as a file the owner may write,
// whatever the mode of `from`: UML writes its disks, and Bazel's outputs are
// read-only. False, and why (with the errno text) in `error`, when opening,
// reading, writing or closing fails.
bool UmlCopyDiskImage(const std::string &from, const std::string &to,
                      std::string *error);

// "" when no value of `options` ({name, value}) is empty, else the first one's
// name: a runner started without an option must not mean "none".
std::string UmlMissingOption(
    const std::vector<std::pair<std::string, std::string>> &options);

// "" when the rows of test_needs.txt for `label` name only needs that
// uml_provides.txt lists (a test with no row needs nothing special), else why
// not. Both are the files' contents.
std::string NeedsRefusal(std::string_view label, std::string_view needs_text,
                         std::string_view provides_text);

// "" when the rows of test_needs.txt for `label` do not name real_time, else
// why not: under `time-travel` the guest's clock is not the host's, which is
// what real_time says a test's verdict needs. `needs_text` is the file's
// contents.
std::string TimeTravelRefusal(std::string_view label,
                              std::string_view needs_text);

// The words a test adds to the UML kernel's own command line: `time-travel`
// (plain mode: the clock jumps over idle time, and CPU time is real) when
// `time_travel` is set, and `dcfs_noisy=1` (guest/init then leaves the quiet
// kernel's sysctls at the kernel's defaults, as run-qemu.sh's word does) when
// `noisy` is.
std::vector<std::string> UmlKernelWords(bool time_travel, bool noisy);

// Whether DCFS_NOISY=1 is set (`get` is getenv): the weekly noisy run. UML
// honours the sysctl half of it; its one CPU stays one (run-qemu.sh gives a
// noisy guest two).
bool UmlNoisyRequested(
    absl::FunctionRef<std::optional<std::string>(std::string_view)> get);

// "" when none of the environment knobs that run-qemu.sh turns into guest
// behaviour (DCFS_SEED, DCFS_FORCE_CPUS, DCFS_MEM, DCFS_WALFRAMES) is set,
// else the one that is: this runner does not honour them. DCFS_NOISY is
// honoured (UmlNoisyRequested). `get` is getenv.
std::string UnsupportedKnob(
    absl::FunctionRef<std::optional<std::string>(std::string_view)> get);

// How a guest test ends: a unit test (run-qemu.sh --unit) with a
// DCFS-TEST-EXIT= line, a shell-driven test with ALL-TESTS-PASSED or
// TEST-FAILED.
enum class UmlMode { kUnit, kShell };

// What the guest's console showed, as run-qemu.sh reads the serial log.
class UmlVerdict {
 public:
  explicit UmlVerdict(UmlMode mode = UmlMode::kUnit) : mode_(mode) {}

  void Feed(std::string_view line);

  // Whether /init ran a second time: the guest restarted itself.
  bool Rebooted() const { return boots_ > 1; }

  // "" for a pass, else why not. The checks and their order are run-qemu.sh's
  // after the guest ends (lines 1272-1404): out of memory, the MEM line (or a
  // failed unpack), a kernel failure, a violated invariant, then the last
  // DCFS-TEST-EXIT= line; a guest restart comes first, and how UML ended
  // (`wait_status`, from waitpid) before the exit line.
  std::string FailureReason(int wait_status) const;

 private:
  UmlMode mode_;
  std::string last_exit_, first_failure_, oom_, invariant_;
  bool saw_passed_ = false;
  bool saw_failed_ = false;
  int boots_ = 0;
  bool saw_mem_ = false;
  bool initramfs_failed_ = false;
};

}  // namespace dcfs

#endif  // TEST_QEMU_UML_VERDICT_H_
