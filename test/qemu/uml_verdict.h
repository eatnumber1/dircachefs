// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The decisions of uml_runner.cc that need no UML: the verdict of a guest's
// console (as test/qemu/scripts/run-qemu.sh --unit reads its serial log), the
// refusals of a run, and the parsing of a disk-spec. Separate from the runner
// so that a host test (uml_verdict_test.cc) feeds them canned logs.
#ifndef TEST_QEMU_UML_VERDICT_H_
#define TEST_QEMU_UML_VERDICT_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "test/qemu/deadlock_verdict.h"
#include "test/qemu/skip_check.h"
#include "test/qemu/uml_boot_marker.h"

namespace dcfs {

// run-qemu.sh's disk-spec: <device>:<fstype>:<size>[:<mkfs options>].
struct UmlDisk {
  char letter;
  std::string fstype;
  std::uint64_t bytes;
  std::vector<std::string> mkfs_options = {};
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
std::string_view XfsOptionsRefusal(const UmlDisk &disk,
                                   std::string_view mkfs_xfs_options);

// The kernel word that gives UML the disk vd<letter> from `image` as a ubd
// device ("ubd1=image" for 'b'), or nothing under time-travel=ext, whose disks
// are virtio devices served by the host program from the same images: a ubd
// word as well would be a second device on one image.
std::optional<std::string> UmlUbdWord(bool time_travel_ext, char letter,
                                      std::string_view image);

// "" when the options of a shell test are consistent: --rootfs and --append
// are for a test with a script (--e2e), else why not.
std::string_view ShellOptionsRefusal(bool has_script, bool has_rootfs,
                                     bool has_append);

// The words a shell test adds to the guest's kernel command line, in
// run-qemu.sh's order: dcfs_test=<script> (when there is a script),
// dcfs_rootfs=/dev/vd<letter> (when `rootfs_letter` is not '\0'), then the
// words of `append` (split at spaces; empty words dropped), then
// `filter_word` (GuestFilterWord's; "" for none), where run-qemu.sh puts it.
std::vector<std::string> UmlGuestWords(std::string_view script,
                                       char rootfs_letter,
                                       std::string_view append,
                                       std::string_view filter_word);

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

// The needs a guest provides: `general_text` (uml_provides.txt, what every
// UML guest provides) and, when the guest is booted with time-travel=ext,
// `ext_text` (uml_ext_provides.txt: what only an ext guest provides, such as
// virtio-blk disk names). Both are the files' contents; the result is one
// list, for NeedsRefusal.
std::string UmlProvidesText(std::string_view general_text,
                            std::string_view ext_text, bool time_travel_ext);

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

// The latency of each kind of request of a `time-travel=ext` guest's disk, in
// guest nanoseconds: the host program's flags and the guest's command line
// (dcfs_disk_read_ns= and its kin) say the same numbers. Different for each
// kind, so that a test of one cannot pass on another's.
struct UmlDiskLatencies {
  std::uint64_t read_ns;
  std::uint64_t write_ns;
  std::uint64_t flush_ns;
};
inline constexpr UmlDiskLatencies kUmlExtDiskLatencies = {
    .read_ns = 1'048'576, .write_ns = 2'097'152, .flush_ns = 4'194'304};

// The size of the unformatted /dev/vda of a `time-travel=ext` test with no
// disk of its own.
inline constexpr std::uint64_t kUmlExtRawDiskBytes = std::uint64_t{16} << 20;

// The most disks of a `time-travel=ext` test: the test's, a scratch one and a
// spare (xfstests has a test and a scratch device). Each is a vhost-user
// device the host program serves; the kernel and the controller have no
// limit of their own.
inline constexpr std::size_t kUmlExtMaxDisks = 3;

// The words of a `time-travel=ext` guest instead of plain `time-travel`:
// `time-travel=ext:<time-travel socket>`, each disk at its vhost-user socket
// as a virtio device (`virtio_uml.device=<socket>:2`, id 2 a block device),
// in order, and the disks' latencies for the guest's tests. The kernel
// registers the devices in the order of the words, so the first socket is
// /dev/vda, the second /dev/vdb. A non-empty `seed` adds `dcfs_seed=<seed>`;
// a `cut_boot` adds `panic_on_warn=1`, so that a WARNING after ArmCut, which
// loglevel=3 hides, fails it. Unless `noisy`, the `sysctl.vm.dirty_bytes=` and
// `sysctl.vm.dirty_background_bytes=` words (guest/dirty_pin_test.cc).
std::vector<std::string> UmlExtKernelWords(
    std::string_view time_travel_socket,
    const std::vector<std::string> &vhost_user_sockets,
    std::string_view seed = "", bool cut_boot = false, bool noisy = false);

// "" when the disks of a `time-travel=ext` test can be served: at most
// kUmlExtMaxDisks counting the rootfs image (the device after the disks, as
// UmlRootfsLetter says), named vda, vdb, ... with no gap (in any order in
// `disks`). A test with no disk and no rootfs gets an unformatted vda
// (kUmlExtRawDiskBytes), which no guest init mounts: its requests are the
// test's own.
std::string UmlExtDiskRefusal(const std::vector<UmlDisk> &disks,
                              bool has_rootfs);

// uml_time_travel_host's exit status when the schedule's power cut ended the
// run as planned (UmlTimeTravelHostEnd::kCut). 1 and 2 are its failures.
inline constexpr int kUmlHostCutExitStatus = 3;

// Whether the host of a boot (its wait status, if there was one) exited
// kUmlHostCutExitStatus: the boot was cut, and the next starts from its
// images.
bool UmlHostCut(std::optional<int> host_wait_status);

// Why a boot failed: `guest_reason` (UmlVerdict::FailureReason) when it is not
// empty, else the time-travel host's wait status when there was a host and it
// did not exit 0, else "".
std::string UmlRunFailureReason(std::string_view guest_reason,
                                std::optional<int> host_wait_status);

// "" when the checks the boots skipped (`seen`, the UmlVerdict::Skips of every
// boot, joined) are exactly the names of `expected` (the text of
// --expected-skips=, as run-qemu.sh's: "A,B", with "?A" for a name that may
// also not skip), else why not, worded as run-qemu.sh words it: an unlisted
// skip with the guest's reason, then a listed name that never skipped. A
// "?A" that did not skip is said in `notes` (if not null), not a failure. The
// rule is CompareSkips (skip_check.h), pressure_probe --skips' too.
std::string UmlSkipsProblem(std::string_view expected, const SkipReport &seen,
                            std::vector<std::string> *notes = nullptr);

class UmlVerdict;

// Why a boot failed: UmlVerdict::CutFailureReason for one the host cut
// (UmlHostCut), else UmlRunFailureReason of UmlVerdict::FailureReason
// (`wait_status` is UML's).
std::string UmlBootFailureReason(const UmlVerdict &verdict, int wait_status,
                                 std::optional<int> host_wait_status);

// "" unless the last boot was cut (`cuts`, one per boot in order): then no
// boot checked the images it left.
std::string UmlCutBootsProblem(const std::vector<bool> &cuts);

// "" when every boot's TT-LOG lines (UmlVerdict::TimeLog) are the same bytes
// and there is something to compare, else the first difference: two boots of
// a deterministic guest log the same clock readings.
std::string UmlBootLogsDifference(
    const std::vector<std::vector<std::string>> &logs);

// The lines of a time-travel host's request log (`text`, what it wrote to
// its standard error: lines that begin "TT-"), in order, each without its
// " boot=N" field, which names the boot and so differs between boots. Other
// lines (the host's own messages) are left out.
std::vector<std::string> UmlRequestLines(std::string_view text);

// "" when every boot's request lines (UmlRequestLines) are the same bytes and
// there is something to compare, else the first difference: two boots of a
// deterministic guest submit and complete the same requests at the same
// virtual times.
std::string UmlBootRequestsDifference(
    const std::vector<std::vector<std::string>> &requests);

// What a boot measured, as the rows "step | metric | value" of an expectation
// file (UmlExpectationProblem): each TT-LOG line ("TT-LOG <test> <step>
// <value> [<unit>]": unit "count" for none), then a request count and a byte
// count for each disk and kind of the TT-REQ lines ("disk1-read | requests |
// N"), then "daemon | steps", "daemon | transactions" and "daemon |
// backing_calls" from `cost_daemon` (UmlVerdict::CostDaemon, the sum over the
// test's daemon starts; no row for a count it lacks, as in a hung run).
std::vector<std::string> UmlMeasurements(
    const std::vector<std::string> &log,
    const std::vector<std::string> &requests, std::string_view cost_daemon);

// "" when the file `file_text` (`file_name`) holds the `measurements`, else
// why not, as a failure with its fix. A line is "<set> | <step> | <metric> |
// <value>" (blank and "#" lines are comments), the set one of: plain (exact),
// cost (exactly the "daemon" rows) and max (upper bounds on the measurement of
// that step and metric, 0 if none). All three are checked for build "plain"
// only: asan, ubsan and coverage pass with any rows (russ, 2026-12-20), and
// any other build is refused. The refusal prints each differing row with "-"
// the file's and "+" the measurement, so that the fix is to paste the "+" lines
// over the "-" lines; a failure also offers lower bounds. A file lacking the
// rows `build` checks, or with another set, is refused.
std::string UmlExpectationProblem(std::string_view file_name,
                                  std::string_view file_text,
                                  std::string_view build,
                                  const std::vector<std::string> &measurements,
                                  bool noisy = false);

// The line a noisy run prints in place of the rows' verdict, "" for a quiet
// one: UmlExpectationProblem with `noisy` judges no rows, which are the quiet
// kernel's.
std::string_view UmlRowsNotJudgedNote(bool noisy);

// "" when several boots that each passed agree, else the first difference,
// worded as the runner's failure: with `compare_requests` (the host logged
// requests) the boots' request lines must be the same bytes
// (UmlBootRequestsDifference), and then so must their TT-LOG lines, unless
// no boot printed any (a shell test logs none, and its requests are its whole
// log); a boot with TT-LOG lines against one with none is a difference.
// Without `compare_requests` the TT-LOG lines are compared and must exist.
std::string UmlBootsDifference(
    const std::vector<std::vector<std::string>> &requests,
    const std::vector<std::vector<std::string>> &logs, bool compare_requests);

// "" when uml_runner's --limit (`limit_text`, empty for `default_seconds`,
// the limit of Bazel's class) is a count of seconds, which `*seconds` is,
// else why not.
std::string UmlLimitRefusal(std::string_view limit_text,
                            std::int64_t default_seconds,
                            std::int64_t *seconds);

// "" when --expect-hang (`expect_hang`) means something, else why not: it
// needs a guest booted once (`boots`) and a limit of more than
// `minimum_seconds` (kNoDumpLimit), as qemu_cc_test's expect_hang does.
std::string UmlExpectHangRefusal(bool expect_hang, int boots,
                                 std::int64_t limit_seconds,
                                 std::int64_t minimum_seconds);

// How a boot that ended before its limit failed ("" for a pass), given
// `reason`, UmlBootFailureReason's. With --expect-hang a pass is a failure:
// the guest did not hang.
std::string UmlEndedReason(bool expect_hang, std::string_view reason);

// How a boot ended at Bazel's limit while the guest was still progressing
// failed: never "". Said apart from HANG-SUSPECTED, as it is not one: the
// problems are UmlHangReason's, and `starved_ns` > 0 (the run-queue wait the
// looks saw) adds that the guest waited that long for a CPU.
std::string UmlBazelLimitReason(const UmlVerdict &verdict,
                                std::string_view send_error,
                                std::string_view dump_problem,
                                std::int64_t limit_seconds,
                                std::int64_t starved_ns);

// How a boot still running at its limit failed, killed there: never "" unless
// the hang was expected (--expect-hang) and as meant. The problems are those
// of `verdict` (HangFailureReason: a kernel failure before the dump is not
// lost, and the test's [ RUN ] line is required only for an expected hang),
// `send_error` (the dump could not be asked for) and `dump_problem`
// (UmlHangDump::Problem, for a dump that was asked for), in that order.
std::string UmlHangReason(const UmlVerdict &verdict, bool expect_hang,
                          std::string_view send_error,
                          std::string_view dump_problem,
                          std::int64_t limit_seconds);

// "" when uml_runner's --schedule (`schedule`, empty for none) means
// something: only a time-travel=ext guest has a controller to schedule.
std::string_view UmlScheduleOptionsRefusal(bool time_travel_ext,
                                           std::string_view schedule);

// "" when uml_runner's --time-travel-request-log (`value`, empty for none)
// means something: it is "1", and only a time-travel=ext guest has a host
// to print the log.
std::string UmlRequestLogOptionRefusal(bool time_travel_ext,
                                       std::string_view value);

// "" when uml_runner's --expect (`expect`, a file of expected numbers, empty
// for none) and --build (`build`, the configuration's name in that file)
// mean something, else why not: they go together, and the numbers are
// checked against the request log of a guest booted more than once
// (`request_log`, `boots`), so that what is checked is a deterministic guest's.
std::string_view UmlExpectOptionsRefusal(std::string_view expect,
                                         std::string_view build,
                                         bool request_log, int boots);

// What the host of one boot is started with.
struct UmlHostCommand {
  std::string program;
  std::string time_travel_socket;
  std::vector<std::string> vhost_user_sockets;
  std::vector<std::string> images;
  std::uint64_t epoch_ns;
  // The boot's schedule, "" for none (the boot after a cut has none).
  std::string schedule;
  // Whether the host prints the request log, and this boot's number, from 1,
  // which the log's lines carry.
  bool request_log;
  int boot;
  // How many of the last disks are outside the schedule and the log
  // (UmlTimeTravelHostOptions::unscheduled_disks): the coverage disk.
  std::size_t unscheduled_disks = 0;
  // The file the host keeps its progress in (--progress), "" for none.
  std::string progress_file = {};
};

// The host's argv: the program, then its flags, the disk latencies of
// kUmlExtDiskLatencies among them.
std::vector<std::string> UmlTimeTravelHostArguments(
    const UmlHostCommand &command);

// "" when uml_runner's --seed (`seed`, empty for none) and --unseeded mean
// something, else why not: both are for a time-travel=ext guest only, they
// exclude each other, and --unseeded checks that boots differ so it needs
// `boots` of 2 or more.
std::string_view UmlSeedOptionsRefusal(bool time_travel_ext,
                                       std::string_view seed, bool unseeded,
                                       int boots);

// For a guest with no seed (its randomness is the host's): "" when some
// boot's TT-LOG lines differ from the first boot's (the lines are the same
// count and there are some), else why the boots do not show it.
std::string_view UmlUnseededBootsProblem(
    const std::vector<std::vector<std::string>> &logs);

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

  // Declares the guest a spinner (--expect-bound): the kernel's bound
  // (third_party/linux/0008) is meant to fire in it, and a line it prints
  // ("tt-bound: <comm> pid <pid>: <count> syscalls without a step, last
  // nr=<nr> ret=<ret>") matches `pattern`, an RE2 pattern found anywhere in
  // the line. Without it (an empty `pattern`) any such line fails the run,
  // naming the first.
  void ExpectBound(std::string pattern) { bound_pattern_ = std::move(pattern); }
  // Whether a tt-bound line has come in a guest not declared to spin: the run
  // fails (BoundFailureReason), so a runner past its limit ends it at once.
  bool UndeclaredBound() const {
    return bound_pattern_.empty() && !first_bound_.empty();
  }

  // Whether /init ran a second time: the guest restarted itself.
  bool Rebooted() const { return boots_ > 1; }

  // The lines that began with "TT-LOG ", in order: what a guest logs of its
  // own clock (UmlBootLogsDifference compares them across boots).
  const std::vector<std::string> &TimeLog() const { return time_log_; }

  // The last "COST-DAEMON" line that has the daemon's counts
  // (" daemon_steps="), "" for none: the counters summed over the test's
  // daemon starts (cost_report). A hung run never prints it.
  const std::string &CostDaemon() const { return cost_daemon_; }

  // The checks the guest said it skipped ("TEST NAME SKIP (reason)" or
  // gtest's "[  SKIPPED ] Suite.Test"), in order: UmlSkipsProblem judges
  // them over all the boots.
  const SkipReport &Skips() const { return skips_; }

  // The deadlock the guest found (guest/deadlock.h): the tasks of the lines
  // after its header, empty for none. FailureReason says it before anything
  // else but a restart or the memory.
  const std::vector<DeadlockedTask> &Deadlock() const { return deadlock_; }

  // The first "LLVM Profile Error" line, "" for none: a coverage profile the
  // guest could not write (its root tmpfs full), which fails a coverage run.
  const std::string &LostProfile() const { return lost_profile_; }

  // "" for a pass, else why not. The checks and their order are run-qemu.sh's
  // after the guest ends (lines 1272-1404): out of memory, the MEM line (or a
  // failed unpack), a kernel failure, a violated invariant, a COST line
  // without disk counts (reads=?), then the last
  // DCFS-TEST-EXIT= line; a guest restart comes first, and how UML ended
  // (`wait_status`, from waitpid) before the exit line.
  std::string FailureReason(int wait_status) const;

  // The same for a boot the host cut as scheduled, which never reaches its
  // end and whose kernel panics when the time-travel link closes
  // (kUmlDeadLinkPanic). "" when it did not restart or run out of memory
  // (no MEM line is due: init prints it at the end), the guest printed
  // kUmlCutArmedMarker before its first
  // kernel failure, that failure is the dead-link panic, and it printed no
  // invariant violation, gtest failure ("[  FAILED  ]" or "file:line:
  // Failure"), TEST-FAILED or exit line.
  std::string CutFailureReason() const;

  // "" for a guest that hung as meant, as of the limit (the console before
  // the dump): it did not restart or run out of memory, and showed no kernel
  // failure or dcfs invariant violation (run-qemu.sh's DCFS_EXPECT_HANG rule,
  // HungAsExpected); with `require_run` (a unit guest hung on purpose), also
  // gtest's "[ RUN      ]" line. A shell test prints none, so it asks
  // without. Else why not.
  std::string HangFailureReason(bool require_run) const;

 private:
  // FailureReason's first checks, which a cut boot shares: a restart, out
  // of memory.
  std::string StartFailureReason() const;
  // The part of Feed that only CutFailureReason reads.
  void FeedCutLine(std::string_view line);
  // The part of Feed that only BoundFailureReason reads.
  void FeedBoundLine(std::string_view line);
  // The part of Feed that only HangFailureReason reads.
  void FeedRunLine(std::string_view line);
  // The part of Feed that only Skips reads.
  void FeedSkipLine(std::string_view line);
  // The part of Feed that only Deadlock reads.
  void FeedDeadlockLine(std::string_view line);
  // The part of Feed that only the COST check reads.
  void FeedCostLine(std::string_view line);
  // The part of Feed that only LostProfile reads.
  void FeedCoverageLine(std::string_view line);

  // "" when no bound line contradicts what was declared (ExpectBound), else
  // why.
  std::string BoundFailureReason() const;

  UmlMode mode_;
  std::string bound_pattern_, first_bound_;
  bool bound_matched_ = false;
  std::string last_exit_, first_failure_, oom_, invariant_, lost_profile_;
  // The line UML prints when it adds the host's randomized brk gap to the
  // guest's memory (arch/um/kernel/um_arch.c, linux_main, before
  // third_party/linux/0003-um-no-exec-shield-gap.patch), which makes the
  // guest's memory differ from boot to boot.
  std::string memory_gap_;
  std::string first_gtest_failure_;
  bool armed_ = false;
  std::vector<DeadlockedTask> deadlock_;
  bool in_deadlock_ = false;
  std::vector<std::string> time_log_;
  SkipReport skips_;
  bool saw_run_ = false;
  bool saw_passed_ = false;
  bool saw_failed_ = false;
  int boots_ = 0;
  bool saw_mem_ = false;
  // Whether the last COST line has no disk counts (" reads=?").
  bool cost_no_disk_counts_ = false;
  std::string cost_daemon_;
  bool initramfs_failed_ = false;
};

}  // namespace dcfs

#endif  // TEST_QEMU_UML_VERDICT_H_
