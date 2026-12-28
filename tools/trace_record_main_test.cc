// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The exit contract of the action that records a trace test's guest
// (tools/trace_record_main.cc): 0 and two files for a guest that passed, 1 for
// one that failed and 2 when there is no recording, both without a file, so
// that Bazel keeps nothing of it. The guest is a shell, which writes what a
// guest's launcher would. No proof: what is asked is what a program that runs
// leaves (its exit status, its output and its files), and crux runs no program.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr char kTool[] = "/test/data/trace_record_static";
constexpr char kLogALine[] =
    "echo noise DCFS-TRACE t 1 {} >$TEST_UNDECLARED_OUTPUTS_DIR/serial.log";

class TraceRecordMainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, MakeTempDirectory(testing::TempDir(), "rec."));
  }
  void TearDown() override { RemoveAll(work_); }

  std::string Path(std::string_view name) const {
    return absl::StrCat(work_, "/", name);
  }

  // The tool with its two outputs in the test's directory, where it runs too.
  absl::StatusOr<ProgramRun> Record(const std::string &kind,
                                    const std::string &guest) const {
    return Tool({kind, "serial", "traces", "/bin/sh", "-c", guest}, work_);
  }

  static absl::StatusOr<ProgramRun> Tool(std::vector<std::string> args,
                                         const std::string &directory) {
    args.insert(args.begin(), kTool);
    return RunProgram(kTool, args, Capture::kOutput, {.directory = directory});
  }

  void ExpectNoFile() const {
    for (std::string_view name : {"serial", "traces"}) {
      EXPECT_THAT(ReadFileToString(Path(name)),
                  StatusIs(absl::StatusCode::kNotFound))
          << name;
    }
  }

  std::string work_;
};

// The wait status of a program that exited with `code`.
constexpr int Exited(int code) {
  constexpr int kStatusByte = 8;
  return code << kStatusByte;
}

TEST_F(TraceRecordMainTest, AGuestThatPassedLeavesItsLogAndItsTraces) {
  ASSERT_OK_AND_ASSIGN(ProgramRun qemu, Record("qemu", kLogALine));
  EXPECT_EQ(qemu.wait_status, 0) << qemu.output;
  EXPECT_THAT(ReadFileToString(Path("serial")),
              IsOkAndHolds("noise DCFS-TRACE t 1 {}\n"));
  EXPECT_THAT(ReadFileToString(Path("traces")),
              IsOkAndHolds("DCFS-TRACE t 1 {}\n"));
  ASSERT_OK_AND_ASSIGN(ProgramRun uml,
                       Record("uml", "echo x DCFS-TRACE u 1 {}"));
  EXPECT_EQ(uml.wait_status, 0) << uml.output;
  EXPECT_THAT(ReadFileToString(Path("traces")),
              IsOkAndHolds("DCFS-TRACE u 1 {}\n"));
}

TEST_F(TraceRecordMainTest, AGuestThatFailedFailsTheActionAndLeavesNoFile) {
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      Record("qemu", absl::StrCat(kLogALine, "; echo panic; exit 3")));
  EXPECT_EQ(run.wait_status, Exited(1));
  EXPECT_EQ(run.output,
            "panic\ntrace_validate: FAIL: the guest run failed (exit status "
            "3)\n");
  ExpectNoFile();
}

TEST_F(TraceRecordMainTest, WithoutARecordingItExitsTwo) {
  // A guest that left no log.
  ASSERT_OK_AND_ASSIGN(ProgramRun run, Record("qemu", "exit 0"));
  EXPECT_EQ(run.wait_status, Exited(2));
  EXPECT_THAT(run.output, HasSubstr("serial.log"));
  ExpectNoFile();
  // No guest, or no kind of one.
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{"qemu", "serial", "traces"},
        std::vector<std::string>{"kvm", "serial", "traces", "/bin/sh"}}) {
    ASSERT_OK_AND_ASSIGN(run, Tool(args, work_));
    EXPECT_EQ(run.wait_status, Exited(2));
    EXPECT_THAT(run.output, HasSubstr("usage: trace_record"));
  }
  // An output that cannot be written, each of the two.
  for (const std::vector<std::string> &outputs :
       {std::vector<std::string>{"none/serial", "traces"},
        std::vector<std::string>{"serial", "none/traces"}}) {
    ASSERT_OK_AND_ASSIGN(
        run, Tool({"uml", outputs[0], outputs[1], "/bin/true"}, work_));
    EXPECT_EQ(run.wait_status, Exited(2));
    EXPECT_THAT(run.output, HasSubstr("none/"));
  }
  // A directory that takes no file, and one that is gone.
  ASSERT_OK_AND_ASSIGN(run,
                       Tool({"uml", "serial", "traces", "/bin/true"}, "/proc"));
  EXPECT_EQ(run.wait_status, Exited(2)) << run.output;
  std::string gone = Path("gone");
  ASSERT_THAT(MakeDirectory(gone), IsOk());
  std::vector<std::string> in_no_directory = {
      "/bin/sh", "-c",
      absl::StrCat("rmdir ", gone, "; exec ", kTool,
                   " uml serial traces /bin/true")};
  ASSERT_OK_AND_ASSIGN(run, RunProgram("/bin/sh", in_no_directory,
                                       Capture::kOutput, {.directory = gone}));
  EXPECT_EQ(run.wait_status, Exited(2)) << run.output;
}

}  // namespace
}  // namespace dcfs
