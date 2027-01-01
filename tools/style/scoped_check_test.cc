// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/scoped_check.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

std::string Rules(std::string_view expression) {
  return absl::StrCat("kind(\"cc_(library|binary|test) rule\", ", expression,
                      ")");
}

std::string Owners(std::string_view file) {
  return Rules(absl::StrCat("same_pkg_direct_rdeps(", file, ")"));
}

class PlanCheckTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(workspace_,
                         MakeTempDirectory(::testing::TempDir(), "plan"));
    for (std::string_view directory : {"dcfs", "dcfs/sub", "dcfs/deep"}) {
      ASSERT_THAT(MakeDirectory(absl::StrCat(workspace_, "/", directory)),
                  IsOk());
    }
    for (std::string_view path :
         {"BUILD.bazel", "README.md", "dcfs/BUILD.bazel", "dcfs/a.cc",
          "dcfs/a.h", "dcfs/b.cc", "dcfs/hdr.h", "dcfs/sub/BUILD",
          "dcfs/sub/c.cc", "dcfs/deep/d.cc"}) {
      ASSERT_THAT(WriteStringToFile(absl::StrCat(workspace_, "/", path), ""),
                  IsOk());
    }
  }

  absl::StatusOr<CheckPlan> Plan(const std::vector<std::string> &args) {
    return PlanCheck(args, workspace_, [this](std::string_view expression) {
      return absl::StatusOr<std::vector<std::string>>(labels_[expression]);
    });
  }

  std::string workspace_;
  // What `bazel query` answers.
  absl::flat_hash_map<std::string, std::vector<std::string>> labels_ = {
      {Owners("//dcfs:a.cc"), {"//dcfs:a"}},
      {Owners("//dcfs:a.h"), {"//dcfs:a"}},
      {Owners("//dcfs:b.cc"), {"//dcfs:a"}},
      {Owners("//dcfs:hdr.h"), {"//dcfs:hdr"}},
      {Owners("//dcfs:deep/d.cc"), {"//dcfs:d"}},
      {Owners("//dcfs/sub:c.cc"), {"//dcfs/sub:c_variant", "//dcfs/sub:c"}},
      {Rules("//dcfs:a"), {"//dcfs:a"}},
      {"labels(srcs, //dcfs:a)",
       {"//dcfs:a.cc", "//dcfs:b.cc", "//dcfs:table.inc", "@absl//x:y.cc"}},
      {"labels(hdrs, //dcfs:a)", {"//dcfs:a.h"}},
      {"labels(hdrs, //dcfs:hdr)", {"//dcfs:hdr.h"}},
      {"labels(srcs, //dcfs/sub:c)", {"//dcfs/sub:c.cc"}},
      {"labels(srcs, //dcfs:d)", {"//dcfs:deep/d.cc"}},
  };
};

TranslationUnit Unit(std::string_view target, std::string_view path) {
  return {.target = std::string(target), .path = std::string(path)};
}

TEST_F(PlanCheckTest, ASourceFileRunsItsOwnUnitAlone) {
  ASSERT_OK_AND_ASSIGN(CheckPlan plan, Plan({"dcfs/a.cc"}));
  EXPECT_THAT(plan.targets, ElementsAre("//dcfs:a"));
  EXPECT_THAT(plan.units, ElementsAre(Unit("//dcfs:a", "dcfs/a.cc")));
  EXPECT_THAT(plan.scope, ElementsAre("dcfs/a.cc"));
}

TEST_F(PlanCheckTest, AHeaderRunsTheUnitsOfItsTarget) {
  ASSERT_OK_AND_ASSIGN(CheckPlan plan, Plan({"dcfs/a.h"}));
  EXPECT_THAT(plan.units, ElementsAre(Unit("//dcfs:a", "dcfs/a.cc"),
                                      Unit("//dcfs:a", "dcfs/b.cc")));
  EXPECT_THAT(plan.scope, ElementsAre("dcfs/a.h"));
}

TEST_F(PlanCheckTest, TheHeaderOfATargetWithNoSourceIsItsOwnUnit) {
  ASSERT_OK_AND_ASSIGN(CheckPlan plan, Plan({"dcfs/hdr.h"}));
  EXPECT_THAT(plan.units, ElementsAre(Unit("//dcfs:hdr", "dcfs/hdr.h")));
}

TEST_F(PlanCheckTest, ATargetRunsEveryUnitAndJudgesEveryFile) {
  ASSERT_OK_AND_ASSIGN(CheckPlan plan, Plan({"//dcfs:a"}));
  EXPECT_THAT(plan.units, ElementsAre(Unit("//dcfs:a", "dcfs/a.cc"),
                                      Unit("//dcfs:a", "dcfs/b.cc")));
  EXPECT_THAT(plan.scope, ElementsAre("dcfs/a.cc", "dcfs/a.h", "dcfs/b.cc"));
}

TEST_F(PlanCheckTest, AFileIsOfTheNearestPackage) {
  ASSERT_OK_AND_ASSIGN(CheckPlan plan,
                       Plan({"dcfs/sub/c.cc", "dcfs/deep/d.cc"}));
  EXPECT_THAT(plan.targets, ElementsAre("//dcfs/sub:c", "//dcfs:d"));
}

TEST_F(PlanCheckTest, NothingIsRunTwice) {
  ASSERT_OK_AND_ASSIGN(CheckPlan plan,
                       Plan({"dcfs/a.cc", "//dcfs:a", "dcfs/b.cc"}));
  EXPECT_THAT(plan.targets, ElementsAre("//dcfs:a"));
  EXPECT_THAT(plan.units, ElementsAre(Unit("//dcfs:a", "dcfs/a.cc"),
                                      Unit("//dcfs:a", "dcfs/b.cc")));
}

TEST_F(PlanCheckTest, RefusesWhatItCannotPlan) {
  EXPECT_THAT(Plan({"README.md"}),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("README.md: no C++ target lists it")));
  EXPECT_THAT(Plan({"dcfs/nope.cc"}),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("dcfs/nope.cc: not a file")));
  EXPECT_THAT(Plan({"dcfs/sub"}), StatusIs(absl::StatusCode::kNotFound,
                                           HasSubstr("dcfs/sub: not a file")));
  EXPECT_THAT(Plan({"//dcfs:data"}),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("//dcfs:data: no C++ target")));
  EXPECT_THAT(Plan({}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("usage")));
}

TEST_F(PlanCheckTest, AFileOfNoPackageIsRefused) {
  ASSERT_OK_AND_ASSIGN(workspace_,
                       MakeTempDirectory(::testing::TempDir(), "bare"));
  ASSERT_THAT(WriteStringToFile(absl::StrCat(workspace_, "/a.cc"), ""), IsOk());
  EXPECT_THAT(Plan({"a.cc"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("a.cc: no BUILD file above it")));
}

TEST_F(PlanCheckTest, AQueryThatFailsIsAnError) {
  for (std::string_view arg : {"dcfs/a.cc", "//dcfs:a"}) {
    std::vector<std::string> args = {std::string(arg)};
    for (std::string_view failing : {"kind(", "labels(srcs", "labels(hdrs"}) {
      auto query = [&](std::string_view expression)
          -> absl::StatusOr<std::vector<std::string>> {
        if (expression.starts_with(failing)) {
          return InternalErrorBuilder() << "bazel ended";
        }
        return labels_[expression];
      };
      EXPECT_THAT(PlanCheck(args, workspace_, query),
                  StatusIs(absl::StatusCode::kInternal))
          << arg << " " << failing;
    }
  }
}

TEST(BuildArgumentsTest, AppliesTheAspectToTheTargets) {
  CheckPlan plan;
  plan.targets = {"//dcfs:a"};
  plan.units = {Unit("//dcfs:a", "dcfs/a.cc"), Unit("//dcfs:a", "dcfs/b.cc")};
  EXPECT_THAT(
      BuildArguments(plan),
      ElementsAre("build", "--remote_download_outputs=toplevel",
                  "--aspects=@bedrock//tools:style_checks.bzl%style_aspect",
                  "--aspects_parameters=tidy=yes",
                  "--output_groups=style_tu@dcfs/a.cc,style_tu@dcfs/b.cc",
                  "//dcfs:a"));
}

TEST(TidyOutputsTest, AreWhereTheAspectDeclaresThem) {
  std::vector<TranslationUnit> units = {Unit("//dcfs:a", "dcfs/a.cc"),
                                        Unit("//:root", "root.cc")};
  EXPECT_THAT(TidyOutputs("/b", units),
              ElementsAre("/b/dcfs/_style/a/dcfs/a.cc.tidy.txt",
                          "/b/_style/root/root.cc.tidy.txt"));
}

// A workspace whose tools/bazel is `program`.
absl::StatusOr<std::string> WorkspaceWith(std::string_view name,
                                          std::string_view program) {
  ASSIGN_OR_RETURN(std::string workspace, ScriptNewDirectory(name));
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat(workspace, "/tools")));
  RETURN_IF_ERROR(
      syscalls::symlink(program, absl::StrCat(workspace, "/tools/bazel")));
  return workspace;
}

TEST(RunBazelTest, RunsTheBazelOfTheWorkspace) {
  ASSERT_OK_AND_ASSIGN(std::string workspace,
                       WorkspaceWith("echo", "/bin/echo"));
  std::vector<std::string> args = {"info", "bazel-bin"};
  EXPECT_THAT(RunBazel(workspace, args, Capture::kStdout),
              IsOkAndHolds("info bazel-bin\n"));
}

TEST(RunBazelTest, ABazelThatFailsIsAnErrorAndNoAnswer) {
  ASSERT_OK_AND_ASSIGN(std::string fails, WorkspaceWith("false", "/bin/false"));
  EXPECT_THAT(RunBazel(fails, {}, Capture::kStdout),
              StatusIs(absl::StatusCode::kInternal));
  ASSERT_OK_AND_ASSIGN(std::string shell, WorkspaceWith("sh", "/bin/sh"));
  std::vector<std::string> killed = {"-c", "kill -KILL $$"};
  EXPECT_THAT(RunBazel(shell, killed, Capture::kStdout),
              StatusIs(absl::StatusCode::kInternal));
  EXPECT_FALSE(RunBazel("/no/such", {}, Capture::kStdout).ok());
}

}  // namespace
}  // namespace dcfs
