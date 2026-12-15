// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the UML stub executable (arch/um/kernel/skas/stub_exe.c, as a
// kernel build embeds it) under ptrace with the range it will map over its
// own stack, by construction: it stops the stub at its entry, reads rsp, and
// feeds init_data (fd 0) with a stub_start whose three pages cover the stack
// the stub will use. A stub that keeps using the exec stack (the original,
// which only moves rsp down by the range's size) has its init_data replaced by
// the mapping and exits 11 or 12; one that is independent of where the exec
// stack lies reaches its SIGSTOP (the end of its init in ptrace mode).
// include-cleaner attributes siginfo_t and si_addr to this header.
#include <bits/types/siginfo_t.h>
#include <fcntl.h>
// include-cleaner attributes SIGSTOP, SIGBUS, SIGKILL and kill to
// this header, not <csignal> (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/syscalls_process.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

// struct stub_init_data of arch/um/include/shared/skas/stub-data.h (6.18).
struct InitData {
  int seccomp;
  uint64_t stub_start;
  int stub_code_fd;
  uint64_t stub_code_offset;
  int stub_data_fd;
  uint64_t stub_data_offset;
  uint64_t signal_handler;
  uint64_t signal_restorer;
};

struct Outcome {
  std::string what;  // "stopped", "exited", "signaled", "segv"
  int code = 0;
  uint64_t fault_addr = 0;
  uint64_t fault_ip = 0;
  uint64_t entry_rsp = 0;
  uint64_t fault_rsp = 0;
  uint64_t start = 0;
  std::string maps;
};

// The stub's text, where the exec's stop is looked for: the stub is linked at
// 0x400000 and is smaller than a page.
constexpr uint64_t kStubTextStart = 0x400000;
constexpr uint64_t kStubTextEnd = 0x401000;
// The exit status of the child when the exec failed (the shell's convention).
constexpr int kExecFailed = 127;
// Stops to go through before the one at the stub's entry (a sandbox's seccomp
// or other stops may come first), and steps the stub may take before it must
// have ended.
constexpr int kMaxEntryStops = 20;
constexpr int kMaxSteps = 50;
// The range init_data maps over the stub's stack (three pages), the bytes
// below rsp the stub's frame stays within, and a page.
constexpr uint64_t kStubRangeBytes = 0x3000;
constexpr uint64_t kFrameBytes = 0x200;
constexpr uint64_t kPageBytes = 0x1000;
constexpr size_t kCodeBytes = 4096;
constexpr size_t kDataBytes = 8192;

std::string Describe(const Outcome &o) {
  return absl::StrCat(
      absl::StrFormat("%s code=%d fault_addr=0x%x fault_ip=0x%x fault_rsp=0x%x "
                      "entry_rsp=0x%x start=0x%x\n",
                      o.what, o.code, o.fault_addr, o.fault_ip, o.fault_rsp,
                      o.entry_rsp, o.start),
      o.maps);
}

int Memfd(std::string_view name, size_t size) {
  int fd = static_cast<int>(
      syscall(SYS_memfd_create, std::string(name).c_str(), 0u));
  EXPECT_GE(fd, 0);
  if (size != 0) EXPECT_EQ(ftruncate(fd, static_cast<off_t>(size)), 0);
  return fd;
}

// A memfd holding the stub's file.
int StubImage(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<char> image((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
  EXPECT_FALSE(image.empty()) << path;
  int exe = Memfd("stub", 0);
  EXPECT_EQ(write(exe, image.data(), image.size()),
            static_cast<ssize_t>(image.size()));
  return exe;
}

// Starts the stub (the file `exe`) traced with standard input `input`; the
// child's pid.
pid_t StartTraced(int exe, int input) {
  pid_t pid = fork();
  if (pid == 0) {
    ptrace(PTRACE_TRACEME, 0, 0, 0);
    dup2(input, 0);
    close(input);
    // The file's name in /proc is the exec of the memfd by its descriptor.
    (void)dcfs::syscalls::execve(absl::StrCat("/proc/self/fd/", exe),
                                 std::vector<std::string>{"uml-userspace"},
                                 std::vector<std::string>{});
    _exit(kExecFailed);
  }
  return pid;
}

// Lets the child run to the stop at the stub's entry (the exec's SIGTRAP; a
// sandbox's seccomp or other stops may come first) and reads its registers
// there; false, with `out` saying what happened instead, if it never stops
// there.
bool RunToEntry(pid_t pid, user_regs_struct *regs, Outcome *out) {
  int status = 0;
  for (int stops = 0;; ++stops) {
    waitpid(pid, &status, 0);
    if (!WIFSTOPPED(status) || stops > kMaxEntryStops) {
      out->what = "no-exec-stop";
      out->code = status;
      return false;
    }
    EXPECT_EQ(ptrace(PTRACE_GETREGS, pid, 0, regs), 0);
    if (regs->rip >= kStubTextStart && regs->rip < kStubTextEnd) return true;
    ptrace(PTRACE_CONT, pid, 0, 0);
  }
}

// Records a fault of the child at `stop` (SIGSEGV or SIGBUS).
void RecordFault(pid_t pid, int stop, Outcome *out) {
  siginfo_t info = {};
  user_regs_struct regs = {};
  ptrace(PTRACE_GETSIGINFO, pid, 0, &info);
  ptrace(PTRACE_GETREGS, pid, 0, &regs);
  out->what = "segv";
  out->code = stop;
  out->fault_addr = reinterpret_cast<uint64_t>(info.si_addr);
  out->fault_ip = regs.rip;
  out->fault_rsp = regs.rsp;
  std::ifstream maps("/proc/" + std::to_string(pid) + "/maps");
  std::string line;
  while (std::getline(maps, line)) out->maps += line + "\n";
}

// Lets the stub run, passing on the signals it gets, until it ends or stops
// at its SIGSTOP; the outcome says how.
void RunToEnd(pid_t pid, Outcome *out) {
  int status = 0;
  int sig = 0;
  for (int steps = 0; steps < kMaxSteps; ++steps) {
    ptrace(PTRACE_CONT, pid, 0, sig);
    sig = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) {
      out->what = "exited";
      out->code = WEXITSTATUS(status);
      return;
    }
    if (WIFSIGNALED(status)) {
      out->what = "signaled";
      out->code = WTERMSIG(status);
      return;
    }
    int stop = WSTOPSIG(status);
    if (stop == SIGSTOP) {
      out->what = "stopped";
      break;
    }
    if (stop == SIGSEGV || stop == SIGBUS) {
      RecordFault(pid, stop, out);
      break;
    }
    sig = stop;
  }
  if (out->what.empty()) out->what = "no-end-state";
  kill(pid, SIGKILL);
  waitpid(pid, &status, 0);
}

Outcome RunStub(const std::string &path) {
  int exe = StubImage(path);
  int code_fd = Memfd("code", kCodeBytes);
  int data_fd = Memfd("data", kDataBytes);
  int pipefd[2];
  EXPECT_EQ(pipe(pipefd), 0);
  pid_t pid = StartTraced(exe, pipefd[0]);
  close(pipefd[0]);
  Outcome out;
  user_regs_struct regs = {};
  if (!RunToEntry(pid, &regs, &out)) return out;
  out.entry_rsp = regs.rsp;
  // The stub moves rsp down by the range's size (the original) and keeps its
  // frame within kFrameBytes below it: cover the pages that frame is in.
  uint64_t frame_low = regs.rsp - kStubRangeBytes - kFrameBytes;
  uint64_t start = (frame_low & ~(kPageBytes - 1)) - kPageBytes;
  InitData init = {};
  init.seccomp = 0;
  init.stub_start = start;
  init.stub_code_fd = code_fd;
  init.stub_data_fd = data_fd;
  init.signal_handler = start;
  out.start = start;
  EXPECT_EQ(write(pipefd[1], &init, sizeof init),
            static_cast<ssize_t>(sizeof init));
  close(pipefd[1]);
  RunToEnd(pid, &out);
  return out;
}

// What the test's own environment holds for `name` (BUILD.bazel's env).
std::string Variable(std::string_view name) {
  absl::StatusOr<dcfs::testonly::Environment> environment =
      dcfs::testonly::EnvironmentOfThisProcess();
  EXPECT_TRUE(environment.ok()) << environment.status();
  if (!environment.ok()) return "";
  std::optional<std::string> value = environment->Get(name);
  EXPECT_TRUE(value.has_value()) << name << " is not in the environment";
  return value.value_or("");
}

// The stub of the UML kernel this repository builds (:uml_6_18_stub_exe).
// Whatever the host's randomization puts the exec stack, real_init must reach
// its end: a stub that keeps using the exec stack has its init_data replaced
// by its own mapping when that stack lies in the range, and exits 11 or 12.
TEST(StubStack, TheStubDoesNotDependOnWhereExecPutsItsStack) {
  std::string stub = Variable("STUB_EXE");
  ASSERT_FALSE(stub.empty());
  Outcome o = RunStub(stub);
  EXPECT_EQ(o.what, "stopped") << Describe(o);
}

}  // namespace
