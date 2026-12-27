// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/unpack_tree.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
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

class UnpackTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, ScriptNewDirectory("unpack"));
    directory_ += '/';
  }

  void Write(std::string_view name, std::string_view text) {
    ASSERT_THAT(ScriptWriteFile(directory_ + std::string(name), text), IsOk());
  }
  absl::StatusOr<std::string> Unpacked(std::string_view name) const {
    return ScriptReadFile(Tree() + "/" + std::string(name));
  }
  std::string Tree() const { return directory_ + "made/tree"; }

  // A tar of the directory `name`, with names that begin with "./" as a data
  // tar's do.
  std::string TarOf(const std::string &name) {
    std::string tar = directory_ + name + ".tar";
    EXPECT_THAT(
        RunScript("/bin/tar", {"-cf", tar, "-C", directory_ + name, "."}),
        IsOkAndHolds(::testing::Field(&ScriptOutcome::exit_code, 0)));
    return tar;
  }

  std::string directory_;
};

TEST_F(UnpackTreeTest, UnpacksLaterTarsOverEarlierButForTheExcludedPaths) {
  Write("one/etc/both", "one");
  Write("one/lib/gone", "");
  Write("one/lib64x/kept", "");
  Write("one/usr/lib/kept", "");
  Write("two/etc/both", "two");
  // Nobody may write it, and the tree's owner may.
  constexpr mode_t kReadOnly = 0400;
  ASSERT_THAT(syscalls::chmod(directory_ + "one/usr/lib/kept", kReadOnly),
              IsOk());
  std::vector<std::string> tars = {TarOf("one"), TarOf("two")};
  EXPECT_THAT(UnpackTree(Tree(), tars, std::vector<std::string>{"lib", "lib6"}),
              IsOk());
  EXPECT_THAT(Unpacked("etc/both"), IsOkAndHolds("two"));
  EXPECT_THAT(Unpacked("lib/gone"), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(Unpacked("lib64x/kept"), IsOkAndHolds(_));
  ASSERT_OK_AND_ASSIGN(struct stat kept,
                       syscalls::stat(Tree() + "/usr/lib/kept"));
  EXPECT_EQ(kept.st_mode & ALLPERMS, kReadOnly | S_IWUSR);
}

TEST_F(UnpackTreeTest, ATarThatIsNotOneIsAnError) {
  Write("text", "text");
  EXPECT_THAT(
      UnpackTree(Tree(), std::vector<std::string>{directory_ + "text"}, {}),
      StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(UnpackTree(directory_ + "text", {}, {}),
              StatusIs(absl::StatusCode::kInternal));
}

}  // namespace
}  // namespace dcfs
