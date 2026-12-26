// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The .deb files of a set, over a small MODULE.bazel.lock written here.
#include "third_party/debian/debs_lock.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// The repository of a package: `name` is the rest of its target_name.
std::string Deb(std::string_view name, std::string_view file,
                std::string_view depends_on) {
  return absl::StrCat(R"(,"r_)", name, R"(":{"repoRuleId":)",
                      R"("@@r//apt/private:deb_import.bzl%deb_import",)",
                      R"("attributes":{"target_name":"trixie-)", name,
                      R"(","urls":["https://example.org/pool/)", file,
                      R"("],"sha256":"sum-of-)", file, R"(","depends_on":[)",
                      depends_on, "]}}");
}

// A lock whose set `small` names `a`, which depends on `b`, which depends on
// `a` again and on `c`. `d` is another set's.
std::string Lock() {
  std::string content = R"({"dependency_sets":{"small":{"sets":{"amd64":)"
                        R"({"/trixie/a:amd64":"1:2.0-3+b1"}}}}})";
  return absl::StrCat(
      R"({"moduleExtensions":{"@@rules_distroless+//apt:extensions.bzl%apt":)",
      R"({"general":{"generatedRepoSpecs":{"small":{"repoRuleId":)",
      R"("@@r//apt/private:t.bzl%translate_dependency_set","attributes":{"lock_content":")",
      absl::StrReplaceAll(content, {{"\"", "\\\""}}), R"("}})",
      Deb("a-amd64-1-2.0-3-b1", "a.deb", R"("/trixie/b:amd64=1.0~rc1")"),
      Deb("b-amd64-1.0-rc1", "b.deb",
          R"("/trixie/a:amd64=1:2.0-3+b1","/trixie/c:amd64=3")"),
      Deb("c-amd64-3", "c.deb", ""), Deb("d-amd64-4", "d.deb", ""), "}}}}}");
}

TEST(DebsLockTest, ASetIsWhatItNamesAndAllItNeeds) {
  EXPECT_THAT(LockedDebs(Lock(), "small"),
              IsOkAndHolds("a.deb sum-of-a.deb\n"
                           "b.deb sum-of-b.deb\n"
                           "c.deb sum-of-c.deb\n"));
}

TEST(DebsLockTest, APackageThatNothingFetchesIsAnError) {
  std::string lock = absl::StrReplaceAll(Lock(), {{"trixie-c-", "trixie-x-"}});
  EXPECT_THAT(LockedDebs(lock, "small"),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("the package trixie-c-amd64-3")));
}

TEST(DebsLockTest, AnUnknownSetIsAnError) {
  EXPECT_THAT(
      LockedDebs(Lock(), "large"),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("dependency set large")));
}

TEST(DebsLockTest, ASetThatNamesNoPackageIsAnError) {
  std::string lock = absl::StrReplaceAll(
      Lock(), {{R"(\"/trixie/a:amd64\":\"1:2.0-3+b1\")", ""}});
  EXPECT_THAT(LockedDebs(lock, "small"),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("no package")));
}

// The text of the lock that Lock() has for its sets.
constexpr std::string_view kPinned =
    R"({"dependency_sets":{"small":{"sets":{"amd64":)"
    R"({"/trixie/a:amd64":"1:2.0-3+b1"}}}}})"
    "\n";

// Lock() with a second set, `more`, of the content `content`.
std::string LockOfTwoSets(std::string_view content) {
  return absl::StrReplaceAll(
      Lock(),
      {{R"({"small":{)",
        absl::StrCat(
            R"({"more":{"repoRuleId":"@@r//apt/private:t.bzl)",
            R"(%translate_dependency_set","attributes":{"lock_content":")",
            absl::StrReplaceAll(content, {{"\"", "\\\""}, {"\n", ""}}),
            R"("}},"small":{)")}});
}

TEST(DebsLockTest, ThePinnedPackagesAreWhatTheResolverRecorded) {
  EXPECT_THAT(PinnedPackages(Lock()), IsOkAndHolds(kPinned));
  EXPECT_THAT(PinnedPackages(LockOfTwoSets(kPinned)), IsOkAndHolds(kPinned));
}

TEST(DebsLockTest, SetsThatWereResolvedApartAreAnError) {
  EXPECT_THAT(PinnedPackages(LockOfTwoSets("{}")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("resolved apart")));
}

TEST(DebsLockTest, ALockWithoutASetPinsNothing) {
  std::string lock =
      absl::StrReplaceAll(Lock(), {{"%translate_dependency_set", "%other"}});
  EXPECT_THAT(PinnedPackages(lock), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(PinnedPackages("{}"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The command prints the lines, and nothing but an error without them.
TEST(DebsLockTest, TheCommandPrintsTheLines) {
  std::string command = ScriptPathFromEnv("LOCK_DEBS");
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("command"));
  std::string path = absl::StrCat(directory, "/MODULE.bazel.lock");
  ASSERT_THAT(ScriptWriteFile(path, Lock()), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome printed,
                       RunScript(command, {path, "small"}));
  EXPECT_EQ(printed.exit_code, 0) << printed.output;
  EXPECT_THAT(LockedDebs(Lock(), "small"), IsOkAndHolds(printed.output));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome pinned, RunScript(command, {path}));
  EXPECT_EQ(pinned.exit_code, 0) << pinned.output;
  EXPECT_EQ(pinned.output, kPinned);
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{}, std::vector<std::string>{path, "large"},
        std::vector<std::string>{absl::StrCat(path, ".absent"), "small"}}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome refused, RunScript(command, args));
    EXPECT_EQ(refused.exit_code, 2) << refused.output;
  }
}

TEST(DebsLockTest, AFieldOfAnotherShapeIsAnError) {
  std::string good = Lock();
  for (std::string_view field :
       {"urls", "sha256", "depends_on", "target_name", "repoRuleId",
        "attributes", "generatedRepoSpecs", "dependency_sets"}) {
    std::string lock = absl::StrReplaceAll(good, {{field, "other"}});
    EXPECT_THAT(LockedDebs(lock, "small"),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << field;
  }
  std::string two_urls = absl::StrReplaceAll(
      good, {{R"(pool/a.deb")", R"(pool/a.deb","https://example.org/z")"}});
  EXPECT_THAT(LockedDebs(two_urls, "small"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("2 urls, not one")));
  for (std::string_view value :
       {R"(["https://example.org/pool/a.deb"])",
        R"(["/trixie/b:amd64=1.0~rc1"])", R"(\"1:2.0-3+b1\")"}) {
    std::string lock = absl::StrReplaceAll(
        good, {{value, value.starts_with('[') ? "[1]" : "1"}});
    EXPECT_THAT(LockedDebs(lock, "small"),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << value;
  }
}

}  // namespace
}  // namespace dcfs
