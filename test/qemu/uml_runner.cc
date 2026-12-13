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
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "test/qemu/uml_verdict.h"

namespace {

using dcfs::uml::Disk;
using dcfs::uml::Verdict;

struct Options {
  std::string mke2fs, mke2fs_conf, mkfs_xfs, mkfs_btrfs;
  std::string mem = "192";
  std::string guest_init, guest_wrapper;
  std::string label, needs_file, provides_file;
  std::string kernel, initramfs, e2e_script, rootfs, append, cpu_budgets;
  bool time_travel = false;
  std::vector<std::string> disk_specs;
};

bool Fail(const std::string &message) {
  std::fprintf(stderr, "uml_runner: %s\n", message.c_str());
  return false;
}

bool ReadFile(const std::string &path, std::string *contents) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) return Fail(absl::StrCat("cannot read ", path));
  contents->assign(std::istreambuf_iterator<char>(stream),
                   std::istreambuf_iterator<char>());
  return true;
}

bool ParseArguments(int argc, char **argv, Options *options) {
  std::vector<std::string> positional;
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--time-travel") {
      options->time_travel = true;
      continue;
    }
    std::string *value = nullptr;
    if (argument == "--mke2fs") value = &options->mke2fs;
    if (argument == "--mke2fs-conf") value = &options->mke2fs_conf;
    if (argument == "--mkfs-xfs") value = &options->mkfs_xfs;
    if (argument == "--mkfs-btrfs") value = &options->mkfs_btrfs;
    if (argument == "--mem") value = &options->mem;
    if (argument == "--guest-init") value = &options->guest_init;
    if (argument == "--guest-wrapper") value = &options->guest_wrapper;
    if (argument == "--label") value = &options->label;
    if (argument == "--e2e") value = &options->e2e_script;
    if (argument == "--rootfs") value = &options->rootfs;
    if (argument == "--cpu-budgets") value = &options->cpu_budgets;
    if (argument == "--append") value = &options->append;
    if (argument == "--needs") value = &options->needs_file;
    if (argument == "--provides") value = &options->provides_file;
    if (value == nullptr) {
      positional.push_back(argument);
    } else if (index + 1 < argc) {
      *value = argv[++index];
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
  const std::string missing =
      dcfs::uml::MissingOption({{"--mke2fs", options->mke2fs},
                                {"--mke2fs-conf", options->mke2fs_conf},
                                {"--mkfs-xfs", options->mkfs_xfs},
                                {"--mkfs-btrfs", options->mkfs_btrfs},
                                {"--guest-init", options->guest_init},
                                {"--guest-wrapper", options->guest_wrapper},
                                {"--label", options->label},
                                {"--needs", options->needs_file},
                                {"--provides", options->provides_file},
                                {"--cpu-budgets", options->cpu_budgets}});
  if (!missing.empty()) return Fail(missing);
  const std::string refusal = dcfs::uml::ShellOptionsRefusal(
      !options->e2e_script.empty(), !options->rootfs.empty(),
      !options->append.empty());
  if (!refusal.empty()) return Fail(refusal);
  return true;
}

// Refuses a test with a need that UML does not provide (test_needs.txt says
// what a test needs; a test with no row needs nothing special).
bool CheckNeeds(const Options &options) {
  std::string needs, provides;
  if (!ReadFile(options.needs_file, &needs) ||
      !ReadFile(options.provides_file, &provides)) {
    return false;
  }
  std::string cpu_budgets;
  if (!ReadFile(options.cpu_budgets, &cpu_budgets)) return false;
  std::string refusal = dcfs::uml::NeedsRefusal(options.label, needs, provides);
  if (refusal.empty()) {
    refusal = dcfs::uml::CpuBudgetRefusal(options.label, cpu_budgets);
  }
  if (refusal.empty() && options.time_travel) {
    refusal = dcfs::uml::TimeTravelRefusal(options.label, needs);
  }
  return refusal.empty() || Fail(refusal);
}

// Runs `argv` (with `extra_env` set) to its end; true when it exits 0.
bool Run(const std::vector<std::string> &argv,
         const std::vector<std::pair<std::string, std::string>> &extra_env) {
  std::vector<char *> args;
  for (const std::string &argument : argv) {
    args.push_back(const_cast<char *>(argument.c_str()));
  }
  args.push_back(nullptr);
  const pid_t pid = fork();
  if (pid == 0) {
    for (const auto &[name, value] : extra_env) {
      setenv(name.c_str(), value.c_str(), 1);
    }
    execv(args[0], args.data());
    _exit(127);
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
bool MakeImage(const Options &options, const Disk &disk,
               const std::string &path) {
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0 || ftruncate(fd, disk.bytes) != 0) {
    return Fail(absl::StrCat("cannot make ", path, ": ", strerror(errno)));
  }
  close(fd);
  if (disk.fstype == "ext4") {
    std::vector<std::string> argv = {options.mke2fs, "-q", "-F", "-t", "ext4"};
    argv.insert(argv.end(), disk.mkfs_options.begin(), disk.mkfs_options.end());
    argv.push_back(path);
    return Run(argv, {{"MKE2FS_CONFIG", options.mke2fs_conf}});
  }
  if (disk.fstype == "btrfs") {
    return Run({options.mkfs_btrfs, "-q", "-f", path}, {});
  }
  if (disk.fstype == "xfs") {
    return Run({options.mkfs_xfs, "-q", "-f", path}, {});
  }
  return Fail(absl::StrCat("unknown fstype '", disk.fstype, "'"));
}

// One entry of a newc cpio archive (the format the kernel unpacks).
void AddEntry(std::string *archive, const std::string &name, unsigned mode,
              const std::string &data) {
  static std::uint32_t inode = 0x7e000000;
  absl::StrAppendFormat(archive,
                        "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x"
                        "%08x%08x",
                        ++inode, mode, 0, 0, 1, 0, data.size(), 0, 0, 0, 0,
                        name.size() + 1, 0);
  archive->append(name).push_back('\0');
  archive->append((4 - archive->size() % 4) % 4, '\0');
  archive->append(data);
  archive->append((4 - archive->size() % 4) % 4, '\0');
}

// Runs UML with the console on a pipe, copies it to standard output as it
// comes and feeds it to `verdict`. A guest that restarts itself (its /init
// ran twice) is killed here: UML re-executes itself in the same process, with
// the same pipe and disks, and would go on to a second run. Returns UML's wait
// status, or -1.
int BootAndStream(const std::vector<std::string> &argv, Verdict *verdict) {
  int pipe_fds[2];
  if (pipe(pipe_fds) != 0) return -1;
  std::vector<char *> args;
  for (const std::string &argument : argv) {
    args.push_back(const_cast<char *>(argument.c_str()));
  }
  args.push_back(nullptr);
  // UML calls setsid(), so a child outliving a killed runner would run on:
  // it asks for SIGKILL when the runner dies (as uml_smoke_test.cc does).
  const pid_t parent = getpid();
  const pid_t pid = fork();
  if (pid == 0) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent) _exit(1);
    const int null = open("/dev/null", O_RDONLY);
    if (null < 0 || dup2(null, 0) < 0 || dup2(pipe_fds[1], 1) < 0 ||
        dup2(pipe_fds[1], 2) < 0) {
      _exit(126);
    }
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    execv(args[0], args.data());
    _exit(127);
  }
  close(pipe_fds[1]);
  if (pid < 0) return -1;
  std::string pending;
  char buffer[65536];
  ssize_t count;
  while (!verdict->Rebooted() &&
         ((count = read(pipe_fds[0], buffer, sizeof buffer)) > 0 ||
          (count < 0 && errno == EINTR))) {
    if (count <= 0) continue;
    if (write(1, buffer, count) < 0) {
      // The reader of our output is gone: the verdict is still ours.
    }
    pending.append(buffer, count);
    std::size_t newline;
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
  close(pipe_fds[0]);
  int status = 0;
  return waitpid(pid, &status, 0) == pid ? status : -1;
}

std::optional<std::string> Getenv(std::string_view name) {
  const char *value = getenv(std::string(name).c_str());
  if (value == nullptr) return std::nullopt;
  return value;
}

}  // namespace

int main(int argc, char **argv) {
  Options options;
  if (!ParseArguments(argc, argv, &options)) return 2;
  if (!CheckNeeds(options)) return 2;
  const std::string knob = dcfs::uml::UnsupportedKnob(Getenv);
  if (!knob.empty()) return Fail(knob), 2;

  // A test's own directory (Bazel sets it): UML maps its memory file from
  // here, so it must not be mounted noexec.
  const std::optional<std::string> test_tmpdir = Getenv("TEST_TMPDIR");
  if (!test_tmpdir.has_value() || test_tmpdir->empty()) {
    return Fail("TEST_TMPDIR is not set (Bazel sets it)"), 2;
  }
  const std::string work = absl::StrCat(*test_tmpdir, "/uml");
  if (mkdir(work.c_str(), 0755) != 0 && errno != EEXIST) {
    return Fail(absl::StrCat("cannot make ", work, ": ", strerror(errno))), 2;
  }

  std::vector<std::string> ubds;
  std::vector<Disk> disks;
  for (const std::string &spec : options.disk_specs) {
    Disk disk;
    std::string error;
    if (!dcfs::uml::ParseDisk(spec, &disk, &error)) return Fail(error), 2;
    disks.push_back(disk);
    const std::string image =
        absl::StrCat(work, "/vd", std::string(1, disk.letter), ".img");
    if (!MakeImage(options, disk, image)) return 2;
    ubds.push_back(absl::StrCat("ubd", disk.letter - 'a', "=", image));
  }
  // run-qemu.sh --rootfs: the image is the next disk after the test's, and
  // dcfs_rootfs= names it for guest/init. A copy: UML writes its disks.
  char rootfs_letter = '\0';
  if (!options.rootfs.empty()) {
    std::string error;
    if (!dcfs::uml::RootfsLetter(disks, &rootfs_letter, &error)) {
      return Fail(error), 2;
    }
    const std::string image = absl::StrCat(work, "/rootfs.img");
    if (!dcfs::uml::CopyDiskImage(options.rootfs, image, &error)) {
      return Fail(error), 2;
    }
    ubds.push_back(absl::StrCat("ubd", rootfs_letter - 'a', "=", image));
  }

  // The QEMU initramfs, then an archive that puts the wrapper over /init and
  // /bin/reboot and the guest's own init beside them (a later entry replaces
  // an earlier one; the kernel unpacks concatenated archives in turn).
  std::string initramfs, wrapper, guest_init, overlay;
  if (!ReadFile(options.initramfs, &initramfs) ||
      !ReadFile(options.guest_wrapper, &wrapper) ||
      !ReadFile(options.guest_init, &guest_init)) {
    return 2;
  }
  AddEntry(&overlay, "init", 0100755, wrapper);
  AddEntry(&overlay, "init.qemu", 0100755, guest_init);
  AddEntry(&overlay, "bin/reboot", 0100755, wrapper);
  AddEntry(&overlay, "TRAILER!!!", 0, "");
  const std::string initrd = absl::StrCat(work, "/initrd.cpio.gz");
  {
    std::ofstream out(initrd, std::ios::binary);
    // The kernel (init/initramfs.c, unpack_to_rootfs) reads a cpio archive
    // after a compressed one only where it starts 4-byte aligned; zeros
    // between the two are skipped.
    initramfs.append((4 - initramfs.size() % 4) % 4, '\0');
    out << initramfs << overlay;
    if (!out) return Fail(absl::StrCat("cannot write ", initrd)), 2;
  }

  setenv("TMPDIR", work.c_str(), 1);
  // seccomp=on: a host that cannot do it is a fatal error, where "auto" would
  // fall back to ptrace. con0 is the console of the guest's init; con=null
  // silences the others. rdinit runs the wrapper in the initramfs.
  std::vector<std::string> command = {
      options.kernel, absl::StrCat("mem=", options.mem, "M"),
      "seccomp=on",   absl::StrCat("initrd=", initrd),
      "rdinit=/init", "con0=fd:0,fd:1",
      "con=null",     "loglevel=3",
      "panic=-1",     "dcfs_accel=uml"};
  for (std::string &word : dcfs::uml::KernelWords(options.time_travel)) {
    command.push_back(std::move(word));
  }
  for (std::string &word : dcfs::uml::GuestWords(
           options.e2e_script, rootfs_letter, options.append)) {
    command.push_back(std::move(word));
  }
  command.insert(command.end(), ubds.begin(), ubds.end());
  char *absolute = realpath(command[0].c_str(), nullptr);
  if (absolute == nullptr) return Fail("cannot find the kernel"), 2;
  command[0] = absolute;
  std::free(absolute);

  const auto start = std::chrono::steady_clock::now();
  Verdict verdict(options.e2e_script.empty() ? dcfs::uml::Mode::kUnit
                                             : dcfs::uml::Mode::kShell);
  const int status = BootAndStream(command, &verdict);
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
          .count();
  std::printf("\numl_runner: guest wall %.1f s, wait status %d\n", seconds,
              status);
  const std::string reason = verdict.FailureReason(status);
  if (reason.empty()) {
    std::printf("== RESULT: PASS ==\n");
    return 0;
  }
  std::printf("== RESULT: FAIL (%s) ==\n", reason.c_str());
  return 1;
}
