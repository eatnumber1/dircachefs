// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for a UML kernel that hangs (uml_runner_hang_test): it prints its
// test's gtest line and serves the management console's socket `mc/mconsole`
// of its working directory as the kernel does for the requests of
// uml_mconsole.h: it prints the lines the kernel prints for `sysrq 9`, `w` and
// `t`, and what `log` is given. The socket is bound before the first line, so
// a runner that has seen the line has a console to ask. With FAKE_UML_FINISH
// it ends as a passing guest at once; with FAKE_UML_SILENT it never answers;
// with FAKE_UML_PROGRESS a thread spins, so its CPU moves as a guest that
// still advances does, and the dump is answered all the same.
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr std::size_t kHeaderBytes = 12;
constexpr std::size_t kDatagramBytes = 1024;
constexpr mode_t kDirectoryMode = 0700;
constexpr std::string_view kLogPrefix = "log ";

void Say(const dcfs::BorrowedFd &out, std::string_view text) {
  std::string line = absl::StrCat(text, "\n");
  static_cast<void>(dcfs::syscalls::write(out.get(), line.data(), line.size()));
}

// What the kernel prints for `command`, one line to a call of Say.
void Answer(const dcfs::BorrowedFd &out, std::string_view command) {
  if (command == "sysrq 9") Say(out, "sysrq: Loglevel set to 9");
  if (command == "sysrq w") Say(out, "sysrq: Show Blocked State");
  if (command == "sysrq t") {
    Say(out, "sysrq: Show State");
    Say(out, "task:fake_hang state:S stack:0 pid:1");
    Say(out, "Call Trace:");
  }
  if (command.starts_with(kLogPrefix)) {
    command.remove_prefix(kLogPrefix.size());
    Say(out, command.substr(0, command.find('\n')));
  }
}

// Binds the management console's socket in the working directory.
absl::StatusOr<dcfs::FileDescriptor> BindConsole() {
  if (absl::Status made = dcfs::syscalls::mkdir("mc", kDirectoryMode);
      !made.ok()) {
    return made;
  }
  return dcfs::BindUnixDatagram("mc/mconsole");
}

// Never answers: the guest is blocked, and is killed.
absl::Status Silent() {
  while (true) {
    absl::Status paused = dcfs::syscalls::pause();
    if (!absl::IsAborted(paused) && !paused.ok()) return paused;
  }
}

// Answers the requests, for ever: the guest hangs, and is killed.
absl::Status Serve(const dcfs::FileDescriptor &socket) {
  dcfs::BorrowedFd out(1);
  while (true) {
    std::array<char, kDatagramBytes> datagram = {};
    absl::StatusOr<std::size_t> got =
        dcfs::syscalls::read(socket, datagram.data(), datagram.size());
    if (!got.ok()) return got.status();
    if (*got < kHeaderBytes) return absl::DataLossError("a short request");
    std::span<const char> request = std::span<const char>(datagram).subspan(
        kHeaderBytes, *got - kHeaderBytes);
    Answer(out, std::string_view(request.begin(), request.end()));
  }
}

// Burns CPU for ever: the guest's processes are advancing.
[[noreturn]] void Spin() {
  volatile std::uint64_t counter = 0;
  while (true) counter = counter + 1;
}

}  // namespace

int main() {
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  absl::StatusOr<dcfs::FileDescriptor> socket =
      environment.ok() ? BindConsole() : environment.status();
  dcfs::BorrowedFd out(1);
  Say(out, "[ RUN      ] FakeHang.WaitsToBeKilled");
  if (socket.ok() && environment->Get("FAKE_UML_FINISH").has_value()) {
    Say(out, "MEM total=1 used=1");
    Say(out, "DCFS-TEST-EXIT=0");
    return 0;
  }
  if (environment.ok() && environment->Get("FAKE_UML_PROGRESS").has_value()) {
    std::thread(Spin).detach();
  }
  absl::Status served = socket.status();
  if (socket.ok()) {
    served = environment->Get("FAKE_UML_SILENT").has_value() ? Silent()
                                                             : Serve(*socket);
  }
  absl::FPrintF(stderr, "fake_uml_console: %s\n", served.ToString());
  return 1;
}
