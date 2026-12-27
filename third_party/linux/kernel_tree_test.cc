// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The actions over a kernel of a few lines, with the Debian tools of a real
// build. Its make targets are those the actions name.
#include "third_party/linux/kernel_tree.h"

#include <sys/types.h>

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
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;

// What a kernel's Makefile does for the targets of the actions. `drop` is an
// option Kconfig drops, and `broken` a target that fails.
constexpr std::string_view kMakefile = R"(
testconfig:
	mkdir -p $(O)
	echo CONFIG_BASE=y >$(O)/.config
olddefconfig:
	sed -i /CONFIG_DROPPED/d $(O)/.config
prepare:
	echo prepared >$(O)/prepared
image:
	cat text $(O)/.config >$(O)/image
	echo "$(NAME) $$KBUILD_BUILD_USER" >>$(O)/image
jobs:
	echo $(filter -j%,$(MAKEFLAGS)) >$(O)/jobs
fs/one.o:
	cat $(O)/prepared
	echo compiled $@ $(V)
broken:
	echo the reason
	false
)";

class KernelTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        directory_,
        ScriptNewDirectory(
            ::testing::UnitTest::GetInstance()->current_test_info()->name()));
    Write("linux-1.2/Makefile", kMakefile);
    Write("linux-1.2/text", "old\n");
    Write("linux-1.2/a.pl", "#!/usr/bin/perl\n");
    Write("linux-1.2/b.py", "#!/usr/bin/env python3\n");
    Write("linux-1.2/scripts/kconfig/README", "");
    ASSERT_THAT(
        syscalls::symlink(ScriptPathFromEnv("FAKE_MERGE_CONFIG"),
                          Path("linux-1.2/scripts/kconfig/merge_config.sh")),
        IsOk());
    for (std::string_view script : {"a.pl", "b.py"}) {
      constexpr mode_t kExecutable = 0755;  // rwxr-xr-x, as the kernel's are
      ASSERT_THAT(syscalls::chmod(Path(absl::StrCat("linux-1.2/", script)),
                                  kExecutable),
                  IsOk());
    }
    // Programs that load the C library and succeed, whatever they are asked.
    Write("llvm/README", "");
    ASSERT_THAT(syscalls::symlink("/bin/true", Path("llvm/clang")), IsOk());
    ASSERT_THAT(syscalls::symlink("/bin/true", Path("llvm/ld.lld")), IsOk());
    Write("external/README", "");
    Write("fragment", "CONFIG_NEW=y\n");
    Write("config", "CONFIG_NEW=y\n");
    std::vector<std::pair<std::string, std::string>> path = {{"PATH", tools_}};
    ASSERT_OK_AND_ASSIGN(
        ScriptOutcome made,
        RunScript(absl::StrCat(tools_, "/tar"),
                  {"-cJf", Path("linux.tar.xz"), "-C", directory_, "linux-1.2"},
                  {.environment = path}));
    ASSERT_EQ(made.exit_code, 0) << made.output;
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(directory_, "/", name);
  }
  void Write(std::string_view name, std::string_view text) {
    ASSERT_THAT(ScriptWriteFile(Path(name), text), IsOk());
  }
  absl::StatusOr<std::string> Read(std::string_view name) const {
    return ScriptReadFile(Path(name));
  }

  // Runs the action `mode` in the test's directory, with `more` after the flags
  // of all.
  absl::StatusOr<ScriptOutcome> Act(std::string mode,
                                    const std::vector<std::string> &more) {
    std::vector<std::string> arguments = {std::move(mode),
                                          "--tarball=linux.tar.xz",
                                          "--clang=llvm/clang",
                                          "--wrapper=" + tools_ + "/tar",
                                          "--make_arg=-s",
                                          "--make_arg=SHELL=/bin/sh",
                                          "--make_arg=--no-print-directory",
                                          "--make_arg=NAME={tools}"};
    arguments.insert(arguments.end(), more.begin(), more.end());
    std::vector<std::pair<std::string, std::string>> environment = {
        {"TMPDIR", Path("external")}};
    return RunScript(program_, arguments,
                     {.directory = directory_, .environment = environment});
  }

  std::string directory_;
  std::string program_ = ScriptPathFromEnv("KERNEL_ACTION");
  std::string tools_ = ScriptPathFromEnv("TOOLS");
};

// An action that ended well and printed what `output` matches.
auto Passes(const ::testing::Matcher<std::string> &output) {
  return IsOkAndHolds(AllOf(Field(&ScriptOutcome::exit_code, 0),
                            Field(&ScriptOutcome::output, output)));
}
// An action that failed and said why.
auto Fails(std::string_view reason) {
  return IsOkAndHolds(AllOf(Field(&ScriptOutcome::exit_code, 1),
                            Field(&ScriptOutcome::output, HasSubstr(reason))));
}

TEST_F(KernelTreeTest, ConfigMergesTheFragmentsOverTheBase) {
  EXPECT_THAT(Act("config", {"--base=testconfig", "--fragment=fragment",
                             "--output=.config=made"}),
              Passes(""));
  EXPECT_THAT(Read("made"), IsOkAndHolds("CONFIG_BASE=y\nCONFIG_NEW=y\n"));
}

TEST_F(KernelTreeTest, AFragmentThatKconfigDropsIsAnError) {
  Write("fragment", "CONFIG_DROPPED=y\n");
  EXPECT_THAT(Act("config", {"--base=testconfig", "--fragment=fragment"}),
              Fails("fragment: \"CONFIG_DROPPED=y\" is not in the config"));
}

TEST_F(KernelTreeTest, BuildPatchesTheSourceAndKeepsTheOutputs) {
  Write("a.patch", "--- a/text\n+++ b/text\n@@ -1 +1 @@\n-old\n+new\n");
  EXPECT_THAT(
      Act("build", {"--config=config", "--fragment=fragment", "--patch=a.patch",
                    "--target=image", "--output=image=made"}),
      Passes(""));
  EXPECT_THAT(Read("made"), IsOkAndHolds(absl::StrCat("new\nCONFIG_NEW=y\n",
                                                      tools_, " dcfs\n")));
}

TEST_F(KernelTreeTest, EveryActionChangesTheSourceFirst) {
  Write("over/text", "over\n");
  Write("over/more", "one\n");
  std::vector<std::pair<std::string, std::string>> path = {{"PATH", tools_}};
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome made,
      RunScript(absl::StrCat(tools_, "/tar"),
                {"-cf", Path("over.tar"), "-C", Path("over"), "text", "more"},
                {.environment = path}));
  ASSERT_EQ(made.exit_code, 0) << made.output;
  Write("a.patch", "--- a/text\n+++ b/text\n@@ -1 +1 @@\n-over\n+patched\n");
  Write("glue", "glue\n");
  auto with_edit = [](std::string_view edit) {
    return std::vector<std::string>{"--config=config",
                                    "--overlay=over.tar",
                                    "--patch=a.patch",
                                    "--add=added.c=glue",
                                    absl::StrCat("--edit=added.c=", edit),
                                    "--target=fs/one.o",
                                    "--",
                                    "cat",
                                    "{src}/text",
                                    "{src}/more",
                                    "{src}/added.c"};
  };
  EXPECT_THAT(Act("run", with_edit("s/(gl)ue/\\1=/")),
              Passes("patched\none\ngl=\n"));
  EXPECT_THAT(Act("run", with_edit("s/not there//")),
              Fails("no change by added.c=s/not there//"));
}

// kbuild would make some targets twice at once.
TEST_F(KernelTreeTest, BuildRunsAsManyJobsAsItIsTold) {
  EXPECT_THAT(Act("build", {"--config=config", "--target=jobs", "--jobs=3",
                            "--output=jobs=made"}),
              Passes(_));
  EXPECT_THAT(Read("made"), IsOkAndHolds("-j3\n"));
}

TEST_F(KernelTreeTest, AFailedMakeIsAnErrorWithTheEndOfItsLog) {
  EXPECT_THAT(Act("run", {"--config=config", "--target=broken", "--", "cat"}),
              Fails("the reason"));
}

TEST_F(KernelTreeTest, RunHasTheCompileLogAndThePreparedTree) {
  EXPECT_THAT(
      Act("run",
          {"--config=config", "--target=fs/one.o", "--", "cat",
           "{work}/compile.log", "prepared", "{src}/text", "{root}/fragment"}),
      Passes("prepared\ncompiled fs/one.o 1\nprepared\nold\nCONFIG_NEW=y\n"));
}

TEST_F(KernelTreeTest, RunRefusesAConfigThatMakeWouldChange) {
  Write("config", "CONFIG_DROPPED=y\n");
  EXPECT_THAT(Act("run", {"--config=config", "--", "cat"}),
              Fails("> CONFIG_DROPPED=y"));
}

TEST_F(KernelTreeTest, ToolenvSaysWhatTheBuildMayReach) {
  // A repository is a link in external/, and clang's directory is in one.
  ASSERT_THAT(syscalls::symlink(Path("llvm"), Path("external/repository")),
              IsOk());
  EXPECT_THAT(Act("toolenv", {"--library_tree=tree", "--eu_search=eu_search.c",
                              "--used=tar", "--used=missing", "--absent=make",
                              "--absent=gcc"}),
              Passes(AllOf(
                  HasSubstr(absl::StrCat("shebang #!/usr/bin/env python3 b.py\n"
                                         "used tar ",
                                         tools_, "/tar\nused missing \npath ")),
                  HasSubstr("/external/repository\npath "),
                  Not(HasSubstr("a.pl")), ContainsRegex("\npath /.*/shell\n"),
                  ContainsRegex("\nloaded clang /.*/libc.so.6\n"),
                  ContainsRegex("\nloaded ld.lld /.*/libc.so.6\n"),
                  HasSubstr("\nabsent make found\nabsent gcc absent\n"))));
}

TEST_F(KernelTreeTest, AnUnknownModeOrFlagOrAMissingTarballIsAnError) {
  EXPECT_THAT(Act("other", {}), Fails("not a mode: other"));
  EXPECT_THAT(Act("config", {"--other=1"}), Fails("not a flag: --other=1"));
  EXPECT_THAT(Act("config", {"--tarball=absent"}), Fails("failed"));
}

TEST(MayStayExecutableTest, AScriptOnlyByAShellOrEnv) {
  EXPECT_TRUE(MayStayExecutable("\177ELF"));
  EXPECT_TRUE(MayStayExecutable(""));
  EXPECT_FALSE(MayStayExecutable("#!"));
  for (std::string_view interpreter :
       {"/bin/sh", " /bin/sh -e", "/bin/bash", "/usr/bin/env perl"}) {
    EXPECT_TRUE(MayStayExecutable(absl::StrCat("#!", interpreter)))
        << interpreter;
  }
  for (std::string_view interpreter :
       {"/usr/bin/perl", "/usr/bin/awk -f", "/bin/shell"}) {
    EXPECT_FALSE(MayStayExecutable(absl::StrCat("#!", interpreter)))
        << interpreter;
  }
}

TEST(ParseKernelActionTest, ReadsEachFlag) {
  ASSERT_OK_AND_ASSIGN(KernelAction action,
                       ParseKernelAction(std::vector<std::string>{
                           "run", "--tarball=t", "--make_arg=A=b c",
                           "--make_arg=D", "--", "program", "--base=x"}));
  EXPECT_EQ(action.mode, "run");
  EXPECT_EQ(action.tarball, "t");
  EXPECT_EQ(action.base, "");
  EXPECT_THAT(action.make_args, ElementsAre("A=b c", "D"));
  EXPECT_THAT(action.command, ElementsAre("program", "--base=x"));
}

TEST(ParseKernelActionTest, RefusesWhatIsNoFlag) {
  EXPECT_THAT(ParseKernelAction({}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseKernelAction(std::vector<std::string>{"run", "--other=1"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs
