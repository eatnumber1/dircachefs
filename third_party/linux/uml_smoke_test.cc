// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Boots the User-Mode Linux kernel (uml.bzl) with a root made of one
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
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

namespace fs = std::filesystem;

using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsSupersetOf;

std::string Variable(const char *name) {
  const char *value = getenv(name);
  return value == nullptr ? "" : value;
}

struct SpawnResult {
  int wait_status = 0;
  std::string output;  // standard output and error, interleaved
};

// Runs `argv` with standard input from /dev/null and returns what it wrote
// and how it ended. A host test: it takes no dcfs library that needs the
// kernel layer (//tools:repo_shape_test), so it does not use
// dcfs::RunProgram. UML calls setsid(), so a child that outlived a killed
// test (a Bazel timeout under a local strategy) would run on: the child asks
// for SIGKILL when this process dies (prctl(2) PR_SET_PDEATHSIG), which
// posix_spawn cannot do, so it is a fork and an exec. A test killed between
// the fork and the prctl would leave the child with no death signal to come:
// the child compares its parent with the one that forked it (not with pid 1:
// a pid-namespace sandbox or a subreaper adopts it elsewhere).
void Spawn(const std::vector<std::string> &argv, SpawnResult *run) {
  int pipe_fds[2];
  ASSERT_EQ(pipe(pipe_fds), 0) << strerror(errno);
  std::vector<char *> args;
  for (const std::string &arg : argv)
    args.push_back(const_cast<char *>(arg.c_str()));
  args.push_back(nullptr);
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
    if (null > 2) close(null);
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    execv(args[0], args.data());
    _exit(127);
  }
  const int error = pid < 0 ? errno : 0;
  close(pipe_fds[1]);
  EXPECT_EQ(error, 0) << "fork: " << strerror(error);
  char buffer[4096];
  ssize_t count;
  while ((count = read(pipe_fds[0], buffer, sizeof buffer)) > 0 ||
         (count < 0 && errno == EINTR)) {
    if (count > 0) run->output.append(buffer, count);
  }
  close(pipe_fds[0]);
  if (error == 0) EXPECT_EQ(waitpid(pid, &run->wait_status, 0), pid);
}

// "" when the file at `path` is a 64-bit little-endian ELF executable that
// asks for no dynamic loader (no PT_INTERP, so it needs no libc of the host
// that runs it); otherwise what is wrong with it. A file that is no ELF
// executable, or has no program headers to read, is never "static".
std::string NotStaticBecause(const fs::path &path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) return "cannot be read";
  const std::string bytes((std::istreambuf_iterator<char>(stream)),
                          std::istreambuf_iterator<char>());
  if (bytes.size() < sizeof(Elf64_Ehdr)) return "is too short for an ELF";
  Elf64_Ehdr header;
  std::memcpy(&header, bytes.data(), sizeof header);
  if (std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0) return "is no ELF";
  if (header.e_ident[EI_CLASS] != ELFCLASS64) return "is not 64-bit";
  if (header.e_ident[EI_DATA] != ELFDATA2LSB) return "is not little-endian";
  if (header.e_type != ET_EXEC && header.e_type != ET_DYN) {
    return "is not an executable";
  }
  if (header.e_phentsize != sizeof(Elf64_Phdr)) return "has odd phentsize";
  if (header.e_phnum == 0 || header.e_phnum == PN_XNUM) {
    return "has no readable program header count";
  }
  if (header.e_phoff > bytes.size() ||
      (bytes.size() - header.e_phoff) / header.e_phentsize < header.e_phnum) {
    return "has program headers beyond its end";
  }
  bool loads = false;
  for (int index = 0; index < header.e_phnum; ++index) {
    Elf64_Phdr program;
    std::memcpy(&program,
                bytes.data() + header.e_phoff + index * sizeof program,
                sizeof program);
    if (program.p_type == PT_INTERP) return "has a PT_INTERP (is dynamic)";
    if (program.p_type == PT_LOAD) loads = true;
  }
  return loads ? "" : "loads nothing (no PT_LOAD)";
}

// The lines the guest printed between the markers for `path`.
std::vector<std::string> LinesOf(const std::string &output,
                                 const std::string &path) {
  const std::string begin = absl::StrCat("UML-SMOKE-BEGIN ", path, "\n");
  const std::string end = absl::StrCat("UML-SMOKE-END ", path, "\n");
  const std::size_t start = output.find(begin);
  const std::size_t stop = output.find(end);
  if (start == std::string::npos || stop == std::string::npos) return {};
  return absl::StrSplit(
      output.substr(start + begin.size(), stop - start - begin.size()), '\n',
      absl::SkipEmpty());
}

// The words of those lines.
std::set<std::string> WordsOf(const std::string &output,
                              const std::string &path) {
  std::set<std::string> words;
  for (const std::string &line : LinesOf(output, path)) {
    for (std::string_view word :
         absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
      words.insert(std::string(word));
    }
  }
  return words;
}

TEST(UmlSmoke, BootsTheKernelAndItsGuestSeesFuse) {
  const fs::path kernel = fs::absolute(Variable("UML_KERNEL"));
  const fs::path init = fs::absolute(Variable("UML_INIT"));
  const std::string release = Variable("UML_RELEASE");
  const std::string compiler = Variable("UML_COMPILER");

  // A kernel that asks for a dynamic loader runs only where the builder's
  // glibc is (this test runs where it was built, so it could not notice).
  EXPECT_EQ(NotStaticBecause(kernel), "") << kernel;

  const fs::path scratch = fs::path(Variable("TEST_TMPDIR"));
  const fs::path root = scratch / "root";
  fs::create_directories(root / "proc");
  fs::create_directories(root / "dev");
  fs::copy_file(init, root / "init", fs::copy_options::overwrite_existing);

  // UML backs the guest's memory with a file of $TMPDIR that it maps
  // executable, so the directory must not be mounted noexec.
  ASSERT_EQ(setenv("TMPDIR", scratch.c_str(), 1), 0);
  // con0 is the console of the guest's init; con=null silences the others.
  // seccomp=on makes a kernel or host without seccomp mode a fatal error,
  // where "auto" would fall back to ptrace.
  const std::vector<std::string> argv = {kernel.string(),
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
  // the declared binutils, not whatever the executor's image had (uml.bzl).
  // The image's linker reads "GNU ld (GNU Binutils for Ubuntu)". The text is
  // that of `$(LD) -v`, the same wrapper that links (uml.bzl); the binary
  // carries no note of its linker (.comment names clang only).
  EXPECT_THAT(run.output, HasSubstr(absl::StrCat("(", compiler,
                                                 ", GNU ld (GNU Binutils) ")));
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
}

}  // namespace
