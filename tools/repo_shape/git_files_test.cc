// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/git_files.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/test_repository.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::Not;
using ::testing::Optional;

std::vector<std::string> Paths(const SourceTree &tree) {
  std::vector<std::string> paths;
  for (const auto &[path, text] : tree.files()) paths.push_back(path);
  return paths;
}

TEST(ReadCheckoutTest, ReadsWhatIsTrackedOrNewAndNotWhatIsIgnored) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("checkout"));
  ASSERT_THAT(repository.Commit({{".gitignore", "*.log\n"},
                                 {"docs/a b.md", "tracked\n"},
                                 {"gone.md", "x\n"}}),
              IsOk());
  auto path = [&repository](std::string_view name) {
    return absl::StrCat(repository.path(), "/", name);
  };
  ASSERT_THAT(syscalls::unlink(path("gone.md")), IsOk());
  ASSERT_THAT(WriteStringToFile(path("docs/new.md"), "new\n"), IsOk());
  ASSERT_THAT(WriteStringToFile(path("docs/run.log"), "ignored\n"), IsOk());

  ASSERT_OK_AND_ASSIGN(SourceTree tree, ReadCheckout(repository.path()));

  EXPECT_THAT(Paths(tree), ElementsAre(".gitignore", "docs/a b.md",
                                       "docs/new.md", "gone.md"));
  EXPECT_THAT(tree.Text("docs/a b.md"),
              Optional(std::string_view("tracked\n")));
  EXPECT_THAT(tree.Text("docs/new.md"), Optional(std::string_view("new\n")));
  EXPECT_EQ(tree.Text("gone.md"), std::nullopt);
}

TEST(ReadCheckoutTest, TakesGitsWordForWhatIsBinary) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("binaries"));
  ASSERT_THAT(repository.Commit({{"empty", ""},
                                 {"text", "text\n"},
                                 {"tracked.bin", std::string("\0\1\2", 3)}}),
              IsOk());
  ASSERT_THAT(syscalls::symlink("tracked.bin",
                                absl::StrCat(repository.path(), "/link")),
              IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(repository.path(), "/new.bin"),
                                std::string("\0", 1)),
              IsOk());

  ASSERT_OK_AND_ASSIGN(SourceTree tree, ReadCheckout(repository.path()));

  EXPECT_THAT(tree.binaries(), ElementsAre("new.bin", "tracked.bin"));
}

TEST(ReadCheckoutTest, RefusesADirectoryThatIsNoCheckout) {
  ASSERT_OK_AND_ASSIGN(std::string empty, ScriptNewDirectory("no_checkout"));
  // Else git looks for a repository in the directories above.
  ASSERT_THAT(
      WriteStringToFile(absl::StrCat(empty, "/.git"), "gitdir: /nowhere\n"),
      IsOk());
  EXPECT_THAT(ReadCheckout(empty), Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
