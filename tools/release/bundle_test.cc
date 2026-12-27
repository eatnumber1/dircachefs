// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The release bundle (//tools/release:bundle) holds exactly what is
// published, and what it holds is right.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "dcfs/version.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/release/versions.h"
#include "tools/shipped_glibc.h"
#include "tools/test_environment.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAreArray;

std::string Bundle() { return RequiredVariable("BUNDLE"); }

std::string Path(const std::string &name) {
  return absl::StrCat(Bundle(), "/", name);
}

std::vector<std::string> PublishedNames() {
  return {"SHA256SUMS",
          "THIRD_PARTY_NOTICES.md",
          "dcfs",
          "dcfs.8",
          absl::StrCat("dcfs-", kVersion, ".shipped-debs.cdx.json"),
          absl::StrCat("dcfs-", kVersion, ".shipped.cdx.json"),
          "linked_deps.txt"};
}

std::string Read(const std::string &name) {
  absl::StatusOr<std::string> bytes = ReadFileToString(Path(name));
  EXPECT_TRUE(bytes.ok()) << name << ": " << bytes.status();
  return bytes.value_or("");
}

std::string Output(const std::vector<std::string> &argv) {
  ProcessRunner runner("");
  absl::StatusOr<CommandResult> result = runner.Run(argv);
  if (!result.ok()) {
    ADD_FAILURE() << result.status();
    return absl::StrCat("the command could not be run: ",
                        result.status().ToString());
  }
  EXPECT_EQ(result->exit_code, 0) << result->output;
  return result->output;
}

TEST(Bundle, HoldsExactlyTheExpectedNames) {
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(Bundle());
  ASSERT_TRUE(names.ok()) << names.status();
  EXPECT_THAT(*names, UnorderedElementsAreArray(PublishedNames()));
}

// SHA256SUMS lists every published file but itself, and nothing that is not
// published (v0.1.0's listed RELEASE_NOTES.md and the archive's files).
TEST(Bundle, TheSumsAreOfExactlyTheOtherFiles) {
  std::vector<std::string> listed;
  for (std::string_view line :
       absl::StrSplit(Read("SHA256SUMS"), '\n', absl::SkipEmpty())) {
    std::vector<std::string> parts = absl::StrSplit(line, "  ");
    ASSERT_EQ(parts.size(), 2u) << line;
    listed.push_back(parts[1]);
  }
  std::vector<std::string> others = PublishedNames();
  others.erase(others.begin());  // SHA256SUMS
  EXPECT_THAT(listed, UnorderedElementsAreArray(others));
}

// `sha256sum -c SHA256SUMS` in `directory`: its exit code and output.
CommandResult CheckSums(const std::string &directory) {
  absl::StatusOr<std::string> before = syscalls::getcwd();
  EXPECT_TRUE(before.ok());
  EXPECT_TRUE(syscalls::chdir(directory).ok());
  ProcessRunner runner("/usr/bin:/bin");
  absl::StatusOr<CommandResult> checked =
      runner.Run(std::vector<std::string>{"sha256sum", "-c", "SHA256SUMS"});
  EXPECT_TRUE(syscalls::chdir(*before).ok());
  EXPECT_TRUE(checked.ok()) << checked.status();
  return checked.value_or(CommandResult{.exit_code = -1, .output = ""});
}

// A directory that holds only the published files, `name` changed by one byte
// if it is named.
std::string FreshDirectory(const std::string &changed) {
  absl::StatusOr<std::string> parent =
      MakeTempDirectory(RequiredVariable("TEST_TMPDIR"), "fresh");
  EXPECT_TRUE(parent.ok()) << parent.status();
  for (const std::string &name : PublishedNames()) {
    std::string bytes = Read(name);
    if (name == changed) bytes[0] = static_cast<char>(bytes[0] ^ 1);
    EXPECT_TRUE(
        WriteStringToFile(absl::StrCat(*parent, "/", name), bytes).ok());
  }
  return *parent;
}

// What the release notes tell people to run, in a directory that holds only
// the published files.
TEST(Bundle, Sha256sumCheckPassesInAFreshDirectory) {
  CommandResult checked = CheckSums(FreshDirectory(""));
  EXPECT_EQ(checked.exit_code, 0) << checked.output;
  EXPECT_THAT(checked.output, HasSubstr("dcfs: OK"));
  EXPECT_THAT(checked.output, Not(HasSubstr("FAILED")));
}

// Known bad: one byte of one file changed, and the check fails, naming it.
TEST(Bundle, Sha256sumCheckFailsOnAChangedByte) {
  for (const std::string &name : PublishedNames()) {
    if (name == "SHA256SUMS") continue;
    CommandResult checked = CheckSums(FreshDirectory(name));
    EXPECT_NE(checked.exit_code, 0) << name << " changed and the check passed";
    EXPECT_THAT(checked.output, HasSubstr(absl::StrCat(name, ": FAILED")));
  }
}

TEST(Bundle, TheBinaryIsStrippedNeedsGlibcAtMostTheFloorAndPrintsTheVersion) {
  std::string readelf = RequiredVariable("READELF");
  std::string sections = Output({readelf, "--section-headers", Path("dcfs")});
  EXPECT_THAT(sections, Not(HasSubstr(".symtab")));
  EXPECT_THAT(sections, Not(HasSubstr(".debug_")));
  std::vector<std::string> sonames =
      NeededLibraries(Output({readelf, "--dynamic-table", Path("dcfs")}));
  EXPECT_THAT(ForeignLibraries(sonames), IsEmpty());
  EXPECT_THAT(sonames, testing::Contains("libc.so.6"));
  EXPECT_EQ(HighestGlibcVersion(Output({readelf, "--dyn-syms", Path("dcfs")})),
            kGlibcFloor);
  // (the output holds standard error too: the daemon may warn first)
  EXPECT_THAT(Output({Path("dcfs"), "--version"}),
              testing::EndsWith(absl::StrCat("dcfs ", kVersion, "\n")));
}

// Texts are verbatim, in fences their own content cannot close, and the
// versions are the pins'.
TEST(Bundle, TheNoticesCarryTheTextsAndTheVersions) {
  std::string notices = Read("THIRD_PARTY_NOTICES.md");
  EXPECT_THAT(notices, HasSubstr(absl::StrCat("dcfs ", kVersion)));
  for (std::string_view marker :
       {"### abseil-cpp/LICENSE", "### gloop/LICENSE",
        "### llvm-project/libcxx/LICENSE.TXT", "### glibc/COPYING.LIB",
        "### debian/libc6-dev/copyright", "### dcfs/LICENSE",
        "### linux/include/uapi/linux/fuse.h"}) {
    EXPECT_THAT(notices, HasSubstr(marker));
  }
  absl::StatusOr<std::string> licence =
      ReadFileToString(RequiredVariable("DCFS_LICENSE"));
  ASSERT_TRUE(licence.ok());
  EXPECT_THAT(notices, HasSubstr(absl::StrCat("```text\n", *licence)));
  EXPECT_THAT(notices, Not(HasSubstr("{{")));
}

TEST(Versions, TheModuleTheHeaderAndTheNamesAgree) {
  // MODULE.bazel's version, as Bazel gives it to the BUILD file.
  std::string module_version = RequiredVariable("MODULE_VERSION");
  EXPECT_TRUE(VersionsAgree(module_version, kVersion))
      << "MODULE.bazel says " << module_version << " and dcfs/version.h says "
      << kVersion;
  // The names of the bundle carry kVersion, whole.
  for (const std::string &name : PublishedNames()) {
    ASSERT_TRUE(ReadFileToString(Path(name)).ok()) << name;
  }
}

}  // namespace
}  // namespace dcfs
