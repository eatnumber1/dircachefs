// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the dump of a hung UML guest (uml_mconsole.h): the bytes of an
// mconsole request, the limit, what the dump must hold, and that the requests
// reach a socket at the management console's place.
#include "test/qemu/uml_mconsole.h"

#include <fcntl.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// struct mconsole_request (uml_mconsole.cc): three 32-bit words, then at most
// 512 bytes of command.
constexpr std::size_t kHeaderWords = 3;
constexpr std::size_t kHeaderBytes = kHeaderWords * sizeof(std::uint32_t);
constexpr std::size_t kMaxCommandBytes = 512;
constexpr std::size_t kMaxRequestBytes = kHeaderBytes + kMaxCommandBytes;
constexpr mode_t kDirectoryMode = 0700;
constexpr int kLongPathLevels = 3;
constexpr std::size_t kLongPathName = 50;
constexpr std::size_t kLongPathBytes = 150;
constexpr std::uint32_t kMagic = 0xcafebabe;
constexpr std::uint32_t kVersion = 2;
constexpr std::string_view kCommand = "sysrq t";

TEST(UmlMconsoleTest, RequestIsTheKernelsStruct) {
  std::string request = UmlMconsoleRequest(kCommand);
  ASSERT_EQ(request.size(), kHeaderBytes + kCommand.size());
  std::array<char, kHeaderWords * sizeof(std::uint32_t)> raw = {};
  std::ranges::copy(std::string_view(request).substr(0, raw.size()),
                    raw.begin());
  auto header = std::bit_cast<std::array<std::uint32_t, kHeaderWords>>(raw);
  EXPECT_EQ(header[0], kMagic);
  EXPECT_EQ(header[1], kVersion);
  EXPECT_EQ(header[2], kCommand.size());
  EXPECT_EQ(request.substr(kHeaderBytes), kCommand);
}

TEST(UmlMconsoleTest, DumpAsksForTheBlockedAndEveryTaskThenTheEndLine) {
  EXPECT_THAT(UmlDumpRequests(),
              ElementsAre("sysrq 9", "sysrq w", "sysrq t",
                          absl::StrCat("log ", kUmlDumpEndLine, "\n")));
}

TEST(UmlMconsoleTest, TheKernelPutsTheSocketWhereTheRunnerLooks) {
  EXPECT_THAT(UmlMconsoleWords(), ElementsAre("uml_dir=.", "umid=mc"));
}

TEST(UmlMconsoleTest, DumpIsCompleteWithHeadersATaskATraceAndTheEnd) {
  UmlHangDump dump;
  EXPECT_THAT(dump.Problem(), HasSubstr("blocked-task header"));
  EXPECT_FALSE(dump.Ended());
  for (std::string_view line :
       {"sysrq: Show Blocked State", "sysrq: Show State",
        "task:sysrq_hang_gues state:S stack:0 pid:42", "Call Trace:"}) {
    dump.Feed(line);
  }
  EXPECT_EQ(dump.Problem(), "the dump lacks its end line");
  EXPECT_FALSE(dump.Ended());
  dump.Feed(std::string(kUmlDumpEndLine));
  EXPECT_TRUE(dump.Ended());
  EXPECT_THAT(dump.Problem(), IsEmpty());
}

TEST(UmlMconsoleTest, DumpNamesWhatIsMissing) {
  UmlHangDump dump;
  dump.Feed("sysrq: Show Blocked State");
  dump.Feed("Call Trace:");
  EXPECT_EQ(dump.Problem(),
            "the dump lacks the all-task header, a task line, its end line");
}

// What a hang test says the dump must name (--expect-dump): a pattern, found
// anywhere in a line.
TEST(UmlMconsoleTest, DumpNamesAWantedLineOrSaysItIsMissing) {
  UmlHangDump dump;
  dump.Expect("tt: [0-9]+ syscalls .* ret=-2$");
  for (std::string_view line :
       {"sysrq: Show Blocked State", "sysrq: Show State", "task:a pid:4",
        "Call Trace:",
        "tt: 12 syscalls since the last step, last nr=21 ret=0"}) {
    dump.Feed(line);
  }
  dump.Feed(std::string(kUmlDumpEndLine));
  EXPECT_EQ(dump.Problem(),
            "the dump lacks a line matching tt: [0-9]+ syscalls .* ret=-2$");
  dump.Feed(
      "[  1.0] tt: 90000 syscalls since the last step, last nr=21 ret=-2");
  EXPECT_THAT(dump.Problem(), IsEmpty());
}

TEST(UmlMconsoleTest, SendsTheRequestsToTheSocketOfTheConsole) {
  // A directory of over 150 bytes, more than a Unix socket's path holds (108):
  // the console is reached by the directory's descriptor.
  std::string directory = ::testing::TempDir();
  for (int level = 0; level < kLongPathLevels; ++level) {
    absl::StrAppend(&directory, "/", std::string(kLongPathName, 'd'));
    ASSERT_THAT(syscalls::mkdir(directory, kDirectoryMode), IsOk());
  }
  ASSERT_GT(directory.size(), kLongPathBytes);
  ASSERT_THAT(syscalls::mkdir(directory + "/mc", kDirectoryMode), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       syscalls::open(directory, O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor server,
      BindUnixDatagram(absl::StrCat(ProcFdPath(held), "/mc/mconsole")));

  ASSERT_THAT(SendUmlDump(directory), IsOk());

  std::vector<std::string> commands;
  for (std::size_t index = 0; index < UmlDumpRequests().size(); ++index) {
    std::array<char, kMaxRequestBytes> buffer = {};
    ASSERT_OK_AND_ASSIGN(std::size_t count,
                         syscalls::read(server, buffer.data(), buffer.size()));
    ASSERT_GE(count, kHeaderBytes);
    std::span<const char> command = std::span<const char>(buffer).subspan(
        kHeaderBytes, count - kHeaderBytes);
    commands.emplace_back(command.begin(), command.end());
  }
  EXPECT_EQ(commands, UmlDumpRequests());
}

TEST(UmlMconsoleTest, NoConsoleIsAnErrorNamingTheDirectory) {
  std::string directory = absl::StrCat(::testing::TempDir(), "/no_console");
  ASSERT_THAT(syscalls::mkdir(directory, kDirectoryMode), IsOk());
  EXPECT_THAT(SendUmlDump(directory), StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
