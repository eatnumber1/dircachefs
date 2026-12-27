// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Boots the User-Mode Linux kernel (linux.bzl) with a root made of one
// directory of the host (rootfstype=hostfs) and a static init
// (uml_smoke_init.cc), and checks what the guest reports: the kernel's
// release, that FUSE is in /proc/filesystems, and that UML runs its guest
// processes in seccomp mode. The guest powers itself off, so the test ends
// by the guest's exit; its only time limit is Bazel's.
//
// The BUILD file names the kernel, the init and the release in the
// environment (UML_KERNEL, UML_INIT, UML_RELEASE).
#include <elf.h>
#include <fcntl.h>
#include <linux/prctl.h>
// SIGKILL and setenv: misc-include-cleaner attributes them to these C headers
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header.
#include <signal.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header.
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls_process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace {

namespace fs = std::filesystem;

using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsSupersetOf;

struct SpawnResult {
  int wait_status = 0;
  std::string output;  // standard output and error, interleaved
};

// The exit statuses of the child that could not become the program (the
// shell's 126 and 127).
constexpr int kStreamSetupFailed = 126;
constexpr int kExecFailed = 127;
constexpr std::size_t kReadBytes = 4096;

std::string ErrnoText(int code) {
  return std::error_code(code, std::generic_category()).message();
}

// What the forked child does: dies with its parent, reads /dev/null and
// writes both output streams to the pipe, then becomes `argv`. Never returns.
[[noreturn]] void RunChild(const std::vector<std::string> &argv, pid_t parent,
                           std::span<const int, 2> pipe_fds) {
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  if (getppid() != parent) _exit(1);
  int null = open("/dev/null", O_RDONLY);
  if (null < 0 || dup2(null, 0) < 0 || dup2(pipe_fds[1], 1) < 0 ||
      dup2(pipe_fds[1], 2) < 0) {
    _exit(kStreamSetupFailed);
  }
  if (null > 2) close(null);
  close(pipe_fds[0]);
  close(pipe_fds[1]);
  dcfs::syscalls::execv(argv[0], argv).IgnoreError();
  _exit(kExecFailed);
}

// Appends what `fd` yields until its end to `output`.
void ReadToEnd(int fd, std::string *output) {
  std::array<char, kReadBytes> buffer = {};
  ssize_t count = 0;
  while ((count = read(fd, buffer.data(), buffer.size())) > 0 ||
         (count < 0 && errno == EINTR)) {
    if (count > 0) output->append(buffer.data(), static_cast<size_t>(count));
  }
}

// Runs `argv` with standard input from /dev/null and returns what it wrote
// and how it ended. A host test: it takes no dcfs library that needs the
// kernel layer (//tools:repo_shape_test), so it does not use
// bedrock::RunProgram. UML calls setsid(), so a child that outlived a killed
// test (a Bazel timeout under a local strategy) would run on: the child asks
// for SIGKILL when this process dies (prctl(2) PR_SET_PDEATHSIG), which
// posix_spawn cannot do, so it is a fork and an exec. A test killed between
// the fork and the prctl would leave the child with no death signal to come:
// the child compares its parent with the one that forked it (not with pid 1:
// a pid-namespace sandbox or a subreaper adopts it elsewhere).
void Spawn(const std::vector<std::string> &argv, SpawnResult *run) {
  int pipe_fds[2];
  ASSERT_EQ(pipe(pipe_fds), 0) << ErrnoText(errno);
  pid_t parent = getpid();
  pid_t pid = fork();
  if (pid == 0) RunChild(argv, parent, pipe_fds);
  int error = pid < 0 ? errno : 0;
  close(pipe_fds[1]);
  EXPECT_EQ(error, 0) << "fork: " << ErrnoText(error);
  ReadToEnd(pipe_fds[0], &run->output);
  close(pipe_fds[0]);
  if (error == 0) EXPECT_EQ(waitpid(pid, &run->wait_status, 0), pid);
}

// What is wrong with the ELF header `header` of a file of `size` bytes, or "".
std::string_view HeaderProblem(const Elf64_Ehdr &header, std::size_t size) {
  if (!std::ranges::equal(std::span(header.e_ident).first(SELFMAG),
                          std::string_view(ELFMAG))) {
    return "is no ELF";
  }
  if (header.e_ident[EI_CLASS] != ELFCLASS64) return "is not 64-bit";
  if (header.e_ident[EI_DATA] != ELFDATA2LSB) return "is not little-endian";
  if (header.e_type != ET_EXEC && header.e_type != ET_DYN) {
    return "is not an executable";
  }
  if (header.e_phentsize != sizeof(Elf64_Phdr)) return "has odd phentsize";
  if (header.e_phnum == 0 || header.e_phnum == PN_XNUM) {
    return "has no readable program header count";
  }
  if (header.e_phoff > size ||
      std::cmp_less((size - header.e_phoff) / header.e_phentsize,
                    header.e_phnum)) {
    return "has program headers beyond its end";
  }
  return "";
}

// "" when the file at `path` is a 64-bit little-endian ELF executable that
// asks for no dynamic loader (no PT_INTERP, so it needs no libc of the host
// that runs it); otherwise what is wrong with it. A file that is no ELF
// executable, or has no program headers to read, is never "static".
std::string NotStaticBecause(const fs::path &path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) return "cannot be read";
  std::string bytes((std::istreambuf_iterator<char>(stream)),
                    std::istreambuf_iterator<char>());
  if (bytes.size() < sizeof(Elf64_Ehdr)) return "is too short for an ELF";
  std::span<const char> image(bytes);
  auto header = dcfs::Load<Elf64_Ehdr>(image);
  std::string_view problem = HeaderProblem(header, bytes.size());
  if (!problem.empty()) return std::string(problem);
  bool loads = false;
  for (Elf64_Half index = 0; index < header.e_phnum; ++index) {
    auto program = dcfs::Load<Elf64_Phdr>(
        image.subspan(header.e_phoff + (index * sizeof(Elf64_Phdr))));
    if (program.p_type == PT_INTERP) return "has a PT_INTERP (is dynamic)";
    if (program.p_type == PT_LOAD) loads = true;
  }
  return loads ? "" : "loads nothing (no PT_LOAD)";
}

// The lines the guest printed between the markers for `path`.
std::vector<std::string> LinesOf(const std::string &output,
                                 const std::string &path) {
  std::string begin = absl::StrCat("UML-SMOKE-BEGIN ", path, "\n");
  std::string end = absl::StrCat("UML-SMOKE-END ", path, "\n");
  std::size_t start = output.find(begin);
  std::size_t stop = output.find(end);
  if (start == std::string::npos || stop == std::string::npos) return {};
  return absl::StrSplit(
      output.substr(start + begin.size(), stop - start - begin.size()), '\n',
      absl::SkipEmpty());
}

// The words of those lines.
absl::btree_set<std::string> WordsOf(const std::string &output,
                                     const std::string &path) {
  absl::btree_set<std::string> words;
  for (const std::string &line : LinesOf(output, path)) {
    for (std::string_view word :
         absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
      words.insert(std::string(word));
    }
  }
  return words;
}

TEST(UmlSmoke, BootsTheKernelAndItsGuestSeesFuse) {
  fs::path kernel = fs::absolute(dcfs::ScriptEnv("UML_KERNEL"));
  fs::path init = fs::absolute(dcfs::ScriptEnv("UML_INIT"));
  std::string release = dcfs::ScriptEnv("UML_RELEASE");
  std::string compiler = dcfs::ScriptEnv("UML_COMPILER");

  // A kernel that asks for a dynamic loader runs only where the builder's
  // glibc is (this test runs where it was built, so it could not notice).
  EXPECT_EQ(NotStaticBecause(kernel), "") << kernel;

  fs::path scratch = fs::path(dcfs::ScriptEnv("TEST_TMPDIR"));
  fs::path root = scratch / "root";
  fs::create_directories(root / "proc");
  fs::create_directories(root / "dev");
  fs::create_directories(root / "sys");
  fs::copy_file(init, root / "init", fs::copy_options::overwrite_existing);

  // UML backs the guest's memory with a file of $TMPDIR that it maps
  // executable, so the directory must not be mounted noexec.
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread.
  ASSERT_EQ(setenv("TMPDIR", scratch.c_str(), 1), 0);
  // con0 is the console of the guest's init; con=null silences the others.
  // seccomp=on makes a kernel or host without seccomp mode a fatal error,
  // where "auto" would fall back to ptrace.
  std::vector<std::string> argv = {kernel.string(),
                                   "mem=128M",
                                   "seccomp=on",
                                   "rootfstype=hostfs",
                                   absl::StrCat("hostfs=", root.string()),
                                   "rw",
                                   "init=/init",
                                   "con0=fd:0,fd:1",
                                   "con=null",
                                   "loglevel=7",
                                   "panic=-1"};
  SpawnResult run;
  ASSERT_NO_FATAL_FAILURE(Spawn(argv, &run));
  // The console turns each newline into a carriage return and a newline.
  run.output = absl::StrReplaceAll(run.output, {{"\r", ""}});
  SCOPED_TRACE(run.output);

  EXPECT_TRUE(WIFEXITED(run.wait_status) && WEXITSTATUS(run.wait_status) == 0)
      << "wait status " << run.wait_status;
  EXPECT_THAT(run.output,
              HasSubstr("Checking that seccomp filters can be installed...OK"));
  EXPECT_THAT(run.output,
              HasSubstr(absl::StrCat("UML-SMOKE-BEGIN /proc/version\n",
                                     "Linux version ", release, " ")));
  // The banner names the compiler and linker that built the kernel: the
  // repository's pinned clang (third_party/llvm/README.md) and the GNU ld of
  // the declared binutils, not whatever the executor's image had (linux.bzl).
  // The image's linker reads "GNU ld (GNU Binutils for Ubuntu)"; the declared
  // one, trixie's binutils, "GNU ld (GNU Binutils for Debian)". The text is
  // that of `$(LD) -v`, the same wrapper that links (linux.bzl); the binary
  // carries no note of its linker (.comment names clang only).
  EXPECT_THAT(run.output, HasSubstr(absl::StrCat("(", compiler,
                                                 ", GNU ld (GNU Binutils for "
                                                 "Debian) ")));
  // The file systems of the guest tests' needs (uml/needs.config,
  // uml/filesystems.config) are built in, not modules.
  EXPECT_THAT(WordsOf(run.output, "/proc/filesystems"),
              IsSupersetOf({"fuse", "ext4", "tmpfs", "xfs", "btrfs", "overlay",
                            "nfs", "nfs4", "nfsd"}));
  // The guest tests unshare a user and a PID namespace. A kernel message may
  // share the section, so it is the line "ok" that counts.
  EXPECT_THAT(LinesOf(run.output, "unshare"), Contains("ok"));
  // loop and device-mapper register a misc device each.
  EXPECT_THAT(WordsOf(run.output, "/proc/misc"),
              IsSupersetOf({"loop-control", "device-mapper"}));
  // The disk of a time-travel guest is a virtio-blk device behind vhost-user
  // (uml/base.config, uml/baseline.config): virtio_uml is the platform driver
  // that takes `virtio_uml.device=`, virtio_blk the driver that serves it and
  // registers the "virtblk" block major.
  // The init opens each driver's `uevent` file in sysfs, which only root may
  // read: a driver that is there is refused ("Permission denied"), one that
  // is not is "No such file or directory".
  for (std::string_view driver :
       {"/sys/bus/platform/drivers/virtio-uml/uevent",
        "/sys/bus/virtio/drivers/virtio_blk/uevent"}) {
    EXPECT_THAT(LinesOf(run.output, std::string(driver)),
                Contains(absl::StrCat(driver, ": Permission denied")));
  }
  EXPECT_THAT(WordsOf(run.output, "/proc/devices"), Contains("virtblk"));
}

}  // namespace
