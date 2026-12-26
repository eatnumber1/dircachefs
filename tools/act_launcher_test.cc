// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of what `bazel run //third_party/act` starts (tools/act_launcher.h),
// and of the program around it (tools/act_launcher_main.cc) with programs that
// only say how they were started (tools/testonly/fake_act_tools_main.cc).
#include "tools/act_launcher.h"

#include <sys/stat.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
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
using ::testing::AllOf;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;

TEST(ParseActFilesTest, NeedsEachFileOnce) {
  EXPECT_THAT(ParseActFiles("act=a\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("missing key: image_file")));
  EXPECT_THAT(ParseActFiles("act=a\nact=b\nimage_file=i\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("repeated key: act")));
}

TEST(PathInManifestTest, IsTheRestOfTheLineWithTheWholeName) {
  constexpr std::string_view kManifest = "a/bc /x\na/b /y z\na/d \n";
  EXPECT_THAT(PathInManifest(kManifest, "a/b"), IsOkAndHolds("/y z"));
  for (std::string_view name : {"a", "a/d"}) {
    EXPECT_THAT(PathInManifest(kManifest, name),
                StatusIs(absl::StatusCode::kNotFound, HasSubstr(name)));
  }
}

TEST(ActContainerOptionsTest, GivesTheDeviceToTheGroupThatMayOpenIt) {
  EXPECT_EQ(ActContainerOptions({.memory = "6g", .kvm_group = 993}),
            "--label dcfs.owner=act --memory 6g --device /dev/kvm "
            "--group-add 993");
}

TEST(ActKvmNoteTest, IsForAJobWithoutTheDevice) {
  EXPECT_THAT(ActKvmNote({}), HasSubstr("no /dev/kvm"));
  EXPECT_EQ(ActKvmNote({.kvm_group = 993}), "");
}

TEST(DeviceGroupTest, IsThatOfACharacterDeviceOnly) {
  ASSERT_OK_AND_ASSIGN(struct stat null, syscalls::stat("/dev/null"));
  EXPECT_EQ(DeviceGroup("/dev/null"), null.st_gid);
  EXPECT_EQ(DeviceGroup("/dev"), std::nullopt);
  EXPECT_EQ(DeviceGroup("/dev/no-such-device"), std::nullopt);
}

// ---- The program -----------------------------------------------------------

using Environment = std::vector<std::pair<std::string, std::string>>;

// Lays out what `bazel build` makes: the program, its options file beside it
// and its runfiles, with a repository to run it in.
class ActProgramTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, ScriptNewDirectory("act"));
    for (std::string_view file : {"repo/WORKSPACE", "home/deep/file",
                                  "path/file", "act.runfiles/bin/file"}) {
      ASSERT_THAT(ScriptWriteFile(Path(file), ""), IsOk());
    }
    ASSERT_THAT(ScriptWriteFile(Path("act.options"),
                                "act=bin/act\nimage_file=_main/image.txt\n"),
                IsOk());
    ASSERT_THAT(ScriptWriteFile(Path("act.runfiles/_main/image.txt"),
                                "runner@sha256:12\n"),
                IsOk());
    ASSERT_THAT(
        syscalls::symlink(ScriptPathFromEnv("ACT_LAUNCHER"), Path("act")),
        IsOk());
    for (std::string_view name :
         {"path/docker", "path/id", "act.runfiles/bin/act"}) {
      ASSERT_THAT(
          syscalls::symlink(ScriptPathFromEnv("FAKE_TOOLS"), Path(name)),
          IsOk());
    }
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(root_, "/", name);
  }

  // Runs the program in the repository, without /dev/kvm, whose group differs
  // between hosts, and with none of the test's own runfiles.
  absl::StatusOr<ScriptOutcome> Run(const Environment &more = {}) {
    Environment environment = {{"PATH", Path("path")},
                               {"HOME", Path("home")},
                               {"USER", "someone"},
                               {"DCFS_ACT_NO_KVM", "1"},
                               {"RUNFILES_DIR", ""}};
    environment.insert(environment.end(), more.begin(), more.end());
    return RunScript(Path("act"), {"-j", "two words"},
                     {.directory = Path("repo"), .environment = environment});
  }

  // The line the fake act prints when it is started in `repository`, with
  // `options` for the container, its state in `state` and `more` before the
  // caller's arguments.
  static std::string ActLine(std::string_view repository,
                             std::string_view options, std::string_view state,
                             std::string_view more = "") {
    return absl::StrCat(
        "RAN in ", repository,
        ": act --platform ubuntu-latest=runner@sha256:12 --platform "
        "ubuntu-24.04=runner@sha256:12 --container-architecture linux/amd64 "
        "--container-options --label dcfs.owner=act ",
        options, " --pull=false --rm --action-cache-path ", state,
        "/actions --cache-server-path ", state,
        "/cache --artifact-server-path ", state,
        "/artifacts --workflows .github/workflows/ci.yml ", more,
        "-j two words\n");
  }

  // The program with these files and this environment does not start act, and
  // says `why`.
  void ExpectNotStarted(const Environment &environment, std::string_view why) {
    constexpr int kNotRun = 2;
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(environment));
    EXPECT_EQ(run.exit_code, kNotRun) << why;
    EXPECT_THAT(run.output, HasSubstr(why));
    EXPECT_THAT(run.output, Not(HasSubstr(": act --platform")));
  }

  std::string root_;
};

TEST_F(ActProgramTest, RunsActWithThePinsAndTheCallersArguments) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run());
  EXPECT_EQ(run.exit_code, 0);
  // The image is there: nothing is pulled.
  EXPECT_EQ(run.output,
            absl::StrCat(
                "act: no /dev/kvm for the job container (none on this host, or "
                "DCFS_ACT_NO_KVM set); it will use TCG\n",
                ActLine(Path("repo"), "--memory 6g", Path("repo/.act"))));
  EXPECT_THAT(ListDirectory(Path("repo/.act")),
              IsOkAndHolds(testing::UnorderedElementsAre("actions", "artifacts",
                                                         "cache")));
}

TEST_F(ActProgramTest, TakesItsSettingsFromTheEnvironment) {
  std::string cache = Path("home/.cache/bazel/_bazel_someone/cache/repos");
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(cache, "/file"), ""), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"DCFS_ACT_STATE", Path("new/state")},
                            {"DCFS_ACT_MEMORY", "9g"},
                            {"DCFS_CI_BAZELRC", "build --secret"}}));
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_THAT(
      run.output,
      EndsWith(ActLine(
          Path("repo"),
          absl::StrCat("--memory 9g -v ", cache,
                       ":/root/.cache/bazel/_bazel_root/cache/repos:ro"),
          Path("new/state"), "--env DCFS_CI_BAZELRC ")));
  // Its value may hold a key: act reads it from its environment.
  EXPECT_THAT(run.output, Not(HasSubstr("secret")));
}

// As `bazel run` starts it: elsewhere, with the repository in a variable.
TEST_F(ActProgramTest, StartsActInTheRepositoryItWasCalledFrom) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"BUILD_WORKSPACE_DIRECTORY", Path("home/deep")},
                            {"RUNFILES_DIR", "../act.runfiles"}}));
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_THAT(run.output, EndsWith(ActLine(Path("home/deep"), "--memory 6g",
                                           Path("home/deep/.act"))));
}

// `bazel build` alone leaves no tree of runfiles.
TEST_F(ActProgramTest, FindsItsRunfilesByTheirManifest) {
  ASSERT_THAT(ScriptWriteFile(
                  Path("act.runfiles_manifest"),
                  absl::StrCat("_main/image.txt ", Path("other/image"), "\n",
                               "bin/act ", Path("act.runfiles/bin/act"), "\n")),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(Path("other/image"), "runner@sha256:12\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"RUNFILES_DIR", Path("no-tree")}}));
  EXPECT_THAT(run.output, EndsWith(ActLine(Path("repo"), "--memory 6g",
                                           Path("repo/.act"))));
}

// Where there is no /dev/kvm, as on the remote executors, this shows only that
// the launcher finds none.
TEST_F(ActProgramTest, GivesTheJobTheHostsKvm) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run({{"DCFS_ACT_NO_KVM", ""}}));
  EXPECT_THAT(
      run.output,
      EndsWith(ActLine(
          Path("repo"),
          ActContainerOptions(
              {.memory = "6g", .kvm_group = DeviceGroup("/dev/kvm")})
              .substr(std::string_view("--label dcfs.owner=act ").size()),
          Path("repo/.act"))));
}

// The files the rule names are there: act itself runs.
TEST_F(ActProgramTest, TheTargetStartsAct) {
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome run,
      RunScript(ScriptPathFromEnv("ACT_TARGET"), {"--version"},
                {.directory = Path("repo"),
                 .environment = Environment{
                     {"PATH", absl::StrCat(Path("path"), ":/usr/bin:/bin")},
                     {"HOME", Path("home")},
                     {"USER", "someone"},
                     {"RUNFILES_DIR", ScriptEnv("TEST_SRCDIR")}}}));
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_THAT(run.output, HasSubstr("act version "));
}

TEST_F(ActProgramTest, AsksIdForAUserWithoutAVariable) {
  std::string cache = Path("home/.cache/bazel/_bazel_other/cache/repos");
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(cache, "/file"), ""), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"USER", ""}, {"FAKE_OUTPUT", "other\n"}}));
  EXPECT_THAT(run.output,
              AllOf(HasSubstr(": id -un\n"),
                    HasSubstr(absl::StrCat(" -v ", cache, ":/root/"))));
}

TEST_F(ActProgramTest, ARepositoryCacheIsADirectory) {
  ASSERT_THAT(
      ScriptWriteFile(Path("home/.cache/bazel/_bazel_someone/cache/repos"), ""),
      IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run());
  EXPECT_THAT(run.output, Not(HasSubstr(" -v ")));
}

TEST_F(ActProgramTest, PullsAnImageThatDockerDoesNotHave) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"FAKE_FAILS", "docker image"}}));
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_THAT(run.output, HasSubstr(": docker pull runner@sha256:12\nact: no"));
}

TEST_F(ActProgramTest, EndsAsActDoes) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run({{"FAKE_FAILS", "act "}}));
  EXPECT_EQ(run.exit_code, 1);
}

TEST_F(ActProgramTest, SaysWhyItCannotStartAct) {
  struct Case {
    Environment environment;
    std::string_view why;
  };
  for (const Case &broken : std::vector<Case>{
           {.environment = {{"FAKE_FAILS", "docker "}},
            .why = "docker pull runner@sha256:12 failed"},
           {.environment = {{"HOME", ""}}, .why = "HOME is not set"},
           {.environment = {{"USER", ""}}, .why = "id -un names no user"},
           {.environment = {{"DCFS_ACT_STATE", "WORKSPACE/state"}},
            .why = "WORKSPACE/state"},
           {.environment = {{"BUILD_WORKSPACE_DIRECTORY", Path("gone")}},
            .why = "gone"},
       }) {
    ExpectNotStarted(broken.environment, broken.why);
  }
}

TEST_F(ActProgramTest, SaysWhichOfItsFilesIsMissing) {
  Environment no_tree = {{"RUNFILES_DIR", Path("no-tree")}};
  std::string manifest = Path("act.runfiles_manifest");
  ExpectNotStarted(no_tree, manifest);
  ASSERT_THAT(ScriptWriteFile(manifest, ""), IsOk());
  ExpectNotStarted(no_tree, "bin/act is not in the runfiles manifest");
  ASSERT_THAT(ScriptWriteFile(manifest, "bin/act /a\n"), IsOk());
  ExpectNotStarted(no_tree, "_main/image.txt is not in the runfiles manifest");
  ASSERT_THAT(ScriptWriteFile(manifest, "bin/act /a\n_main/image.txt /no/i\n"),
              IsOk());
  ExpectNotStarted(no_tree, "/no/i");
  ASSERT_THAT(ScriptWriteFile(Path("act.options"), "act=a\n"), IsOk());
  ExpectNotStarted({}, "missing key: image_file");
  ASSERT_THAT(syscalls::unlink(Path("act.options")), IsOk());
  ExpectNotStarted({}, "act.options");
}

// An act that is no program, whatever else the launcher finds. (A run that
// ends as act leaves no record of the coverage of what came before.)
TEST_F(ActProgramTest, SaysThatActIsNoProgram) {
  ASSERT_THAT(ScriptWriteFile(Path("act.options"),
                              "act=_main/image.txt\n"
                              "image_file=_main/image.txt\n"),
              IsOk());
  std::string image = Path("act.runfiles/_main/image.txt");
  ASSERT_THAT(ScriptWriteFile(Path("act.runfiles_manifest"),
                              absl::StrCat("_main/image.txt ", image, "\n")),
              IsOk());
  std::string bazel = Path("home/.cache/bazel/_bazel_");
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(bazel, "other/cache/repos/f"), ""),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(bazel, "file/cache/repos"), ""),
              IsOk());
  for (const Environment &environment : std::vector<Environment>{
           {{"USER", "file"}},
           {{"USER", ""}, {"FAKE_OUTPUT", "other\n"}},
           {{"FAKE_FAILS", "docker image"}, {"DCFS_CI_BAZELRC", "build"}},
           {{"DCFS_ACT_NO_KVM", ""}, {"RUNFILES_DIR", "../act.runfiles"}},
           {{"RUNFILES_DIR", Path("no-tree")}},
       }) {
    ExpectNotStarted(environment, "PERMISSION_DENIED");
  }
  ExpectNotStarted({{"USER", ""}, {"FAKE_FAILS", "id -un"}},
                   "id -un names no user");
}

}  // namespace
}  // namespace dcfs
