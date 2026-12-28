// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CI's coverage job over a host whose Bazel answers from a table and whose
// files are in memory.
#include "tools/ci_coverage.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_test_driver.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::string_view kReportPath =
    "/base/out/_coverage/_coverage_report.dat";
constexpr std::string_view kProofsPath =
    "/base/bin/tools/parser_proof/reached_lines.txt";
constexpr std::string_view kLcov = "ci-coverage/coverage.lcov";
constexpr std::string_view kGateText = "ci-coverage/gate.txt";

// 90% of the lines and 50% of the branches.
std::string Record(std::string_view file) {
  return absl::StrCat("SF:", file,
                      "\nLH:9\nLF:10\nBRF:10\nBRH:5\nend_of_record\n");
}

// Of every file the job asks for.
std::string GoodReport() {
  return absl::StrCat(Record("dcfs/hidden_names.cc"),
                      Record("dcfs/metadata_cache.cc"), Record("dcfs/main.cc"));
}

class FakeHost : public CiHost {
 public:
  absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                      bool capture_stdout) override {
    std::string call = absl::StrJoin(argv, " ");
    calls.push_back(call);
    for (const auto &[part, result] : answers) {
      if (absl::StrContains(call, part)) return result;
    }
    EXPECT_FALSE(capture_stdout) << call;
    return CiProcessResult{};
  }
  absl::Status MakeDirectories(std::string_view path) override {
    directories.emplace_back(path);
    return directory_error;
  }
  absl::StatusOr<std::string> WriteTemporaryFile(std::string_view) override {
    return InternalErrorBuilder() << "no temporary file";
  }
  void RemoveFile(std::string_view) override {}
  absl::StatusOr<std::string> ReadFile(std::string_view path) override {
    auto found = files.find(path);
    if (found == files.end()) return NotFoundErrorBuilder() << path;
    return found->second;
  }
  absl::Status WriteFile(std::string_view path, std::string_view text,
                         OldText old_text) override {
    if (path == unwritable) return InternalErrorBuilder() << path;
    std::string &file = files[path];
    if (old_text == OldText::kReplaced) file.clear();
    file += text;
    return absl::OkStatus();
  }
  absl::Status KeepTestLogs(std::string_view label) override {
    kept.emplace_back(label);
    return absl::OkStatus();
  }
  std::string AcceleratorLine() override { return "accelerator: fake"; }
  void Out(std::string_view text) override { out += text; }
  void Err(std::string_view text) override { err += text; }

  // What a command that holds the text ends with; any other passes.
  absl::btree_map<std::string, absl::StatusOr<CiProcessResult>> answers = {
      {" info output_base", CiProcessResult{.output = "/base\n"}},
      {" info output_path", CiProcessResult{.output = "/base/out\n"}},
      {" info bazel-bin", CiProcessResult{.output = "/base/bin\n"}}};
  absl::btree_map<std::string, std::string, std::less<>> files = {
      {std::string(kReportPath), GoodReport()},
      {std::string(kProofsPath), ""},
      {"dcfs/coverage_baseline.txt", "lines 90.00\nbranches 50.00\n"},
      {"summary.md", "before\n"}};
  absl::Status directory_error = absl::OkStatus();
  std::string unwritable;

  std::vector<std::string> calls;
  std::vector<std::string> directories;
  std::vector<std::string> kept;
  std::string out;
  std::string err;
};

class CiCoverageTest : public ::testing::Test {
 protected:
  int Drive(const CiEnvironment &environment = {.kvm = true}) {
    std::vector<std::string> args = {"--test_size_filters=small,medium"};
    return DriveCiCoverage(args, environment, host_);
  }

  FakeHost host_;
};

TEST_F(CiCoverageTest, AReportThatPassesIsPublished) {
  host_.files[kReportPath] += "SF:dcfs/a_test.cc\nLH:0\nLF:0\nend_of_record\n" +
                              Record("third_party/b.cc");
  EXPECT_EQ(Drive(), 0) << host_.err;
  EXPECT_THAT(host_.calls,
              ElementsAre("tools/bazel info "
                          "output_base",
                          "tools/bazel "
                          "--output_base=/base coverage --keep_going "
                          "--build_tests_only --test_size_filters=small,medium "
                          "-- //...",
                          "tools/bazel "
                          "--output_base=/base info output_path",
                          "tools/bazel --output_base=/base build "
                          "--remote_download_outputs=toplevel "
                          "//tools/parser_proof:reached_lines",
                          "tools/bazel --output_base=/base info bazel-bin"));
  EXPECT_EQ(host_.files[kLcov], GoodReport());
  EXPECT_THAT(host_.files[kGateText],
              HasSubstr("coverage_gate.sh: dcfs: lines 27/30 = 90.00%"));
  EXPECT_THAT(host_.out,
              HasSubstr("coverage: 9 lines of dcfs/hidden_names.cc ran\n"));
  EXPECT_THAT(host_.out, HasSubstr(host_.files[kGateText]));
  EXPECT_EQ(host_.err, "accelerator: fake\n");
  EXPECT_THAT(host_.directories, ElementsAre("ci-coverage"));
  EXPECT_THAT(host_.kept, IsEmpty());
  EXPECT_EQ(host_.files["summary.md"], "before\n");
}

// 90% of the lines passes 90.00, and 9 of 10 with one more is 10 of 10. The
// branches of that line leave the report, and are no rise.
// No proof, and none tried: the job runs programs and reads files, here the
// fakes of the cases beside this one, for which crux has no stand-ins.
TEST_F(CiCoverageTest, ALineThatOnlyAProofRunsCounts) {
  host_.files[kReportPath] = GoodReport() +
                             "SF:dcfs/fork.cc\n"
                             "BRDA:7,0,0,-\nBRDA:7,0,1,-\nBRF:2\nBRH:0\n"
                             "DA:7,0\nDA:8,0\nLH:0\nLF:2\nend_of_record\n";
  host_.files["dcfs/fork.cc"] = "\n\n\n\n\n\n  if (a) b();\n}\n";
  host_.files[kProofsPath] = "reached dcfs/fork.cc:7\n";
  EXPECT_EQ(Drive(), 0) << host_.err;
  EXPECT_THAT(host_.files[kLcov],
              HasSubstr("SF:dcfs/fork.cc\nBRF:0\nBRH:0\nDA:7,1\nDA:8,1\n"
                        "LH:2\nLF:2\nend_of_record\n"));
  EXPECT_THAT(host_.files[kGateText], HasSubstr("lines 29/32 = 90.62%"));
  EXPECT_THAT(host_.out,
              HasSubstr("coverage: 2 lines that only proofs run are counted, "
                        "2 of their branches are left out\n"));
}

// Without them the lines of deleted tests would look like a loss.
// No proof, and none tried: the job runs programs and reads files, here the
// fakes of the cases beside this one, for which crux has no stand-ins.
TEST_F(CiCoverageTest, WithoutTheLinesOfTheProofsTheJobFails) {
  constexpr int kBuildFailed = 1;
  host_.answers[" build "] = CiProcessResult{.exit_code = kBuildFailed};
  EXPECT_EQ(Drive(), 1);
  EXPECT_THAT(host_.err, HasSubstr("reached_lines ended with 1"));
  EXPECT_FALSE(host_.files.contains(kLcov));
  // Nor does it pass with a text that is none.
  host_.answers.erase(" build ");
  host_.files[kProofsPath] = "dcfs/fork.cc\n";
  EXPECT_EQ(Drive(), 1);
  EXPECT_FALSE(host_.files.contains(kLcov));
}

TEST_F(CiCoverageTest, WithoutKvmTheLongTestsAreLeftOut) {
  EXPECT_EQ(Drive({}), 0) << host_.err;
  EXPECT_THAT(host_.calls[1],
              HasSubstr(" -- //... -//test/qemu:pjdfstest_test_xfs "
                        "-//test/qemu:pjdfstest_test_btrfs"));
}

TEST_F(CiCoverageTest, TheProfileIsWrittenWhereAsked) {
  EXPECT_EQ(Drive({.kvm = true, .profile = "p/c.json.gz"}), 0) << host_.err;
  EXPECT_THAT(host_.calls[1], HasSubstr(" --profile=p/c.json.gz "));
  EXPECT_THAT(host_.directories, ElementsAre("p", "ci-coverage"));
}

TEST_F(CiCoverageTest, AFailedTestFailsTheJobAndTheReportIsPublished) {
  constexpr int kTestsFailed = 3;
  host_.answers[" coverage "] = CiProcessResult{.exit_code = kTestsFailed};
  EXPECT_EQ(Drive(), kTestsFailed);
  EXPECT_EQ(host_.files[kLcov], GoodReport());
  EXPECT_THAT(host_.kept, ElementsAre("coverage"));
}

TEST_F(CiCoverageTest, ARiseIsAddedToTheSummary) {
  host_.files["dcfs/coverage_baseline.txt"] = "lines 80.00\nbranches 50.00\n";
  EXPECT_EQ(Drive({.kvm = true, .summary = "summary.md"}), 0) << host_.err;
  EXPECT_THAT(host_.files["summary.md"], HasSubstr("before\n"));
  EXPECT_THAT(host_.files["summary.md"], HasSubstr("90.00"));
  // Where there is no summary, only the output has it.
  EXPECT_EQ(Drive(), 0) << host_.err;
}

TEST_F(CiCoverageTest, CoverageBelowTheBaselineFails) {
  host_.files["dcfs/coverage_baseline.txt"] = "lines 95.00\nbranches 50.00\n";
  EXPECT_EQ(Drive(), 1);
  EXPECT_THAT(host_.err, HasSubstr("95.00"));
  // The report and the totals are published all the same.
  EXPECT_THAT(host_.files[kGateText], HasSubstr("= 90.00%"));
  EXPECT_THAT(host_.kept, ElementsAre("coverage"));
}

// The lines rose and the branches fell.
TEST_F(CiCoverageTest, ARiseIsAddedToTheSummaryOfAJobThatFails) {
  host_.files["dcfs/coverage_baseline.txt"] = "lines 80.00\nbranches 60.00\n";
  EXPECT_EQ(Drive({.kvm = true, .summary = "summary.md"}), 1);
  EXPECT_THAT(host_.err, HasSubstr("60.00"));
  EXPECT_THAT(host_.files["summary.md"], HasSubstr("90.00"));
}

// A harness that stopped shipping the guests' profiles.
TEST_F(CiCoverageTest, AReportWithoutHitsInAFileThatMustHaveThemFails) {
  for (std::string_view source :
       {"dcfs/hidden_names.cc", "dcfs/metadata_cache.cc", "dcfs/main.cc"}) {
    host_.files[kReportPath] =
        absl::StrReplaceAll(GoodReport(), {{Record(source), ""}});
    host_.err.clear();
    EXPECT_EQ(Drive(), 1);
    EXPECT_THAT(host_.err, HasSubstr(source));
  }
}

// The workflow judges the diff wherever there is a published report.
TEST_F(CiCoverageTest, AnEmptyReportFailsAndIsNotPublished) {
  host_.files[kReportPath] = "";
  EXPECT_EQ(Drive(), 1);
  EXPECT_THAT(host_.err, HasSubstr("the combined report is empty"));
  EXPECT_FALSE(host_.files.contains(kLcov));
}

TEST_F(CiCoverageTest, AMissingReportFails) {
  host_.files.erase(kReportPath);
  EXPECT_EQ(Drive(), 1);
  EXPECT_THAT(host_.err, HasSubstr(kReportPath));
  EXPECT_THAT(host_.kept, ElementsAre("coverage"));
}

// Each step of the job, made impossible, and what the job then says.
struct Fault {
  std::string_view name;
  std::string_view failing_call = {};
  std::string_view unwritable = {};
  std::string_view missing_file = {};
  std::string_view why;
};

class CiCoverageFaultTest : public CiCoverageTest,
                            public ::testing::WithParamInterface<Fault> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CiCoverageFaultTest, FailsTheJobAndIsSaid) {
  const Fault &fault = GetParam();
  if (!fault.failing_call.empty()) {
    host_.answers[std::string(fault.failing_call)] =
        absl::UnavailableError("no such program");
  }
  host_.unwritable = std::string(fault.unwritable);
  host_.files.erase(std::string(fault.missing_file));
  // Above the baseline, so that the summary is written too.
  if (host_.files.contains("dcfs/coverage_baseline.txt")) {
    host_.files["dcfs/coverage_baseline.txt"] = "lines 80.00\nbranches 50.00\n";
  }
  EXPECT_EQ(Drive({.kvm = true, .summary = "summary.md"}), 1);
  EXPECT_THAT(host_.err, HasSubstr("coverage: "));
  EXPECT_THAT(host_.err, HasSubstr(fault.why));
}
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Steps, CiCoverageFaultTest,
    ::testing::Values(
        Fault{.name = "output_base",
              .failing_call = " info output_base",
              .why = "no such program"},
        Fault{.name = "coverage",
              .failing_call = " coverage ",
              .why = "no such program"},
        Fault{.name = "output_path",
              .failing_call = " info output_path",
              .why = "no such program"},
        Fault{.name = "proofs",
              .failing_call = " build ",
              .why = "no such program"},
        Fault{.name = "bazel_bin",
              .failing_call = " info bazel-bin",
              .why = "no such program"},
        Fault{.name = "proofs_lines",
              .missing_file = kProofsPath,
              .why = kProofsPath},
        Fault{.name = "lcov", .unwritable = kLcov, .why = kLcov},
        Fault{.name = "gate_text", .unwritable = kGateText, .why = kGateText},
        Fault{
            .name = "summary", .unwritable = "summary.md", .why = "summary.md"},
        Fault{.name = "baseline",
              .missing_file = "dcfs/coverage_baseline.txt",
              .why = "coverage_baseline.txt"}),
    [](const ::testing::TestParamInfo<Fault> &fault) {
      return std::string(fault.param.name);
    });

TEST_F(CiCoverageTest, AnInfoThatEndsBadlyFailsTheJobBeforeTheTests) {
  host_.answers[" info output_base"] = CiProcessResult{.exit_code = 2};
  EXPECT_EQ(Drive(), 1);
  EXPECT_THAT(host_.err, HasSubstr("bazel info output_base ended with 2"));
  EXPECT_THAT(host_.calls, SizeIs(1));
}

TEST_F(CiCoverageTest, ADirectoryThatCannotBeMadeFailsTheJob) {
  host_.directory_error = absl::PermissionDeniedError("read-only");
  EXPECT_EQ(Drive(), 1);
  EXPECT_THAT(host_.err, HasSubstr("read-only"));
  EXPECT_EQ(Drive({.kvm = true, .profile = "p/c.json.gz"}), 1);
}

TEST_F(CiCoverageTest, ABaselineThatIsNoneFailsTheJob) {
  host_.files["dcfs/coverage_baseline.txt"] = "";
  EXPECT_EQ(Drive(), 1);
  EXPECT_THAT(host_.err, HasSubstr("the baseline has no"));
}

}  // namespace
}  // namespace dcfs
