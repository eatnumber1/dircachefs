// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// vm.dirty_bytes and vm.dirty_background_bytes of a time-travel=ext guest are
// the fixed amounts the kernel's command line sets (UmlExtKernelWords,
// test/qemu/uml_verdict.cc), so that a guest's writeback batches, and with
// them its disk request counts, do not follow its memory (test/qemu/README.md,
// "Disk request counts"). Nothing else reads them back, so a pin lost to a
// word the kernel did not take, or to a later edit, would pass every other
// test, both boots losing it alike. The canned trees fail it both ways: the
// pin missing where a quiet ext guest needs it, and set where no pin belongs
// (a guest that is not ext, and a noisy one).
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

// A /proc with the two files and a command line.
std::string Tree(std::string_view name, std::string_view bytes,
                 std::string_view background, std::string_view cmdline) {
  std::string root = absl::StrCat(TestTmp(), "/", name);
  EXPECT_THAT(Mkdir(root), IsOk());
  EXPECT_THAT(Mkdir(absl::StrCat(root, "/proc")), IsOk());
  EXPECT_THAT(Mkdir(absl::StrCat(root, "/proc/sys")), IsOk());
  EXPECT_THAT(Mkdir(absl::StrCat(root, "/proc/sys/vm")), IsOk());
  EXPECT_THAT(WriteFile(absl::StrCat(root, "/proc/sys/vm/dirty_bytes"), bytes),
              IsOk());
  EXPECT_THAT(
      WriteFile(absl::StrCat(root, "/proc/sys/vm/dirty_background_bytes"),
                background),
      IsOk());
  EXPECT_THAT(WriteFile(absl::StrCat(root, "/proc/cmdline"), cmdline), IsOk());
  return root;
}

constexpr std::string_view kExt = "console=x time-travel=ext:tt.sock seed=1\n";

TEST(DirtyPinTest, APinnedQuietExtGuestIsAccepted) {
  EXPECT_THAT(DirtyPinProblems(Tree("ok", "20971520\n", "10485760\n", kExt)),
              IsEmpty());
}

TEST(DirtyPinTest, AQuietExtGuestWithoutThePinIsRefused) {
  std::vector<std::string> both =
      DirtyPinProblems(Tree("none", "0\n", "0\n", kExt));
  ASSERT_THAT(both, SizeIs(2));
  EXPECT_THAT(both[0], HasSubstr("vm.dirty_bytes reads '0', want '20971520'"));
  EXPECT_THAT(both[1], HasSubstr("vm.dirty_background_bytes reads '0'"));
  EXPECT_THAT(DirtyPinProblems(Tree("half", "20971520\n", "0\n", kExt)),
              SizeIs(1));
}

TEST(DirtyPinTest, ThePinWhereNoneBelongsIsRefused) {
  // Not ext: the kernel's percentages stay.
  EXPECT_THAT(DirtyPinProblems(Tree("qemu", "20971520\n", "10485760\n",
                                    "console=x root=/dev/ram0\n")),
              SizeIs(2));
  EXPECT_THAT(
      DirtyPinProblems(Tree("basic", "0\n", "0\n", "console=x time-travel\n")),
      IsEmpty());
  // Noisy: the kernel's defaults, ext or not.
  EXPECT_THAT(DirtyPinProblems(Tree("noisy", "20971520\n", "10485760\n",
                                    "time-travel=ext:tt.sock dcfs_noisy=1\n")),
              SizeIs(2));
  EXPECT_THAT(DirtyPinProblems(Tree("noisy0", "0\n", "0\n",
                                    "time-travel=ext:tt.sock dcfs_noisy=1\n")),
              IsEmpty());
}

// A tree that lacks a file the check reads has that one problem.
TEST(DirtyPinTest, AMissingFileIsAProblemOfItsOwn) {
  std::string bare = absl::StrCat(TestTmp(), "/bare");
  ASSERT_THAT(Mkdir(bare), IsOk());
  std::vector<std::string> no_cmdline = DirtyPinProblems(bare);
  ASSERT_THAT(no_cmdline, SizeIs(1));
  EXPECT_THAT(no_cmdline[0], HasSubstr("/proc/cmdline: "));

  std::string root = absl::StrCat(TestTmp(), "/nobg");
  ASSERT_THAT(Mkdir(root), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(root, "/proc")), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(root, "/proc/sys")), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(root, "/proc/sys/vm")), IsOk());
  ASSERT_THAT(
      WriteFile(absl::StrCat(root, "/proc/sys/vm/dirty_bytes"), "20971520\n"),
      IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(root, "/proc/cmdline"), kExt), IsOk());
  std::vector<std::string> no_file = DirtyPinProblems(root);
  ASSERT_THAT(no_file, SizeIs(1));
  EXPECT_THAT(no_file[0], HasSubstr("vm.dirty_background_bytes reads '"));
  EXPECT_THAT(no_file[0], HasSubstr("', want '10485760'"));
}

// The guest under test: time-travel=ext, quiet, so pinned.
TEST(DirtyPinTest, ThisGuestHasThePin) {
  EXPECT_THAT(DirtyPinProblems(), IsEmpty());
}

}  // namespace
}  // namespace dcfs
