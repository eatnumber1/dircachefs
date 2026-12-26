// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_mconsole.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// struct mconsole_request (arch/um/drivers/mconsole.h): MCONSOLE_MAGIC,
// MCONSOLE_VERSION, the data's length, and the data (MCONSOLE_MAX_DATA, 512
// bytes at most; a shorter datagram is read as far as it goes), all in the
// host's byte order. The kernel refuses a command of 512 bytes or more.
constexpr std::uint32_t kMconsoleMagic = 0xcafebabe;
constexpr std::uint32_t kMconsoleVersion = 2;

// The management console's socket under the kernel's working directory:
// `uml_dir=.` and `umid=mc` (UmlMconsoleWords) make `mc/mconsole`.
constexpr std::string_view kSocketName = "mc/mconsole";

void Put(std::string *out, std::uint32_t value) {
  out->append(reinterpret_cast<const char *>(&value), sizeof value);
}

}  // namespace

std::vector<std::string> UmlMconsoleWords() { return {"uml_dir=.", "umid=mc"}; }

std::vector<std::string> UmlDumpRequests() {
  return {"sysrq 9", "sysrq w", "sysrq t",
          absl::StrCat("log ", kUmlDumpEndLine, "\n")};
}

std::string UmlMconsoleRequest(std::string_view command) {
  std::string request;
  Put(&request, kMconsoleMagic);
  Put(&request, kMconsoleVersion);
  Put(&request, static_cast<std::uint32_t>(command.size()));
  request.append(command);
  return request;
}

absl::Status SendUmlDump(std::string_view directory) {
  // The directory's own descriptor reaches the socket by a short path
  // however long the directory's is (a Unix socket's path holds under 108
  // bytes), and the runner's working directory stays what it is.
  absl::StatusOr<FileDescriptor> held =
      syscalls::open(directory, O_PATH | O_DIRECTORY);
  if (!held.ok()) return held.status();
  std::string path = absl::StrCat(ProcFdPath(*held), "/", kSocketName);
  absl::StatusOr<FileDescriptor> console = ConnectUnixDatagram(path);
  if (!console.ok()) return console.status();
  for (const std::string &command : UmlDumpRequests()) {
    std::string request = UmlMconsoleRequest(command);
    absl::StatusOr<std::size_t> sent =
        syscalls::send(*console, request.data(), request.size(), MSG_NOSIGNAL);
    if (!sent.ok()) return sent.status();
  }
  return absl::OkStatus();
}

void UmlHangDump::Feed(std::string_view line) {
  ended_ = ended_ || absl::StrContains(line, kUmlDumpEndLine);
  blocked_ = blocked_ || absl::StrContains(line, "sysrq: Show Blocked State");
  all_ = all_ || absl::StrContains(line, "sysrq: Show State");
  task_ = task_ || absl::StrContains(line, "task:");
  trace_ = trace_ || absl::StrContains(line, "Call Trace:");
  for (Wanted &wanted : wanted_) {
    wanted.seen = wanted.seen || RE2::PartialMatch(line, wanted.pattern);
  }
}

void UmlHangDump::Expect(std::string pattern) {
  if (pattern.empty()) return;
  wanted_.push_back({.pattern = std::move(pattern)});
}

std::string UmlHangDump::Problem() const {
  std::string missing;
  auto want = [&missing](bool seen, std::string_view what) {
    if (!seen) absl::StrAppend(&missing, missing.empty() ? "" : ", ", what);
  };
  want(blocked_, "the blocked-task header");
  want(all_, "the all-task header");
  want(task_, "a task line");
  want(trace_, "a call trace");
  want(ended_, "its end line");
  for (const Wanted &wanted : wanted_) {
    want(wanted.seen, absl::StrCat("a line matching ", wanted.pattern));
  }
  return missing.empty() ? "" : absl::StrCat("the dump lacks ", missing);
}

}  // namespace dcfs
