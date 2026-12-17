// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs a qemu_cc_test's guest under a User-Mode Linux kernel and decides its
// verdict as test/qemu/scripts/run-qemu.sh --unit does (uml_verdict.h).
//   uml_runner [options] KERNEL INITRAMFS [DISK-SPEC...]
// DISK-SPEC and --mke2fs, --mke2fs-conf, --mkfs-xfs, --mkfs-btrfs, --mem are
// run-qemu.sh's (vdb is made as ubdb). --guest-init is guest/init (run as
// /init.qemu), --guest-wrapper uml_guest (/init and /bin/reboot); --label,
// --needs, --provides refuse a test with a row in test_needs.txt for a need
// that uml_provides.txt lacks. --time-travel adds the kernel's `time-travel`.
// No time limit: the guest powers itself off; Bazel's timeout guards a hang.
#include <fcntl.h>
#include <linux/prctl.h>
// include-cleaner attributes CLOCK_MONOTONIC to this header,
// not <ctime>.
#include <bits/time.h>
// SIGKILL and kill: misc-include-cleaner attributes them to this C header
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "test/qemu/cpio_newc.h"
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

// How much of the console is read at once: 64 KiB, the default capacity of
// the pipe the console is (pipe(7)).
constexpr std::size_t kConsoleReadBytes = 65536;

// The environment a program runs in, one "NAME=value" string for each
// variable. main copies it from its envp and passes it down, so no function
// reads or changes the process-wide environment (getenv and setenv are not
// thread safe).
using Environment = std::vector<std::string>;

std::optional<std::string> Lookup(const Environment &environment,
                                  std::string_view name) {
  std::string prefix = absl::StrCat(name, "=");
  for (const std::string &entry : environment) {
    if (entry.starts_with(prefix)) return entry.substr(prefix.size());
  }
  return std::nullopt;
}

// Gives `name` the value `value`, replacing an earlier one.
void Set(Environment *environment, std::string_view name,
         std::string_view value) {
  std::string prefix = absl::StrCat(name, "=");
  std::string entry = absl::StrCat(prefix, value);
  for (std::string &existing : *environment) {
    if (existing.starts_with(prefix)) {
      existing = entry;
      return;
    }
  }
  environment->push_back(entry);
}

std::string ErrnoText(int code) {
  return std::error_code(code, std::generic_category()).message();
}

struct Options {
  std::string mke2fs, mke2fs_conf, mkfs_xfs, mkfs_btrfs;
  // A comma-joined list of words (xfs_mkfs_options.bzl), which the guest gets
  // as dcfs_xfs_mkfs= of its command line.
  std::string mkfs_xfs_options;
  std::string mem = "192";
  std::string guest_init, guest_wrapper;
  std::string label, needs_file, provides_file;
  std::string kernel, initramfs, e2e_script, rootfs, append;
  std::string scripts;
  bool time_travel = false;
  std::vector<std::string> disk_specs;
};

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
      {"--guest-init", &options->guest_init},
      {"--guest-wrapper", &options->guest_wrapper},
      {"--label", &options->label},
      {"--e2e", &options->e2e_script},
      {"--rootfs", &options->rootfs},
      {"--append", &options->append},
      {"--scripts", &options->scripts},
      {"--needs", &options->needs_file},
      {"--provides", &options->provides_file}};
  for (const auto &[name, place] : table) {
    if (argument == name) return place;
  }
  return nullptr;
}

bool ParseArguments(const std::vector<std::string> &arguments,
                    Options *options) {
  std::vector<std::string> positional;
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    const std::string &argument = arguments[index];
    if (argument == "--time-travel") {
      options->time_travel = true;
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
  return true;
}

// Refuses a test with a need that UML does not provide (test_needs.txt says
// what a test needs; a test with no row needs nothing special).
bool CheckNeeds(const Options &options) {
  std::string needs;
  std::string provides;
  if (!ReadFile(options.needs_file, &needs) ||
      !ReadFile(options.provides_file, &provides)) {
    return false;
  }
  std::string refusal = dcfs::NeedsRefusal(options.label, needs, provides);
  if (refusal.empty() && options.time_travel) {
    refusal = dcfs::TimeTravelRefusal(options.label, needs);
  }
  return refusal.empty() || Fail(refusal);
}

// Runs `argv` in `environment` with `extra_env` set to its end; true when it
// exits 0.
bool Run(const std::vector<std::string> &argv, const Environment &environment,
         const std::vector<std::pair<std::string, std::string>> &extra_env) {
  Environment child_environment = environment;
  for (const auto &[name, value] : extra_env) {
    Set(&child_environment, name, value);
  }
  pid_t pid = fork();
  if (pid == 0) {
    dcfs::syscalls::execve(argv[0], argv, child_environment).IgnoreError();
    _exit(kExecFailed);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid) {
    return Fail(absl::StrCat("cannot run ", argv[0]));
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return Fail(absl::StrCat(argv[0], " failed (wait status ", status, ")"));
  }
  return true;
}

// The disk as run-qemu.sh's make_image makes it: a sparse file of the size,
// formatted by the pinned mkfs tool.
bool MakeImage(const Options &options, const Environment &environment,
               const UmlDisk &disk, const std::string &path) {
  int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, kImageMode);
  if (fd < 0 || ftruncate(fd, static_cast<off_t>(disk.bytes)) != 0) {
    return Fail(absl::StrCat("cannot make ", path, ": ", ErrnoText(errno)));
  }
  close(fd);
  if (disk.fstype == "ext4") {
    std::vector<std::string> argv = {options.mke2fs, "-q", "-F", "-t", "ext4"};
    argv.insert(argv.end(), disk.mkfs_options.begin(), disk.mkfs_options.end());
    argv.push_back(path);
    return Run(argv, environment, {{"MKE2FS_CONFIG", options.mke2fs_conf}});
  }
  if (disk.fstype == "btrfs") {
    return Run({options.mkfs_btrfs, "-q", "-f", path}, environment, {});
  }
  if (std::string refusal =
          dcfs::XfsOptionsRefusal(disk, options.mkfs_xfs_options);
      !refusal.empty()) {
    return Fail(refusal);
  }
  if (disk.fstype == "xfs") {
    // --mkfs-xfs-options (xfs_mkfs_options.bzl): the features xfsprogs 7.0
    // made by default and 6.13 (trixie) does not (run-qemu.sh makes the same
    // file system).
    std::vector<std::string> argv = {options.mkfs_xfs, "-q", "-f"};
    for (std::string_view word :
         absl::StrSplit(options.mkfs_xfs_options, ',', absl::SkipEmpty())) {
      argv.emplace_back(word);
    }
    argv.push_back(path);
    return Run(argv, environment, {});
  }
  return Fail(absl::StrCat("unknown fstype '", disk.fstype, "'"));
}

// What the UML child does, in the child: standard input is /dev/null, and
// standard output and error are the console pipe's write end. Returns only when
// it could not exec, with the status to exit with.
int ExecUml(const std::vector<std::string> &args,
            const std::vector<std::string> &env, const int pipe_fds[2],
            pid_t parent) {
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  if (getppid() != parent) return 1;
  int null = open("/dev/null", O_RDONLY);
  if (null < 0 || dup2(null, 0) < 0 || dup2(pipe_fds[1], 1) < 0 ||
      dup2(pipe_fds[1], 2) < 0) {
    return kStreamSetupFailed;
  }
  close(pipe_fds[0]);
  close(pipe_fds[1]);
  dcfs::syscalls::execve(args[0], args, env).IgnoreError();
  return kExecFailed;
}

// Copies the console from `console` to standard output as it comes and feeds
// its lines to `verdict`, until the console ends or the guest restarts
// itself; the latter kills UML (`pid`): it re-executes itself in the same
// process, with the same pipe and disks, and would go on to a second run.
void StreamConsole(int console, pid_t pid, UmlVerdict *verdict) {
  std::string pending;
  char buffer[kConsoleReadBytes];
  ssize_t count = 0;
  while (!verdict->Rebooted() &&
         ((count = read(console, buffer, sizeof buffer)) > 0 ||
          (count < 0 && errno == EINTR))) {
    if (count <= 0) continue;
    if (write(1, buffer, count) < 0) {
      // The reader of our output is gone: the verdict is still ours.
    }
    pending.append(buffer, count);
    std::size_t newline = 0;
    while ((newline = pending.find('\n')) != std::string::npos) {
      verdict->Feed(std::string_view(pending).substr(0, newline));
      pending.erase(0, newline + 1);
    }
  }
  if (verdict->Rebooted()) {
    kill(pid, SIGKILL);
  } else if (!pending.empty()) {
    verdict->Feed(pending);
  }
}

// Runs UML in `environment` with the console on a pipe, copies it to standard
// output as it comes and feeds it to `verdict`. A guest that restarts itself
// (its /init ran twice) is killed. Returns UML's wait status, or -1.
int BootAndStream(const std::vector<std::string> &argv,
                  const Environment &environment, UmlVerdict *verdict) {
  int pipe_fds[2];
  if (pipe(pipe_fds) != 0) return -1;
  // UML calls setsid(), so a child outliving a killed runner would run on:
  // it asks for SIGKILL when the runner dies (as uml_smoke_test.cc does).
  pid_t parent = getpid();
  pid_t pid = fork();
  if (pid == 0) _exit(ExecUml(argv, environment, pipe_fds, parent));
  close(pipe_fds[1]);
  if (pid < 0) return -1;
  StreamConsole(pipe_fds[0], pid, verdict);
  close(pipe_fds[0]);
  int status = 0;
  return waitpid(pid, &status, 0) == pid ? status : -1;
}

// Pads `archive` with zeros to the alignment of the next archive.
void PadToAlignment(std::string *archive) {
  archive->append(
      (kCpioAlignment - (archive->size() % kCpioAlignment)) % kCpioAlignment,
      '\0');
}

// Makes the image of each disk of the test, then the rootfs one if asked, in
// `work`; adds the kernel's ubd words for them to `ubds` and returns the
// rootfs disk's letter ('\0' for none), or nullopt, having said why.
std::optional<char> MakeDisks(const Options &options,
                              const Environment &environment,
                              const std::string &work,
                              std::vector<std::string> *ubds) {
  std::vector<UmlDisk> disks;
  for (const std::string &spec : options.disk_specs) {
    UmlDisk disk;
    std::string error;
    if (!dcfs::ParseUmlDisk(spec, &disk, &error)) {
      Fail(error);
      return std::nullopt;
    }
    disks.push_back(disk);
    std::string image =
        absl::StrCat(work, "/vd", std::string(1, disk.letter), ".img");
    if (!MakeImage(options, environment, disk, image)) return std::nullopt;
    ubds->push_back(absl::StrCat("ubd", disk.letter - 'a', "=", image));
  }
  // run-qemu.sh --rootfs: the image is the next disk after the test's, and
  // dcfs_rootfs= names it for guest/init. A copy: UML writes its disks.
  char rootfs_letter = '\0';
  if (!options.rootfs.empty()) {
    std::string error;
    std::optional<char> letter = dcfs::UmlRootfsLetter(disks, &error);
    if (!letter.has_value()) {
      Fail(error);
      return std::nullopt;
    }
    rootfs_letter = *letter;
    std::string image = absl::StrCat(work, "/rootfs.img");
    if (!dcfs::UmlCopyDiskImage(options.rootfs, image, &error)) {
      Fail(error);
      return std::nullopt;
    }
    ubds->push_back(absl::StrCat("ubd", rootfs_letter - 'a', "=", image));
  }
  return rootfs_letter;
}

// The kernel's command line: its memory and console words (seccomp=on is a
// fatal error where the host cannot do it, where "auto" would fall back to
// ptrace; con0 is the console of the guest's init; con=null silences the
// others; rdinit runs the wrapper in the initramfs), then the words of the
// test and its disks. `noisy` is DCFS_NOISY.
std::vector<std::string> KernelCommand(const Options &options,
                                       const std::string &initrd, bool noisy,
                                       char rootfs_letter,
                                       const std::vector<std::string> &ubds) {
  std::vector<std::string> command = {
      options.kernel, absl::StrCat("mem=", options.mem, "M"),
      "seccomp=on",   absl::StrCat("initrd=", initrd),
      "rdinit=/init", "con0=fd:0,fd:1",
      "con=null",     "loglevel=3",
      "panic=-1",     "dcfs_accel=uml"};
  std::vector<std::string> kernel_words =
      dcfs::UmlKernelWords(options.time_travel, noisy);
  std::vector<std::string> guest_words =
      dcfs::UmlGuestWords(options.e2e_script, rootfs_letter, options.append);
  command.insert(command.end(), kernel_words.begin(), kernel_words.end());
  command.insert(command.end(), guest_words.begin(), guest_words.end());
  if (!options.mkfs_xfs_options.empty()) {
    command.push_back(absl::StrCat("dcfs_xfs_mkfs=", options.mkfs_xfs_options));
  }
  command.insert(command.end(), ubds.begin(), ubds.end());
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

}  // namespace

int main(int argc, char **argv, char **envp) {
  // The arguments and the environment are copied at once: no function below
  // reads the C pointers.
  std::vector<std::string> arguments;
  arguments.reserve(static_cast<std::size_t>(argc));
  for (int index = 0; index < argc; ++index) {
    arguments.emplace_back(argv[index]);
  }
  Environment environment;
  for (int index = 0; envp[index] != nullptr; ++index) {
    environment.emplace_back(envp[index]);
  }
  auto get = [&environment](std::string_view name) {
    return Lookup(environment, name);
  };
  Options options;
  if (!ParseArguments(arguments, &options)) return 2;
  if (!CheckNeeds(options)) return 2;
  std::string knob = dcfs::UnsupportedKnob(get);
  if (!knob.empty()) return Fail(knob), 2;

  // A test's own directory (Bazel sets it): UML maps its memory file from
  // here, so it must not be mounted noexec.
  std::optional<std::string> test_tmpdir = get("TEST_TMPDIR");
  if (!test_tmpdir.has_value() || test_tmpdir->empty()) {
    return Fail("TEST_TMPDIR is not set (Bazel sets it)"), 2;
  }
  std::string work = absl::StrCat(*test_tmpdir, "/uml");
  if (mkdir(work.c_str(), kOwnerRwxOthersRxMode) != 0 && errno != EEXIST) {
    return Fail(absl::StrCat("cannot make ", work, ": ", ErrnoText(errno))), 2;
  }

  std::vector<std::string> ubds;
  std::optional<char> rootfs_letter =
      MakeDisks(options, environment, work, &ubds);
  if (!rootfs_letter.has_value()) return 2;
  std::string initrd = absl::StrCat(work, "/initrd.cpio.gz");
  if (!WriteInitrd(options, initrd)) return 2;

  Set(&environment, "TMPDIR", work);
  std::vector<std::string> command = KernelCommand(
      options, initrd, dcfs::UmlNoisyRequested(get), *rootfs_letter, ubds);
  std::error_code error;
  std::filesystem::path absolute =
      std::filesystem::canonical(command[0], error);
  if (error) return Fail("cannot find the kernel"), 2;
  command[0] = absolute.string();

  absl::StatusOr<timespec> start =
      dcfs::syscalls::clock_gettime(CLOCK_MONOTONIC);
  UmlVerdict verdict(options.e2e_script.empty() ? dcfs::UmlMode::kUnit
                                                : dcfs::UmlMode::kShell);
  int status = BootAndStream(command, environment, &verdict);
  PrintGuestWall(start, dcfs::syscalls::clock_gettime(CLOCK_MONOTONIC), status);
  std::string reason = verdict.FailureReason(status);
  if (reason.empty()) {
    std::printf("== RESULT: PASS ==\n");
    return 0;
  }
  std::printf("== RESULT: FAIL (%s) ==\n", reason.c_str());
  return 1;
}
