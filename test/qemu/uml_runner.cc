// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs a qemu_cc_test's guest under a User-Mode Linux kernel and decides its
// verdict as test/qemu/scripts/run-qemu.sh --unit does (uml_verdict.h).
//   uml_runner [options] KERNEL INITRAMFS [DISK-SPEC...]
// DISK-SPEC and --mke2fs, --mke2fs-conf, --mkfs-xfs, --mkfs-btrfs, --mem are
// run-qemu.sh's (vdb is made as ubdb). --guest-init is guest/init (run as
// /init.qemu), --guest-wrapper uml_guest (/init and /bin/reboot); --label,
// --needs, --provides[-ext] refuse a test whose needs uml_provides.txt lacks.
// --time-travel adds `time-travel`; --time-travel=ext with --time-travel-host
// runs the disk on the host program (uml_time_travel_host.h), --boots N boots
// N times and compares TT-LOG lines. --limit, --expect-hang: uml_mconsole.h.
#include <fcntl.h>
#include <linux/prctl.h>
#include <poll.h>
// include-cleaner attributes CLOCK_MONOTONIC to this header,
// not <ctime>.
#include <bits/time.h>
// SIGKILL and kill: misc-include-cleaner attributes them to this C header
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __x86_64__
#include <cpuid.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/proc_file.h"
#include "dcfs/span_of.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "test/qemu/cov_collect.h"
#include "test/qemu/cpio_newc.h"
#include "test/qemu/cut_boot.h"
#include "test/qemu/gtest_filter_word.h"
#include "test/qemu/null_terminated_span.h"
#include "test/qemu/request_schedule.h"
#include "test/qemu/skip_check.h"
#include "test/qemu/sysrq_dump.h"
#include "test/qemu/uml_console.h"
#include "test/qemu/uml_host_procs.h"
#include "test/qemu/uml_images.h"
#include "test/qemu/uml_mconsole.h"
#include "test/qemu/uml_start.h"
#include "test/qemu/uml_verdict.h"

namespace {

// Nanoseconds in a second, for timespec arithmetic (time(7)).
constexpr double kNanosPerSecond = 1e9;

using dcfs::UmlDisk;
using dcfs::UmlVerdict;

// The exit status of a child that could not exec the program (POSIX sh,
// "Exit Status for Commands": 127 is "command not found", and 126 "found but
// could not be invoked"): 127 when execv returned, 126 when its standard
// streams could not be set up.
constexpr int kExecFailed = 127;
constexpr int kStreamSetupFailed = 126;

// The mode of a directory the runner makes and of the executables it puts in
// the initramfs: all rights to the owner, read and execute to everyone else
// (what 0755 spells; chmod(2)).
constexpr mode_t kOwnerRwxOthersRxMode =
    S_IRWXU | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH;
// The mode of a file the runner makes: read and write to the owner, read to
// everyone else (what 0644 spells).
constexpr mode_t kImageMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;

// A cpio archive's entries start 4-byte aligned in the initramfs: the kernel
// (init/initramfs.c, unpack_to_rootfs) reads a cpio archive after a
// compressed one only where it starts aligned, and skips the zeros between.
constexpr std::size_t kCpioAlignment = 4;

// The environment a program runs in, one "NAME=value" string for each
// variable. main copies it from its envp and passes it down, so no function
// reads or changes the process-wide environment (getenv and setenv are not
// thread safe).
using Environment = dcfs::UmlEnvironment;

std::optional<std::string> Lookup(const Environment &environment,
                                  std::string_view name) {
  std::string prefix = absl::StrCat(name, "=");
  for (const std::string &entry : environment) {
    if (entry.starts_with(prefix)) return entry.substr(prefix.size());
  }
  return std::nullopt;
}

std::string ErrnoText(int code) {
  return std::error_code(code, std::generic_category()).message();
}

struct Options {
  // DCFS_EXPECT_DEADLOCK: the test deadlocks on purpose (guest/deadlock.h).
  bool expect_deadlock = false;
  std::string mke2fs, mke2fs_conf, mkfs_xfs, mkfs_btrfs;
  // A comma-joined list of words (xfs_mkfs_options.bzl), which the guest gets
  // as dcfs_xfs_mkfs= of its command line.
  std::string mkfs_xfs_options;
  std::string mem = "192";
  std::string guest_init, guest_wrapper;
  std::string label, needs_file, provides_file;
  // uml_ext_provides.txt: what only a time-travel=ext guest provides.
  std::string provides_ext_file;
  std::string kernel, initramfs, e2e_script, rootfs, append;
  // GuestFilterWord of TESTBRIDGE_TEST_ONLY (`bazel test --test_filter`).
  std::string filter_word;
  // --limit: the guest's limit in seconds, "" for Bazel's (SetLimit).
  std::string limit_text;
  // The limit, and when it passes (a reading of CLOCK_MONOTONIC as a
  // duration).
  absl::Duration limit;
  absl::Duration limit_at = absl::InfiniteDuration();
  // When a guest still progressing ends with its log (BazelEndSeconds).
  absl::Duration bazel_end_at = absl::InfiniteDuration();
  // --progress-slice-ms: the wait before the first look at a guest past its
  // limit, "" for the default (UmlLimitWatch::slice).
  std::string progress_slice_ms;
  // How long a guest past its limit is read for its dump (DumpReadSeconds).
  absl::Duration dump_wait = absl::ZeroDuration();
  std::optional<absl::Duration> progress_slice;
  // --expect-hang: the guest hangs on purpose (a hang as meant passes).
  bool expect_hang = false;
  // --expect-dump PATTERN: with --expect-hang, a line the dump must have.
  std::string expect_dump;
  // --expect-bound PATTERN: the guest spins on purpose and the kernel's bound
  // fires (UmlVerdict::ExpectBound).
  std::string expect_bound;
  std::string scripts;
  bool time_travel = false;
  // --time-travel=ext: the kernel's `time-travel=ext:` with the disk behind
  // a vhost-user device served by `time_travel_host` (uml_time_travel_host).
  bool time_travel_ext = false;
  std::string time_travel_host;
  // --schedule: the `order N before M` rules of the host's disk request
  // completions (RequestSchedule::Parse); empty for none.
  std::string schedule;
  // --time-travel-request-log 1: the host prints a TT-REQ line per request;
  // empty for none.
  std::string time_travel_request_log;
  // --expect FILE --build NAME: the file of expected numbers (rows of
  // "<build> | <step> | <metric> | <value>") and this configuration's name in
  // it; boot 1's measurements must be the rows of NAME (UmlExpectationProblem).
  std::string expect_file;
  std::string build;
  // How many times the guest is booted (--boots): the TT-LOG lines of every
  // boot must be the same bytes, and with --time-travel-request-log so must
  // the host's request lines (CompareRequests).
  std::string boots = "1";
  int boot_count = 1;
  // --expected-skips=A,B, as run-qemu.sh's: the checks the guest may skip
  // ("?A" may also not), none if absent (UmlSkipsProblem).
  std::string expected_skips;
  // --seed: the kernel's dcfs_seed= (hexadecimal), which makes the guest's
  // randomness a function of it. --unseeded: the guest takes the host's, and
  // its boots must then differ (uml_seed = None).
  std::string seed;
  bool unseeded = false;
  std::vector<std::string> disk_specs;
  // Coverage (run-qemu.sh's --cov-* flags, test/qemu/coverage.bzl): the
  // collector (cov_collect.h), the script and LLVM tools it is given and the
  // instrumented binaries. They count only under `bazel coverage`, which sets
  // COVERAGE_DIR; `coverage_name` is the run's name in it (TEST_TARGET).
  std::string cov_collect, cov_script, cov_profdata, cov_llvm_cov;
  std::vector<std::string> cov_objects;
  std::string coverage_dir, coverage_name;
};

// Whether this run collects the guest's coverage: run-qemu.sh's condition.
bool CoverageOn(const Options &options) {
  return !options.coverage_dir.empty() && !options.cov_objects.empty() &&
         !options.cov_profdata.empty() && !options.cov_llvm_cov.empty() &&
         !options.cov_script.empty() && !options.cov_collect.empty();
}

// The sockets of the time-travel host, in each boot's directory (the host and
// the kernel both run in it, so the names are relative: a Unix socket's path
// holds under 108 bytes, and the test's directory can be longer).
constexpr char kTimeTravelSocket[] = "tt.sock";

// The host's standard error in a boot's directory when the boots' request
// lines are compared: the runner reads it after the host exits.
constexpr char kRequestLogName[] = "requests.log";
static_assert(sizeof kTimeTravelSocket < sizeof(sockaddr_un::sun_path));

// The socket of the `index`th disk of a time-travel=ext guest (0 is vda).
std::string VhostUserSocket(std::size_t index) {
  return absl::StrCat("vu", index, ".sock");
}

// How many disks the time-travel=ext guest of `options` has: its disks and
// the rootfs image after them, or the one raw vda that a test with neither
// gets (CheckExtDisks).
std::size_t ExtTestDiskCount(const Options &options) {
  return std::max<std::size_t>(
      options.disk_specs.size() + (options.rootfs.empty() ? 0 : 1), 1);
}

// The same and the coverage disk after them, which the host program serves
// like the others (kUmlExtMaxDisks counts the test's disks alone).
std::size_t ExtDiskCount(const Options &options) {
  return ExtTestDiskCount(options) + (CoverageOn(options) ? 1 : 0);
}

// The sockets of those disks, in the order of vda, vdb, ...
std::vector<std::string> VhostUserSockets(const Options &options) {
  std::vector<std::string> sockets;
  sockets.reserve(ExtDiskCount(options));
  for (std::size_t index = 0; index < ExtDiskCount(options); ++index) {
    sockets.push_back(VhostUserSocket(index));
  }
  return sockets;
}
// What the guest's GET_TOD answers: 2023-11-14, a date no run depends on.
constexpr std::uint64_t kEpochNs = 1'700'000'000'000'000'000;

bool Fail(const std::string &message) {
  static_cast<void>(std::fprintf(stderr, "uml_runner: %s\n", message.c_str()));
  return false;
}

bool ReadFile(const std::string &path, std::string *contents) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) return Fail(absl::StrCat("cannot read ", path));
  contents->assign(std::istreambuf_iterator<char>(stream),
                   std::istreambuf_iterator<char>());
  return true;
}

// The option that takes a value and is named `argument`, or its value's place
// in `options`; nullptr for any other argument.
std::string *OptionValue(Options *options, const std::string &argument) {
  std::pair<std::string_view, std::string *> table[] = {
      {"--mke2fs", &options->mke2fs},
      {"--mke2fs-conf", &options->mke2fs_conf},
      {"--mkfs-xfs", &options->mkfs_xfs},
      {"--mkfs-xfs-options", &options->mkfs_xfs_options},
      {"--mkfs-btrfs", &options->mkfs_btrfs},
      {"--mem", &options->mem},
      {"--limit", &options->limit_text},
      {"--progress-slice-ms", &options->progress_slice_ms},
      {"--expect-dump", &options->expect_dump},
      {"--expect-bound", &options->expect_bound},
      {"--guest-init", &options->guest_init},
      {"--guest-wrapper", &options->guest_wrapper},
      {"--label", &options->label},
      {"--e2e", &options->e2e_script},
      {"--rootfs", &options->rootfs},
      {"--append", &options->append},
      {"--time-travel-host", &options->time_travel_host},
      {"--schedule", &options->schedule},
      {"--time-travel-request-log", &options->time_travel_request_log},
      {"--expect", &options->expect_file},
      {"--build", &options->build},
      {"--boots", &options->boots},
      {"--seed", &options->seed},
      {"--scripts", &options->scripts},
      {"--cov-collect", &options->cov_collect},
      {"--cov-script", &options->cov_script},
      {"--cov-llvm-profdata", &options->cov_profdata},
      {"--cov-llvm-cov", &options->cov_llvm_cov},
      {"--needs", &options->needs_file},
      {"--provides", &options->provides_file},
      {"--provides-ext", &options->provides_ext_file}};
  for (const auto &[name, place] : table) {
    if (argument == name) return place;
  }
  return nullptr;
}

// Reads --boots into `boot_count`; refuses time-travel=ext with no host.
bool CheckTimeTravelOptions(Options *options) {
  if (!absl::SimpleAtoi(options->boots, &options->boot_count) ||
      options->boot_count < 1) {
    return Fail(absl::StrCat("--boots '", options->boots, "' is not a count"));
  }
  if (options->time_travel_ext && options->time_travel_host.empty()) {
    return Fail("--time-travel=ext needs --time-travel-host");
  }
  std::string refusal = dcfs::UmlScheduleOptionsRefusal(
      options->time_travel_ext, options->schedule);
  if (!refusal.empty()) return Fail(refusal);
  refusal = dcfs::UmlRequestLogOptionRefusal(options->time_travel_ext,
                                             options->time_travel_request_log);
  if (!refusal.empty()) return Fail(refusal);
  refusal = dcfs::UmlExpectOptionsRefusal(
      options->expect_file, options->build,
      !options->time_travel_request_log.empty(), options->boot_count);
  if (!refusal.empty()) return Fail(refusal);
  refusal = dcfs::UmlSeedOptionsRefusal(options->time_travel_ext, options->seed,
                                        options->unseeded, options->boot_count);
  if (!refusal.empty()) return Fail(refusal);
  return true;
}

// Takes the argument at `*index` when it is a switch or repeated option:
// --time-travel, --time-travel=ext, --unseeded, and --cov-object with its
// value (`*index` then moves to the value). False for any other argument.
bool TakeSwitch(Options *options, const std::vector<std::string> &arguments,
                std::size_t *index) {
  const std::string &argument = arguments[*index];
  if (argument == "--time-travel") {
    options->time_travel = true;
  } else if (argument == "--unseeded") {
    options->unseeded = true;
  } else if (argument == "--expect-hang") {
    options->expect_hang = true;
  } else if (argument == "--time-travel=ext") {
    options->time_travel = true;
    options->time_travel_ext = true;
  } else if (argument == "--cov-object" && *index + 1 < arguments.size()) {
    options->cov_objects.push_back(arguments[++*index]);
  } else {
    return false;
  }
  return true;
}

bool ParseArguments(const std::vector<std::string> &arguments,
                    Options *options) {
  std::vector<std::string> positional;
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    const std::string &argument = arguments[index];
    if (TakeSwitch(options, arguments, &index)) continue;
    std::string_view flag = argument;
    if (absl::ConsumePrefix(&flag, "--expected-skips=")) {
      options->expected_skips = std::string(flag);
      continue;
    }
    std::string *value = OptionValue(options, argument);
    if (value == nullptr) {
      positional.push_back(argument);
    } else if (index + 1 < arguments.size()) {
      *value = arguments[++index];
    } else {
      return Fail(absl::StrCat(argument, " takes a value"));
    }
  }
  if (positional.size() < 2) {
    return Fail("want KERNEL INITRAMFS [DISK-SPEC...]");
  }
  options->kernel = positional[0];
  options->initramfs = positional[1];
  options->disk_specs.assign(positional.begin() + 2, positional.end());
  std::string missing =
      dcfs::UmlMissingOption({{"--mke2fs", options->mke2fs},
                              {"--mke2fs-conf", options->mke2fs_conf},
                              {"--mkfs-xfs", options->mkfs_xfs},
                              {"--mkfs-btrfs", options->mkfs_btrfs},
                              {"--guest-init", options->guest_init},
                              {"--guest-wrapper", options->guest_wrapper},
                              {"--label", options->label},
                              {"--needs", options->needs_file},
                              {"--provides", options->provides_file}});
  if (!missing.empty()) return Fail(missing);
  std::string refusal = dcfs::ShellOptionsRefusal(!options->e2e_script.empty(),
                                                  !options->rootfs.empty(),
                                                  !options->append.empty());
  if (!refusal.empty()) return Fail(refusal);
  return CheckTimeTravelOptions(options);
}

// The bytes of FPU state the host's CPU saves for every feature the system
// enables (CPUID leaf 0xD, EBX), where the architecture says it.
std::optional<std::uint32_t> HostXsaveBytes() {
#ifdef __x86_64__
  constexpr unsigned int kXsaveLeaf = 0xd;
  unsigned int eax = 0;
  unsigned int ebx = 0;
  unsigned int ecx = 0;
  unsigned int edx = 0;
  if (__get_cpuid_count(kXsaveLeaf, 0, &eax, &ebx, &ecx, &edx) != 0) return ebx;
#endif
  return std::nullopt;
}

// The header line that names the host's CPU (HostCpuLine): a guest's memory
// follows the host's CPU in ways not all known, so a red run says which it ran
// on. A /proc/cpuinfo that cannot be read is no failure.
std::string HostCpuHeader() {
  absl::StatusOr<std::string> cpuinfo = dcfs::ReadProcFile("/proc/cpuinfo");
  return dcfs::HostCpuLine(cpuinfo.ok() ? *cpuinfo : "", HostXsaveBytes());
}

// Refuses a test with a need that UML does not provide (test_needs.txt says
// what a test needs; a test with no row needs nothing special).
bool CheckNeeds(const Options &options) {
  std::string needs;
  std::string provides;
  std::string provides_ext;
  if (options.time_travel_ext && options.provides_ext_file.empty()) {
    return Fail("--time-travel=ext needs --provides-ext");
  }
  if (!ReadFile(options.needs_file, &needs) ||
      !ReadFile(options.provides_file, &provides) ||
      (options.time_travel_ext &&
       !ReadFile(options.provides_ext_file, &provides_ext))) {
    return false;
  }
  std::string refusal = dcfs::NeedsRefusal(
      options.label, needs,
      dcfs::UmlProvidesText(provides, provides_ext, options.time_travel_ext));
  if (refusal.empty() && options.time_travel) {
    refusal = dcfs::TimeTravelRefusal(options.label, needs);
  }
  return refusal.empty() || Fail(refusal);
}

// What the UML child does, in the child: standard input is /dev/null, and
// standard output and error are the console pipe's write end; the working
// directory is `directory` (where the management console's and the
// time-travel sockets are, by relative names). Returns only when it could
// not exec, with the status to exit with.
int ExecUml(const std::vector<std::string> &args,
            const std::vector<std::string> &env,
            std::span<const int, 2> pipe_fds, pid_t parent,
            const std::string &directory) {
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  if (getppid() != parent) return 1;
  int null = open("/dev/null", O_RDONLY);
  if (null < 0 || dup2(null, 0) < 0 || dup2(pipe_fds[1], 1) < 0 ||
      dup2(pipe_fds[1], 2) < 0 || !dcfs::syscalls::chdir(directory).ok()) {
    return kStreamSetupFailed;
  }
  close(pipe_fds[0]);
  close(pipe_fds[1]);
  dcfs::syscalls::execve(args[0], args, env).IgnoreError();
  return kExecFailed;
}

// Runs UML in `environment` with the console on a pipe, copies it to standard
// output as it comes and feeds it to `verdict`. A guest that restarts itself
// (its /init ran twice) is killed. Returns UML's wait status, or -1. UML runs
// in `directory` (ExecUml), where its management console is; `watch` is the
// limit of the guest and the dump of it if it passes it (StreamUmlConsole).
int BootAndStream(const std::vector<std::string> &argv,
                  const Environment &environment, UmlVerdict *verdict,
                  dcfs::UmlLimitWatch *watch, const std::string &directory) {
  int pipe_fds[2];
  if (pipe(pipe_fds) != 0) return -1;
  // UML calls setsid(), so a child outliving a killed runner would run on:
  // it asks for SIGKILL when the runner dies (as uml_smoke_test.cc does).
  pid_t parent = getpid();
  pid_t pid = fork();
  if (pid == 0) _exit(ExecUml(argv, environment, pipe_fds, parent, directory));
  close(pipe_fds[1]);
  if (pid < 0) return -1;
  dcfs::BorrowedFd console(pipe_fds[0]);
  watch->kernel_pid = pid;
  StreamUmlConsole(console.get(), verdict, watch,
                   [pid] { dcfs::syscalls::kill(pid, SIGKILL).IgnoreError(); });
  close(pipe_fds[0]);
  int status = 0;
  return waitpid(pid, &status, 0) == pid ? status : -1;
}

// Whether the boots' request lines are compared: the host logs requests and
// there are several boots to compare.
bool CompareRequests(const Options &options) {
  return !options.time_travel_request_log.empty() && options.boot_count > 1;
}

// The host's request log of the boot in `directory`, as it would have been on
// our standard error: printed, and returned ("" when it cannot be read).
std::string EchoRequestLog(const std::string &directory) {
  std::string text;
  if (ReadFile(absl::StrCat(directory, "/", kRequestLogName), &text)) {
    absl::FPrintF(stderr, "%s", text);
  }
  return text;
}

// The time-travel host of one boot (uml_time_travel_host): its process, and
// the runner's end of the socket that is its standard input and output. The
// runner closes it when it is done with the guest, which the host sees as the
// end of its input.
struct TimeTravelHost {
  pid_t pid = -1;
  dcfs::FileDescriptor channel;
  // Its wait status, once ReportHost has reaped it.
  std::optional<int> reaped = std::nullopt;
};

// The file the host keeps its virtual time and message count in, in the boot's
// directory (UmlTimeTravelHostOptions::progress_file).
constexpr std::string_view kProgressFileName = "progress";

// Starts the time-travel host for the disks of `options` in `directory`,
// whose images are vda.img, vdb.img, ..., and waits for its line "READY": the
// sockets listen from then on, so the guest, started next, is never refused.
// Nullopt, having said why, when it ended first. `schedule` is the boot's
// (--schedule, or none for the boot after a cut); `boot` its number from 1.
// The host's standard error is `kRequestLogName` in `directory` when the
// request lines of the boots are compared (CompareRequests), else ours.
std::optional<TimeTravelHost> StartHost(const Options &options,
                                        const Environment &environment,
                                        const std::string &directory,
                                        const std::string &schedule, int boot) {
  std::vector<std::string> images;
  images.reserve(ExtDiskCount(options));
  for (std::size_t index = 0; index < ExtDiskCount(options); ++index) {
    images.push_back(
        absl::StrCat(directory, "/vd",
                     std::string(1, static_cast<char>('a' + index)), ".img"));
  }
  // The host starts in `directory`, so its path is made absolute here.
  std::string program = options.time_travel_host;
  if (!program.starts_with('/')) {
    absl::StatusOr<std::string> here = dcfs::syscalls::getcwd();
    if (!here.ok()) {
      Fail(absl::StrCat("getcwd: ", here.status().ToString()));
      return std::nullopt;
    }
    program = absl::StrCat(*here, "/", program);
  }
  // Every boot logs, the one after a cut too (its numbers start again at 0).
  std::vector<std::string> argv = dcfs::UmlTimeTravelHostArguments(
      {.program = program,
       .time_travel_socket = kTimeTravelSocket,
       .vhost_user_sockets = VhostUserSockets(options),
       .images = images,
       .epoch_ns = kEpochNs,
       .schedule = schedule,
       .request_log = !options.time_travel_request_log.empty(),
       .boot = boot,
       // The coverage disk is outside the schedule and the request log.
       .unscheduled_disks = CoverageOn(options) ? 1U : 0U,
       .progress_file = absl::StrCat(directory, "/", kProgressFileName)});
  // One socket is the host's standard input and output. Both ends are
  // close-on-exec, so that the kernel started later holds neither: the host
  // sees the end of its input when this runner closes its end.
  absl::StatusOr<std::pair<dcfs::FileDescriptor, dcfs::FileDescriptor>> ends =
      dcfs::syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!ends.ok()) {
    Fail(absl::StrCat("socketpair: ", ends.status().ToString()));
    return std::nullopt;
  }
  absl::StatusOr<pid_t> spawned = [&] {
    // The host's end of the socket, closed in this process once it is spawned
    // (the runner's end then sees the end of the host's output when it exits).
    dcfs::FileDescriptor host_end = std::move(ends->second);
    int number = dcfs::DescriptorNumbers(std::span(&host_end, 1)).front();
    std::vector<dcfs::syscalls::SpawnAction> actions = {
        dcfs::syscalls::SpawnAction::Chdir(directory),
        dcfs::syscalls::SpawnAction::Dup2(number, 0),
        dcfs::syscalls::SpawnAction::Dup2(number, 1)};
    if (CompareRequests(options)) {
      actions.push_back(dcfs::syscalls::SpawnAction::Open(
          2, absl::StrCat(directory, "/", kRequestLogName),
          O_WRONLY | O_CREAT | O_TRUNC, S_IRUSR | S_IWUSR));
    }
    return dcfs::syscalls::posix_spawn(program, actions, argv, environment);
  }();
  if (!spawned.ok()) {
    Fail(absl::StrCat("cannot start the time-travel host: ",
                      spawned.status().ToString()));
    return std::nullopt;
  }
  // The host writes READY and shuts down its writing side, so that the end of
  // its output is the signal, and an end with no READY means it died.
  absl::StatusOr<std::string> said = dcfs::ReadAll(ends->first);
  if (said.ok() && *said == "READY\n") {
    return TimeTravelHost{.pid = *spawned, .channel = std::move(ends->first)};
  }
  ends->first = dcfs::FileDescriptor();
  int status = 0;
  if (!dcfs::syscalls::waitpid(*spawned, &status, 0).ok()) status = -1;
  Fail(absl::StrCat("the time-travel host did not become ready (wait status ",
                    status, ")"));
  if (CompareRequests(options)) static_cast<void>(EchoRequestLog(directory));
  return std::nullopt;
}

// Closes the runner's end, so that the host stops waiting for a guest that has
// gone, and returns its wait status (-1 if it cannot be had).
int FinishHost(TimeTravelHost *host) {
  host->channel = dcfs::FileDescriptor();
  if (host->reaped.has_value()) return *host->reaped;
  int status = 0;
  absl::StatusOr<pid_t> reaped = dcfs::syscalls::waitpid(host->pid, &status, 0);
  return reaped.ok() && *reaped == host->pid ? status : -1;
}

// How long ReportHost waits for the host to answer SIGTERM.
constexpr int kHostReportWaitMs = 5000;

// Whether the process of `exited` (its pidfd) ended within `milliseconds`.
bool HostExitedWithin(const absl::StatusOr<dcfs::FileDescriptor> &exited,
                      int milliseconds) {
  return exited.ok() &&
         dcfs::syscalls::poll(*exited, POLLIN, milliseconds).value_or(0) != 0;
}

// At the limit of a hung guest, before it is killed (a kill resets the host's
// socket, and the state the host would report is lost): asks the host to stop
// with SIGTERM, which makes it write its report (its last messages, what the
// controller waits for, each disk's requests in flight; the host's standard
// error) and end, and waits for it to end, so that the report is in the output
// before what follows. The host sees SIGTERM only in its polls: one stuck
// outside them (a busy loop, a send to a full socket) never answers, so the
// wait is bounded, by the runner's wall time (an efficiency, not a verdict:
// the verdict was fixed at the limit), and then the host is killed.
void ReportHost(TimeTravelHost *host) {
  dcfs::UmlAnnounce("uml_runner: asking the time-travel host for its report\n");
  absl::StatusOr<dcfs::FileDescriptor> exited =
      dcfs::syscalls::pidfd_open(host->pid);
  dcfs::syscalls::kill(host->pid, SIGTERM).IgnoreError();
  if (!HostExitedWithin(exited, kHostReportWaitMs)) {
    dcfs::syscalls::kill(host->pid, SIGKILL).IgnoreError();
    dcfs::UmlAnnounce(
        "uml_runner: no host report: the time-travel host did not answer "
        "SIGTERM\n");
  }
  int status = 0;
  absl::StatusOr<pid_t> reaped = dcfs::syscalls::waitpid(host->pid, &status, 0);
  host->reaped = reaped.ok() && *reaped == host->pid ? status : -1;
}

// Has `watch` ask `host`, if there is one, for its report at the limit.
void ReportHostAtLimit(std::optional<TimeTravelHost> *host,
                       dcfs::UmlLimitWatch *watch) {
  if (host->has_value()) watch->report_host = [host] { ReportHost(&**host); };
}

// Pads `archive` with zeros to the alignment of the next archive.
void PadToAlignment(std::string *archive) {
  archive->append(
      (kCpioAlignment - (archive->size() % kCpioAlignment)) % kCpioAlignment,
      '\0');
}

// Makes the unformatted sparse image `image` of `bytes`; says why when it
// cannot.
bool MakeSizedImage(const std::string &image, std::size_t bytes) {
  absl::StatusOr<dcfs::FileDescriptor> file =
      dcfs::syscalls::open(image, O_WRONLY | O_CREAT | O_TRUNC, kImageMode);
  absl::Status sized =
      file.ok() ? dcfs::BackingFtruncate(*file, static_cast<off_t>(bytes))
                : file.status();
  if (!sized.ok()) {
    return Fail(absl::StrCat("cannot make ", image, ": ", sized.ToString()));
  }
  return true;
}

// For time-travel=ext: whether the host program can serve the test's `disks`
// (UmlExtDiskRefusal). With no disk it gets an unformatted /dev/vda in
// `work`, which no init mounts (a rootfs, copied after it, replaces it), or
// after a cut the one the cut left in `cut_images`. Says why when it cannot.
bool CheckExtDisks(const Options &options, const std::vector<UmlDisk> &disks,
                   const std::string &work, const std::string *cut_images) {
  std::string refusal = dcfs::UmlExtDiskRefusal(disks, !options.rootfs.empty());
  if (!refusal.empty()) return Fail(refusal);
  if (!disks.empty()) return true;
  std::string image = absl::StrCat(work, "/vda.img");
  if (cut_images != nullptr) {
    std::string error =
        dcfs::UmlCopySparseImage(absl::StrCat(*cut_images, "/vda.img"), image);
    return error.empty() || Fail(error);
  }
  return MakeSizedImage(image, dcfs::kUmlExtRawDiskBytes);
}

// The path of the image of the disk `letter` in `directory`.
std::string ImagePath(const std::string &directory, char letter) {
  return absl::StrCat(directory, "/vd", std::string(1, letter), ".img");
}

std::string ImagePath(const std::string &directory, const UmlDisk &disk) {
  return ImagePath(directory, disk.letter);
}

// Formats each disk of the test once, in `work`: the images every boot starts
// from (MakeDisks copies them), because two formats of one file system are
// not the same bytes (uml_images.h) and two boots of a seeded guest log the
// same only from the same disk. A time-travel=ext guest's ext4 disks are also
// pinned to the seed. True, or false having said why.
bool FormatDisks(const Options &options, const Environment &environment,
                 const std::string &work) {
  dcfs::UmlMkfsTools tools = {.mke2fs = options.mke2fs,
                              .mke2fs_conf = options.mke2fs_conf,
                              .mkfs_xfs = options.mkfs_xfs,
                              .mkfs_xfs_options = options.mkfs_xfs_options,
                              .mkfs_btrfs = options.mkfs_btrfs};
  for (const std::string &spec : options.disk_specs) {
    UmlDisk disk;
    std::string error;
    if (!dcfs::ParseUmlDisk(spec, &disk, &error)) return Fail(error);
    error = dcfs::UmlMakeImage(tools, environment, disk, ImagePath(work, disk),
                               options.time_travel_ext
                                   ? std::string_view(options.seed)
                                   : std::string_view());
    if (!error.empty()) return Fail(error);
  }
  return true;
}

// run-qemu.sh --rootfs: the image is the next disk after the test's `disks`,
// and dcfs_rootfs= names it for guest/init. A copy, in `directory`: UML writes
// its disks. Adds its ubd word to `ubds` and returns its letter ('\0' for no
// rootfs), or nullopt, having said why. After a cut (`cut_images`, the cut
// boot's directory) the copy is of the image the cut left.
std::optional<char> MakeRootfs(const Options &options,
                               const std::vector<UmlDisk> &disks,
                               const std::string &directory,
                               const std::string *cut_images,
                               std::vector<std::string> *ubds) {
  if (options.rootfs.empty()) return '\0';
  std::string error;
  std::optional<char> letter = dcfs::UmlRootfsLetter(disks, &error);
  if (!letter.has_value()) {
    Fail(error);
    return letter;
  }
  // A time-travel=ext guest's rootfs is the host program's image of its
  // letter, as the other disks are; otherwise a ubd file.
  std::string image = options.time_travel_ext
                          ? ImagePath(directory, *letter)
                          : absl::StrCat(directory, "/rootfs.img");
  // UmlCopyDiskImage says why in `error` whenever it fails.
  if (cut_images != nullptr) {
    error = dcfs::UmlCopySparseImage(ImagePath(*cut_images, *letter), image);
  } else {
    dcfs::UmlCopyDiskImage(options.rootfs, image, &error);
  }
  if (!error.empty()) {
    Fail(error);
    letter.reset();
    return letter;
  }
  std::optional<std::string> ubd =
      dcfs::UmlUbdWord(options.time_travel_ext, *letter, image);
  if (ubd.has_value()) ubds->push_back(*ubd);
  return letter;
}

// The letters of the disks a boot has besides the test's own: the rootfs
// image's and the coverage disk's, '\0' for none.
struct GuestDisks {
  char rootfs = '\0';
  char coverage = '\0';
};

// Gives the boot its disk images in `directory`: a copy of each image
// FormatDisks made in `work` (the images themselves when the boot runs in
// `work`; UML writes its disks), or, for the boot after a cut, of each image
// the cut left in `cut_images`; then the rootfs one if asked. Adds the
// kernel's ubd words for them to `ubds`, the test's `disks` to `disks` and
// returns the rootfs disk's letter ('\0' for none), or nullopt, having said
// why.
std::optional<char> MakeTestDisks(const Options &options,
                                  const std::string &work,
                                  const std::string &directory,
                                  const std::string *cut_images,
                                  std::vector<std::string> *ubds,
                                  std::vector<UmlDisk> *disks) {
  const std::string &source = cut_images != nullptr ? *cut_images : work;
  for (const std::string &spec : options.disk_specs) {
    UmlDisk disk;
    std::string error;
    if (!dcfs::ParseUmlDisk(spec, &disk, &error)) {
      Fail(error);
      return std::nullopt;
    }
    disks->push_back(disk);
    std::string image = ImagePath(directory, disk);
    if (directory != source) {
      error = dcfs::UmlCopySparseImage(ImagePath(source, disk), image);
      if (!error.empty()) {
        Fail(error);
        return std::nullopt;
      }
    }
    // A time-travel=ext guest has no ubd: each disk is the host program's
    // image, served over vhost-user (UmlUbdWord).
    std::optional<std::string> ubd =
        dcfs::UmlUbdWord(options.time_travel_ext, disk.letter, image);
    if (ubd.has_value()) ubds->push_back(*ubd);
  }
  if (options.time_travel_ext &&
      !CheckExtDisks(options, *disks, directory, cut_images)) {
    return std::nullopt;
  }
  return MakeRootfs(options, *disks, directory, cut_images, ubds);
}

// The coverage disk of a boot: an empty image after the test's `disks` and
// the rootfs (`rootfs_letter`), as under QEMU (an ext guest with no disk has
// the raw vda before it). The guest writes a tar of its profiles to it
// (guest/init, dump_profraw). Adds its ubd word to `ubds` and returns its
// letter, or nullopt, having said why.
std::optional<char> MakeCoverageDisk(const Options &options,
                                     const std::string &directory,
                                     const std::vector<UmlDisk> &disks,
                                     char rootfs_letter,
                                     std::vector<std::string> *ubds) {
  char highest = options.time_travel_ext
                     ? static_cast<char>('a' + ExtTestDiskCount(options) - 1)
                     : static_cast<char>('a' - 1);
  for (const UmlDisk &disk : disks) highest = std::max(highest, disk.letter);
  highest = std::max(highest, rootfs_letter);
  char letter = static_cast<char>(highest + 1);
  std::string image = ImagePath(directory, letter);
  if (!MakeSizedImage(image, dcfs::kCoverageDiskBytes)) return std::nullopt;
  std::optional<std::string> ubd =
      dcfs::UmlUbdWord(options.time_travel_ext, letter, image);
  if (ubd.has_value()) ubds->push_back(*ubd);
  return letter;
}

// All of a boot's disks (MakeTestDisks, then the coverage disk of a coverage
// run), or nullopt, having said why.
std::optional<GuestDisks> MakeDisks(const Options &options,
                                    const std::string &work,
                                    const std::string &directory,
                                    const std::string *cut_images,
                                    std::vector<std::string> *ubds) {
  std::vector<UmlDisk> disks;
  std::optional<char> rootfs =
      MakeTestDisks(options, work, directory, cut_images, ubds, &disks);
  if (!rootfs.has_value()) return std::nullopt;
  GuestDisks made = {.rootfs = *rootfs};
  if (!CoverageOn(options)) return made;
  std::optional<char> coverage =
      MakeCoverageDisk(options, directory, disks, *rootfs, ubds);
  if (!coverage.has_value()) return std::nullopt;
  made.coverage = *coverage;
  return made;
}

// The kernel's command line: its memory and console words (seccomp=on is a
// fatal error where the host cannot do it, where "auto" would fall back to
// ptrace; con0 is the console of the guest's init; con=null silences the
// others; rdinit runs the wrapper in the initramfs), then the words of the
// test and its disks. `noisy` is DCFS_NOISY. The boot after a cut also gets
// kUmlAfterCutWord, so that its guest test knows it.
std::vector<std::string> KernelCommand(const Options &options,
                                       const std::string &initrd, bool noisy,
                                       char rootfs_letter, bool after_cut,
                                       const std::vector<std::string> &ubds,
                                       char coverage_letter) {
  std::vector<std::string> command = {
      options.kernel, absl::StrCat("mem=", options.mem, "M"),
      "seccomp=on",   absl::StrCat("initrd=", initrd),
      "rdinit=/init", "con0=fd:0,fd:1",
      "con=null",     "loglevel=3",
      "panic=-1",     "dcfs_accel=uml"};
  // The management console's socket, for the dump of a hung guest.
  for (std::string &word : dcfs::UmlMconsoleWords()) {
    command.push_back(std::move(word));
  }
  std::vector<std::string> kernel_words = dcfs::UmlKernelWords(
      options.time_travel && !options.time_travel_ext, noisy);
  if (options.time_travel_ext) {
    // A schedule the host refuses fails the boot there, before the guest
    // runs; one with a cut makes this boot a cut boot.
    absl::StatusOr<dcfs::RequestSchedule> schedule =
        dcfs::RequestSchedule::Parse(options.schedule);
    bool cut_boot = !after_cut && schedule.ok() && schedule->cut().has_value();
    std::vector<std::string> ext =
        dcfs::UmlExtKernelWords(kTimeTravelSocket, VhostUserSockets(options),
                                options.seed, cut_boot, noisy);
    kernel_words.insert(kernel_words.end(), ext.begin(), ext.end());
    // A target with expected numbers has the guest log its clock and a hash
    // of its random bytes when it powers off (uml_start.h, UmlEndPinLines).
    if (!options.expect_file.empty()) {
      kernel_words.emplace_back(dcfs::kUmlEndPinsWord);
    }
  }
  std::vector<std::string> guest_words = dcfs::UmlGuestWords(
      options.e2e_script, rootfs_letter, options.append, options.filter_word);
  command.insert(command.end(), kernel_words.begin(), kernel_words.end());
  command.insert(command.end(), guest_words.begin(), guest_words.end());
  if (!options.mkfs_xfs_options.empty()) {
    command.push_back(absl::StrCat("dcfs_xfs_mkfs=", options.mkfs_xfs_options));
  }
  command.insert(command.end(), ubds.begin(), ubds.end());
  if (coverage_letter != '\0') {
    // guest/init's dump_profraw writes the profiles' tar here.
    command.push_back(
        absl::StrCat("dcfs_cov=/dev/vd", std::string(1, coverage_letter)));
  }
  if (after_cut) command.emplace_back(dcfs::kUmlAfterCutWord);
  return command;
}

// Writes the initramfs for UML to `initrd`: the QEMU initramfs, the archive
// of the test's guest scripts (--scripts, as run-qemu.sh appends it), then an
// archive that puts the wrapper over /init and /bin/reboot and the guest's
// own init beside them (a later entry replaces an earlier one; the kernel
// unpacks concatenated archives in turn).
bool WriteInitrd(const Options &options, const std::string &initrd) {
  std::string initramfs;
  std::string scripts;
  std::string wrapper;
  std::string guest_init;
  std::string overlay;
  if (!ReadFile(options.initramfs, &initramfs) ||
      (!options.scripts.empty() && !ReadFile(options.scripts, &scripts)) ||
      !ReadFile(options.guest_wrapper, &wrapper) ||
      !ReadFile(options.guest_init, &guest_init)) {
    return false;
  }
  constexpr mode_t kExecutableFile = S_IFREG | kOwnerRwxOthersRxMode;
  dcfs::CpioAddEntry(&overlay, "init", kExecutableFile, wrapper);
  dcfs::CpioAddEntry(&overlay, "init.qemu", kExecutableFile, guest_init);
  dcfs::CpioAddEntry(&overlay, "bin/reboot", kExecutableFile, wrapper);
  dcfs::CpioAddTrailer(&overlay);
  std::ofstream out(initrd, std::ios::binary);
  PadToAlignment(&initramfs);
  PadToAlignment(&scripts);
  out << initramfs << scripts << overlay;
  if (!out) return Fail(absl::StrCat("cannot write ", initrd));
  return true;
}

// The line that says how long the guest ran, "unknown" when a clock read
// failed.
void PrintGuestWall(const absl::StatusOr<timespec> &start,
                    const absl::StatusOr<timespec> &end, int status) {
  if (!start.ok() || !end.ok()) {
    std::printf("\numl_runner: guest wall unknown, wait status %d\n", status);
    return;
  }
  double seconds =
      static_cast<double>(end->tv_sec - start->tv_sec) +
      (static_cast<double>(end->tv_nsec - start->tv_nsec) / kNanosPerSecond);
  std::printf("\numl_runner: guest wall %.1f s, wait status %d\n", seconds,
              status);
}

// With several boots, says how much of the guest limit has gone when boot
// `boot` starts at `start`. The limit counts from the runner's start and is
// shared by the disks' formatting and every boot, so a boot killed at the limit
// after a few seconds of its own wall (guest wall) is a slow earlier part, and
// this line says which.
void AnnounceBootStart(const Options &options, int boot,
                       const absl::StatusOr<timespec> &start) {
  if (options.boot_count < 2 || !start.ok()) return;
  absl::Duration spent =
      options.limit - (options.limit_at - absl::DurationFromTimespec(*start));
  dcfs::UmlAnnounce(absl::StrFormat(
      "uml_runner: boot %d of %d starts %.1f s into the guest limit of %.0f s "
      "(shared by all the boots)\n",
      boot, options.boot_count, absl::ToDoubleSeconds(spent),
      absl::ToDoubleSeconds(options.limit)));
}

// After a boot with a coverage disk (letter `coverage_letter`, in
// `directory`): the profiles the guest wrote there become the boot's lcov file
// in COVERAGE_DIR (cov_collect, as run-qemu.sh runs it). "" when they did,
// else why the boot fails: less coverage than ran must not pass.
std::string CollectCoverage(const Options &options,
                            const std::string &directory, char coverage_letter,
                            int boot, const UmlVerdict &verdict) {
  if (!verdict.LostProfile().empty()) {
    return absl::StrCat(options.coverage_name,
                        " lost a coverage profile: ", verdict.LostProfile());
  }
  std::vector<std::string> argv = {
      options.cov_collect,
      "--disk",
      ImagePath(directory, coverage_letter),
      "--script",
      options.cov_script,
      "--llvm-profdata",
      options.cov_profdata,
      "--llvm-cov",
      options.cov_llvm_cov,
      "--coverage-dir",
      options.coverage_dir,
      "--name",
      absl::StrCat("uml-", options.coverage_name,
                   options.boot_count > 1 ? absl::StrCat("-boot", boot) : "")};
  argv.insert(argv.end(), options.cov_objects.begin(),
              options.cov_objects.end());
  absl::StatusOr<dcfs::ProgramRun> ran =
      dcfs::RunProgram(options.cov_collect, argv, dcfs::Capture::kOutput);
  if (!ran.ok()) return absl::StrCat("cov_collect: ", ran.status().ToString());
  absl::FPrintF(stdout, "%s", ran->output);
  if (ran->wait_status != 0) {
    return absl::StrCat(
        "the profiles could not be turned into lcov (cov_collect wait status ",
        ran->wait_status, "); the test fails rather than report less coverage");
  }
  return "";
}

// `reason`, a boot's failure reason, or when it passed and the boot has a
// coverage disk (letter `coverage_letter`) the failure of CollectCoverage. A
// boot that failed has its coverage collected too, as run-qemu.sh does.
std::string WithCoverage(const Options &options, const std::string &directory,
                         char coverage_letter, int boot,
                         const UmlVerdict &verdict, std::string reason) {
  if (coverage_letter == '\0') return reason;
  std::string problem =
      CollectCoverage(options, directory, coverage_letter, boot, verdict);
  return reason.empty() ? problem : reason;
}

// Why a boot failed, "" for a pass: a guest that ended is judged as ever
// (UmlEndedReason), one still running at its limit is a hang (UmlHangReason).
std::string BootFailureReason(const Options &options, const UmlVerdict &verdict,
                              const dcfs::UmlLimitWatch &watch, int status,
                              std::optional<int> host_status) {
  if (watch.at_bazel_limit) {
    return dcfs::UmlBazelLimitReason(
        verdict, watch.send_error, watch.dump.Problem(),
        absl::ToInt64Seconds(options.limit), watch.starved_ns);
  }
  if (!watch.expired) {
    return dcfs::UmlEndedReason(
        options.expect_hang,
        dcfs::UmlBootFailureReason(verdict, status, host_status));
  }
  return dcfs::UmlHangReason(verdict, options.expect_hang, watch.send_error,
                             watch.dump.Problem(),
                             absl::ToInt64Seconds(options.limit));
}

// Has `watch` look at a guest past its limit before calling it hung
// (UmlLimitWatch::sample): at the host's progress file when there is a host,
// and the CPU of the kernel's processes.
void LookForProgress(const Options &options, bool has_host,
                     const std::string &directory, dcfs::UmlLimitWatch *watch) {
  if (options.progress_slice.has_value()) {
    watch->slice = *options.progress_slice;
    watch->max_slice = std::max(watch->max_slice, watch->slice);
  }
  std::string progress_file =
      has_host ? absl::StrCat(directory, "/", kProgressFileName) : "";
  watch->sample = [watch, progress_file] {
    return dcfs::ReadUmlProgress(progress_file, watch->kernel_pid);
  };
}

// One boot of the guest in `directory` (made here; `work` holds the formatted
// images): its disks and initramfs, then the host (time-travel=ext), then the
// kernel. `boot` is its number from 1. Nullopt, having said why, when it
// could not be set up; otherwise the failure reason, "" for a pass, with the
// guest's TT-LOG lines in `time_log`, the host's request lines in `requests`
// (when CompareRequests), the COST-DAEMON line in `cost_daemon` and whether
// the host cut the power in `cut`. `cut_images`: the directory of the cut
// boot this one follows, whose images it starts from; null for the images
// in `work`.
std::optional<std::string> RunBoot(
    const Options &options, const Environment &environment, bool noisy,
    const std::string &work, const std::string &directory, int boot,
    const std::string *cut_images, std::vector<std::string> *time_log,
    std::vector<std::string> *requests, std::string *cost_daemon, bool *cut,
    dcfs::SkipReport *skips) {
  absl::Status made = dcfs::syscalls::mkdir(directory, kOwnerRwxOthersRxMode);
  if (!made.ok() && !absl::IsAlreadyExists(made)) {
    Fail(absl::StrCat("cannot make ", directory, ": ", made.ToString()));
    return std::nullopt;
  }
  std::vector<std::string> ubds;
  std::optional<GuestDisks> guest_disks =
      MakeDisks(options, work, directory, cut_images, &ubds);
  if (!guest_disks.has_value()) return std::nullopt;
  std::string initrd = absl::StrCat(directory, "/initrd.cpio.gz");
  if (!WriteInitrd(options, initrd)) return std::nullopt;

  std::vector<std::string> command =
      KernelCommand(options, initrd, noisy, guest_disks->rootfs,
                    cut_images != nullptr, ubds, guest_disks->coverage);
  std::error_code error;
  std::filesystem::path absolute =
      std::filesystem::canonical(command[0], error);
  if (error) {
    Fail("cannot find the kernel");
    return std::nullopt;
  }
  command[0] = absolute.string();

  std::optional<TimeTravelHost> host;
  if (options.time_travel_ext) {
    host = StartHost(options, environment, directory,
                     cut_images != nullptr ? "" : options.schedule, boot);
    if (!host.has_value()) return std::nullopt;
  }
  absl::StatusOr<timespec> start =
      dcfs::syscalls::clock_gettime(CLOCK_MONOTONIC);
  AnnounceBootStart(options, boot, start);
  UmlVerdict verdict(options.e2e_script.empty() ? dcfs::UmlMode::kUnit
                                                : dcfs::UmlMode::kShell);
  verdict.ExpectBound(options.expect_bound);
  dcfs::UmlLimitWatch watch = {.directory = directory,
                               .limit_at = options.limit_at,
                               .dump_wait = options.dump_wait,
                               .bazel_end_at = options.bazel_end_at,
                               .expected = options.expect_hang};
  watch.dump.Expect(options.expect_dump);
  ReportHostAtLimit(&host, &watch);
  LookForProgress(options, host.has_value(), directory, &watch);
  int status = BootAndStream(command, environment, &verdict, &watch, directory);
  PrintGuestWall(start, dcfs::syscalls::clock_gettime(CLOCK_MONOTONIC), status);
  *time_log = verdict.TimeLog();
  *cost_daemon = verdict.CostDaemon();
  skips->insert(skips->end(), verdict.Skips().begin(), verdict.Skips().end());
  std::optional<int> host_status;
  if (host.has_value()) {
    host_status = FinishHost(&*host);
    std::printf("uml_runner: time-travel host wait status %d\n", *host_status);
    if (CompareRequests(options)) {
      // The host's log, as it would have been on our standard error.
      std::string text = EchoRequestLog(directory);
      *requests = dcfs::UmlRequestLines(text);
    }
  }
  // A host that cut the power as scheduled left the images of `directory` as
  // the cut kept them, for the next boot.
  *cut = dcfs::UmlHostCut(host_status);
  std::string reason =
      BootFailureReason(options, verdict, watch, status, host_status);
  // A guest killed at its limit has no coverage worth collecting, and the
  // collection could outlast the margin the verdict has before Bazel's limit.
  if (watch.expired) return reason;
  return WithCoverage(options, directory, guest_disks->coverage, boot, verdict,
                      reason);
}

// What fails a run of boots that each passed (`cuts` and `time_logs` per
// boot), or "": a cut no boot checked, and the TT-LOG comparison, which a
// run with a cut skips (a cut boot logs less than the boot after it).
std::string BootsProblem(
    const Options &options, const std::vector<bool> &cuts,
    const std::vector<std::vector<std::string>> &logs,
    const std::vector<std::vector<std::string>> &requests) {
  if (std::string unchecked = dcfs::UmlCutBootsProblem(cuts);
      !unchecked.empty() || absl::c_linear_search(cuts, true)) {
    return unchecked;
  }
  if (options.unseeded) {
    std::string problem = dcfs::UmlUnseededBootsProblem(logs);
    return problem.empty() ? "" : absl::StrCat("unseeded boots: ", problem);
  }
  if (options.boot_count == 1) return "";
  return dcfs::UmlBootsDifference(requests, logs, CompareRequests(options));
}

// "" when no --expect was given or boot 1's numbers (every boot's, once the
// boots agree) are the file's rows of the build, else why not.
std::string ExpectationProblem(
    const Options &options, const std::vector<std::vector<std::string>> &logs,
    const std::vector<std::vector<std::string>> &requests,
    const std::vector<std::string> &cost_daemons, bool noisy) {
  if (options.expect_file.empty()) return "";
  std::string expected;
  if (!ReadFile(options.expect_file, &expected)) {
    return absl::StrCat("cannot read ", options.expect_file);
  }
  if (noisy) {
    std::printf("uml_runner: %s\n", dcfs::UmlRowsNotJudgedNote(true).c_str());
  }
  return dcfs::UmlExpectationProblem(
      options.expect_file, expected, options.build,
      dcfs::UmlMeasurements(logs.front(), requests.front(),
                            cost_daemons.front()),
      noisy);
}

// What fails a run whose boots each passed: skipped checks that are not the
// target's expected_skips (over all the boots), else BootsProblem, else the
// expectation file's difference. A may-pass
// name that did not skip is said.
std::string RunProblem(const Options &options, bool noisy,
                       const dcfs::SkipReport &skips,
                       const std::vector<bool> &cuts,
                       const std::vector<std::vector<std::string>> &logs,
                       const std::vector<std::vector<std::string>> &requests,
                       const std::vector<std::string> &cost_daemons) {
  std::vector<std::string> notes;
  std::string problem =
      dcfs::UmlSkipsProblem(options.expected_skips, skips, &notes);
  absl::c_for_each(notes, [](const std::string &note) {
    std::printf("uml_runner: %s\n", note.c_str());
  });
  if (problem.empty()) problem = BootsProblem(options, cuts, logs, requests);
  if (problem.empty()) {
    problem = ExpectationProblem(options, logs, requests, cost_daemons, noisy);
  }
  return problem;
}

// The end of a run whose boot failed with `reason`: the verdict, and the exit
// status. The deadlock the test meant (DCFS_EXPECT_DEADLOCK) is no failure: the
// guest found it, as run-qemu.sh's verdict does, and the run passes.
int EndOfFailedBoot(const Options &options, const std::string &reason) {
  if (options.expect_deadlock && absl::StartsWith(reason, "deadlock: ")) {
    std::printf(
        "uml_runner: the deadlock was expected: the test passes "
        "(DCFS_EXPECT_DEADLOCK)\n== RESULT: PASS ==\n");
    return 0;
  }
  std::printf("== RESULT: FAIL (%s) ==\n", reason.c_str());
  return 1;
}

// Boots the guest `options.boot_count` times and prints the verdict; the
// process's exit status. One boot runs in `work`; several each in a directory
// of their own under it, so that no boot sees another's disk or sockets. The
// boots must agree on the guest's TT-LOG lines. The disks are formatted once,
// and each boot starts from a copy; a boot after one the host cut starts from
// the cut's images instead, and the boots are not compared (row F1540 b2).
int RunBoots(const Options &options, const Environment &environment, bool noisy,
             const std::string &work) {
  if (!FormatDisks(options, environment, work)) return 2;
  std::vector<std::vector<std::string>> time_logs;
  std::vector<std::vector<std::string>> requests;
  std::vector<std::string> cost_daemons;  // each boot's COST-DAEMON line
  std::vector<bool> cuts;
  dcfs::SkipReport skips;  // over all the boots
  std::string cut_directory;
  for (int boot = 1; boot <= options.boot_count; ++boot) {
    std::string directory =
        options.boot_count == 1 ? work : absl::StrCat(work, "/boot", boot);
    time_logs.emplace_back();
    requests.emplace_back();
    cost_daemons.emplace_back();
    bool cut = false;
    std::optional<std::string> reason =
        RunBoot(options, environment, noisy, work, directory, boot,
                cuts.empty() || !cuts.back() ? nullptr : &cut_directory,
                &time_logs.back(), &requests.back(), &cost_daemons.back(), &cut,
                &skips);
    if (!reason.has_value()) return 2;
    if (!reason->empty()) return EndOfFailedBoot(options, *reason);
    cuts.push_back(cut);
    cut_directory = directory;
  }
  std::string problem = RunProblem(options, noisy, skips, cuts, time_logs,
                                   requests, cost_daemons);
  if (!problem.empty()) {
    // A problem of several lines (UmlExpectationProblem's rows to paste) keeps
    // them whole, each on a line of its own after the verdict.
    std::size_t newline = problem.find('\n');
    std::printf("== RESULT: FAIL (%s) ==\n",
                problem.substr(0, newline).c_str());
    if (newline != std::string::npos) {
      std::printf("%s\n", problem.substr(newline + 1).c_str());
    }
    return 1;
  }
  std::printf("== RESULT: PASS ==\n");
  return 0;
}

// Sets the guest's limit and when it passes (CLOCK_MONOTONIC now, plus the
// limit), or says why it cannot.
bool SetLimit(Options *options, std::string_view test_timeout) {
  std::int64_t seconds = 0;
  std::string refusal = dcfs::UmlLimitRefusal(
      options->limit_text, dcfs::GuestLimitSeconds(test_timeout), &seconds);
  if (!refusal.empty()) return Fail(refusal);
  options->limit = absl::Seconds(seconds);
  options->dump_wait = absl::Seconds(dcfs::DumpReadSeconds(test_timeout));
  if (!options->progress_slice_ms.empty()) {
    std::int64_t milliseconds = 0;
    if (!absl::SimpleAtoi(options->progress_slice_ms, &milliseconds) ||
        milliseconds < 1) {
      return Fail(absl::StrCat("--progress-slice-ms '",
                               options->progress_slice_ms,
                               "' is not a count of milliseconds"));
    }
    options->progress_slice = absl::Milliseconds(milliseconds);
  }
  dcfs::UmlAnnounce(HostCpuHeader());
  dcfs::UmlAnnounce(absl::StrCat("uml_runner: guest limit ", seconds,
                                 " s (TEST_TIMEOUT '", test_timeout,
                                 "', --limit '", options->limit_text, "')\n"));
  absl::StatusOr<timespec> now = dcfs::syscalls::clock_gettime(CLOCK_MONOTONIC);
  if (!now.ok()) return Fail(now.status().ToString());
  absl::Duration start = absl::DurationFromTimespec(*now);
  options->limit_at = start + options->limit;
  options->bazel_end_at =
      start + absl::Seconds(dcfs::BazelEndSeconds(test_timeout));
  refusal = dcfs::UmlExpectHangRefusal(
      options->expect_hang, options->boot_count, seconds,
      absl::ToInt64Seconds(dcfs::kNoDumpLimit));
  return refusal.empty() || Fail(refusal);
}

}  // namespace

int main(int argc, char **argv, char **envp) {
  // The arguments and the environment are copied at once: no function below
  // reads the C pointers.
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin(), argv_span.end());
  std::span<char *> envp_span = dcfs::NullTerminatedSpan(envp);
  Environment environment(envp_span.begin(), envp_span.end());
  auto get = [&environment](std::string_view name) {
    return Lookup(environment, name);
  };
  Options options;
  if (!ParseArguments(arguments, &options)) return 2;
  if (!CheckNeeds(options)) return 2;
  std::string knob = dcfs::UnsupportedKnob(get);
  if (!knob.empty()) {
    Fail(knob);
    return 2;
  }
  absl::StatusOr<std::string> filter_word = dcfs::GuestFilterWord(
      get("TESTBRIDGE_TEST_ONLY"), !options.e2e_script.empty());
  if (!filter_word.ok()) {
    Fail(filter_word.status().ToString());
    return 2;
  }
  options.filter_word = *filter_word;
  if (!SetLimit(&options, get("TEST_TIMEOUT").value_or(""))) return 2;
  options.expect_deadlock = get("DCFS_EXPECT_DEADLOCK").has_value();
  options.coverage_dir = get("COVERAGE_DIR").value_or("");
  options.coverage_name = get("TEST_TARGET").value_or("test");

  // A test's own directory (Bazel sets it): UML maps its memory file from
  // here, so it must not be mounted noexec.
  std::optional<std::string> test_tmpdir = get("TEST_TMPDIR");
  if (!test_tmpdir.has_value() || test_tmpdir->empty()) {
    Fail("TEST_TMPDIR is not set (Bazel sets it)");
    return 2;
  }
  std::string work = absl::StrCat(*test_tmpdir, "/uml");
  if (mkdir(work.c_str(), kOwnerRwxOthersRxMode) != 0 && errno != EEXIST) {
    Fail(absl::StrCat("cannot make ", work, ": ", ErrnoText(errno)));
    return 2;
  }

  dcfs::UmlSetEnvironment(&environment, "TMPDIR", work);
  return RunBoots(options, environment, dcfs::UmlNoisyRequested(get), work);
}
