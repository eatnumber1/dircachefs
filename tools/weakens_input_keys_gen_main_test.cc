// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's exit contract (tools/weakens_input_keys_gen_main.cc), run in
// a guest with files of its own.
#include <fcntl.h>
#include <sys/wait.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

constexpr char kTool[] = "/test/data/weakens_input_keys_gen_static";
constexpr char kTable[] = "/tmp/keys.txt";
// chosen: the usual file mode, rw-r--r--.
constexpr mode_t kFileMode = 0644;

absl::Status Write(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path,
                                 O_CREAT | O_TRUNC | O_WRONLY, kFileMode));
  return BackingWrite(fd, text.data(), text.size()).status();
}

// The tool's exit status and what it printed, for `arguments`.
struct Result {
  int exit_code;
  std::string output;
};

Result RunTool(const std::vector<std::string> &arguments) {
  std::vector<std::string> argv = {kTool};
  argv.insert(argv.end(), arguments.begin(), arguments.end());
  absl::StatusOr<ProgramRun> run = RunProgram(kTool, argv, Capture::kOutput);
  if (!run.ok()) return {.exit_code = -1, .output = run.status().ToString()};
  return {.exit_code = WEXITSTATUS(run->wait_status), .output = run->output};
}

TEST(WeakensInputKeysGenMain, ATableIsPrintedAsTheSourceOfItsArray) {
  ASSERT_THAT(Write(kTable, "stress_ops | grows | more is larger\n"), IsOk());
  Result result = RunTool({kTable});
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output,
              HasSubstr("{\"stress_ops\", InputDirection::kGrows},"));
}

TEST(WeakensInputKeysGenMain, ARefusedTableExitsOneWithItsRefusal) {
  ASSERT_THAT(Write(kTable, "stress_ops | shrinks | no\n"), IsOk());
  Result result = RunTool({kTable});
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_THAT(result.output, HasSubstr("neither `grows` nor `gains`; fix: "));
}

TEST(WeakensInputKeysGenMain, AMissingTableExitsOne) {
  Result result = RunTool({"/tmp/no-such-table"});
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_THAT(result.output, HasSubstr("weakens_input_keys_gen: "));
}

TEST(WeakensInputKeysGenMain, ATableThatCannotBeReadExitsOne) {
  Result result = RunTool({"/tmp"});  // a directory opens and fails to read
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_THAT(result.output, HasSubstr("weakens_input_keys_gen: "));
}

TEST(WeakensInputKeysGenMain, AWrongNumberOfArgumentsExitsTwoWithTheUsage) {
  Result result = RunTool({kTable, kTable});
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.output, HasSubstr("usage: weakens_input_keys_gen TABLE"));
}

}  // namespace
}  // namespace dcfs
