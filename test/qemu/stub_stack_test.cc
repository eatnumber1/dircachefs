// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the UML stub executable (arch/um/kernel/skas/stub_exe.c, as a
// kernel build embeds it) under ptrace with the range it will map over its
// own stack, by construction: it stops the stub at its entry, reads rsp, and
// feeds init_data (fd 0) with a stub_start whose three pages cover the stack
// the stub will use. A stub that keeps using the exec stack (the original,
// which only moves rsp down by the range's size) has its init_data replaced by
// the mapping and exits 11 or 12; one that is independent of where the exec
// stack lies reaches its SIGSTOP (the end of its init in ptrace mode).
#include <fcntl.h>
#include <linux/memfd.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace {

// struct stub_init_data of arch/um/include/shared/skas/stub-data.h (6.18).
struct InitData {
  int seccomp;
  unsigned long stub_start;
  int stub_code_fd;
  unsigned long stub_code_offset;
  int stub_data_fd;
  unsigned long stub_data_offset;
  unsigned long signal_handler;
  unsigned long signal_restorer;
};

struct Outcome {
  std::string what;  // "stopped", "exited", "signaled", "segv"
  int code = 0;
  unsigned long fault_addr = 0;
  unsigned long fault_ip = 0;
  unsigned long entry_rsp = 0;
  unsigned long fault_rsp = 0;
  unsigned long start = 0;
  std::string maps;
};

std::string Describe(const Outcome &o) {
  char buf[200];
  std::snprintf(buf, sizeof buf,
                "%s code=%d fault_addr=0x%lx fault_ip=0x%lx fault_rsp=0x%lx "
                "entry_rsp=0x%lx start=0x%lx\n",
                o.what.c_str(), o.code, o.fault_addr, o.fault_ip, o.fault_rsp,
                o.entry_rsp, o.start);
  return std::string(buf) + o.maps;
}

int Memfd(const char *name, size_t size) {
  const int fd = static_cast<int>(syscall(SYS_memfd_create, name, 0u));
  EXPECT_GE(fd, 0);
  if (size) EXPECT_EQ(ftruncate(fd, size), 0);
  return fd;
}

Outcome RunStub(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<char> image((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
  EXPECT_FALSE(image.empty()) << path;
  const int exe = static_cast<int>(syscall(SYS_memfd_create, "stub", 0u));
  EXPECT_EQ(write(exe, image.data(), image.size()),
            static_cast<ssize_t>(image.size()));
  const int code_fd = Memfd("code", 4096);
  const int data_fd = Memfd("data", 8192);
  int pipefd[2];
  EXPECT_EQ(pipe(pipefd), 0);

  const pid_t pid = fork();
  if (pid == 0) {
    ptrace(PTRACE_TRACEME, 0, 0, 0);
    dup2(pipefd[0], 0);
    close(pipefd[0]);
    close(pipefd[1]);
    char name[] = "uml-userspace";
    char *argv[] = {name, nullptr};
    syscall(SYS_execveat, exe, "", argv, nullptr, AT_EMPTY_PATH);
    _exit(127);
  }
  close(pipefd[0]);
  Outcome out;
  int status = 0;
  user_regs_struct regs;
  // Stops until the one at the stub's entry (the exec's SIGTRAP; a sandbox's
  // seccomp or other stops may come first).
  for (int stops = 0;; ++stops) {
    waitpid(pid, &status, 0);
    if (!WIFSTOPPED(status) || stops > 20) {
      out.what = "no-exec-stop";
      out.code = status;
      return out;
    }
    EXPECT_EQ(ptrace(PTRACE_GETREGS, pid, 0, &regs), 0);
    if (regs.rip >= 0x400000 && regs.rip < 0x401000) break;
    ptrace(PTRACE_CONT, pid, 0, 0);
  }
  out.entry_rsp = regs.rsp;
  // The stub moves rsp down by the range's size (the original) and keeps its
  // frame within 0x200 bytes below it: cover the pages that frame is in.
  const unsigned long frame_low = regs.rsp - 0x3000 - 0x200;
  const unsigned long start = (frame_low & ~0xfffUL) - 0x1000;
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

  int sig = 0;
  for (int steps = 0; steps < 50; ++steps) {
    ptrace(PTRACE_CONT, pid, 0, sig);
    sig = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) {
      out.what = "exited";
      out.code = WEXITSTATUS(status);
      return out;
    }
    if (WIFSIGNALED(status)) {
      out.what = "signaled";
      out.code = WTERMSIG(status);
      return out;
    }
    const int stop = WSTOPSIG(status);
    if (stop == SIGSTOP) {
      out.what = "stopped";
      kill(pid, SIGKILL);
      waitpid(pid, &status, 0);
      return out;
    }
    if (stop == SIGSEGV || stop == SIGBUS) {
      siginfo_t info;
      ptrace(PTRACE_GETSIGINFO, pid, 0, &info);
      ptrace(PTRACE_GETREGS, pid, 0, &regs);
      out.what = "segv";
      out.code = stop;
      out.fault_addr = reinterpret_cast<unsigned long>(info.si_addr);
      out.fault_ip = regs.rip;
      out.fault_rsp = regs.rsp;
      {
        std::ifstream maps("/proc/" + std::to_string(pid) + "/maps");
        std::string line;
        while (std::getline(maps, line)) out.maps += line + "\n";
      }
      kill(pid, SIGKILL);
      waitpid(pid, &status, 0);
      return out;
    }
    sig = stop;
  }
  kill(pid, SIGKILL);
  waitpid(pid, &status, 0);
  out.what = "no-end-state";
  return out;
}

// The stub of the UML kernel this repository builds (:uml_6_18_stub_exe).
// Whatever the host's randomization puts the exec stack, real_init must reach
// its end: a stub that keeps using the exec stack has its init_data replaced
// by its own mapping when that stack lies in the range, and exits 11 or 12.
TEST(StubStack, TheStubDoesNotDependOnWhereExecPutsItsStack) {
  const char *stub = getenv("STUB_EXE");
  ASSERT_NE(stub, nullptr);
  const Outcome o = RunStub(stub);
  EXPECT_EQ(o.what, "stopped") << Describe(o);
}

}  // namespace
