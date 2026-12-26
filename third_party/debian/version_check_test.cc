// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Debian packages of the dependency set SET are the ones checked in: those
// that MODULE.bazel names, by the dpkg status file in the tar STATUS, are the
// list PACKAGES, and all the .deb files that MODULE_LOCK has for the set, with
// their sha256, are the list DEBS. After an intended change, run `bazel mod
// deps --lockfile_mode=update` and refresh both lists (README.md).
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/debs_lock.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::ElementsAreArray;
using ::testing::IsEmpty;
using ::testing::Not;

std::vector<std::string> SortedLines(std::string_view text) {
  std::vector<std::string> lines =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  absl::c_sort(lines);
  return lines;
}

// `<package> <version>` of each stanza of a dpkg status file.
std::vector<std::string> InstalledPackages(std::string_view status) {
  std::vector<std::string> packages;
  std::string_view package;
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, "Package: ")) {
      package = line;
    } else if (absl::ConsumePrefix(&line, "Version: ")) {
      packages.push_back(absl::StrCat(package, " ", line));
    }
  }
  absl::c_sort(packages);
  return packages;
}

TEST(VersionCheckTest, TheNamedPackagesHaveTheVersionsOfTheList) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome status,
                       RunScript(ScriptPathFromEnv("BUSYBOX"),
                                 {"tar", "-xOf", ScriptPathFromEnv("STATUS"),
                                  "./var/lib/dpkg/status"}));
  ASSERT_EQ(status.exit_code, 0) << status.output;
  ASSERT_OK_AND_ASSIGN(std::string listed,
                       ScriptReadFile(ScriptPathFromEnv("PACKAGES")));
  std::vector<std::string> expected = SortedLines(listed);
  ASSERT_THAT(expected, Not(IsEmpty()));
  EXPECT_THAT(InstalledPackages(status.output), ElementsAreArray(expected));
}

TEST(VersionCheckTest, TheFetchedFilesAreThoseOfTheList) {
  ASSERT_OK_AND_ASSIGN(std::string module_lock,
                       ScriptReadFile(ScriptPathFromEnv("MODULE_LOCK")));
  ASSERT_OK_AND_ASSIGN(std::string fetched,
                       LockedDebs(module_lock, ScriptEnv("SET")));
  ASSERT_OK_AND_ASSIGN(std::string listed,
                       ScriptReadFile(ScriptPathFromEnv("DEBS")));
  EXPECT_EQ(fetched, listed);
}

}  // namespace
}  // namespace dcfs
