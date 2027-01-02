// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/cxx_checks.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "checks/source_tree.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

// The lists of the checks, with no entry, and the files that `files` adds.
SourceTree Tree(SourceTree::Files files) {
  for (std::string_view list : {"absl_macros", "errno", "filesystem_choices",
                                "fixed_arrays", "unseeded"}) {
    files.try_emplace(absl::StrCat("tools/repo_shape_", list, ".txt"),
                      "# known\n");
  }
  return SourceTree(files);
}

SourceTree With(std::string_view path, std::string_view text) {
  return Tree({{std::string(path), std::string(text)}});
}

TEST(ProjectPrefix, RefusesANameThatBeginsWithIt) {
  EXPECT_THAT(
      TextsOfRealRules(ProjectPrefix(
          With("dcfs/y.h", "namespace dcfs {\nint DcfsFoo();\n}\n"))),
      ElementsAre(AllOf(StartsWith("dcfs/y.h:2: "), HasSubstr("(DcfsFoo)"),
                        HasSubstr("without the Dcfs prefix"))));
}

TEST(ProjectPrefix, PassesOverTextAndLongerNames) {
  EXPECT_THAT(TextsOfRealRules(ProjectPrefix(With("dcfs/z.cc",
                                                  R"src(// DcfsFoo is named here
/* and DcfsFoo
   in a block comment */
const char *kName = "DcfsFoo";
bool ProducedByDcfs(int);
int dcfs_helper;
)src"))),
              IsEmpty());
}

TEST(FilesystemChoices, RefusesANameOrAConstantOfAFilesystem) {
  for (std::string_view line :
       {"if (f_type == BTRFS_SUPER_MAGIC) return 1;",
        "case XFS_SUPER_MAGIC:", "uint64_t first = BTRFS_FIRST_FREE_OBJECTID;",
        "Call<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &args);",
        R"(if (type == "ext4") return 1;)", R"(return "ext2/3/4";)",
        "case MSDOS_SUPER_MAGIC:", "case SOME_NEW_SUPER_MAGIC:",
        "case CIFS_MAGIC_NUMBER:",
        R"(if (type == "vfat" || type == "cifs") return 1;)",
        R"(if (type == "9p") return 1;)", R"(if (type == "nfs4") return 1;)",
        "if (f_type == 0xEF53) return 1;",
        "if (f_type == 0x9123683e) return 1;"}) {
    EXPECT_THAT(TextsOfRealRules(FilesystemChoices(
                    With("dcfs/x.cc", absl::StrCat("// top\n", line, "\n")))),
                ElementsAre(AllOf(StartsWith("dcfs/x.cc: has 1 line(s)"),
                                  HasSubstr("generic"))))
        << line;
  }
}

TEST(FilesystemChoices, PassesOverWhatChoosesNothing) {
  EXPECT_THAT(TextsOfRealRules(FilesystemChoices(With("dcfs/x.cc",
                                                      R"src(
// ext4 (EXT4_SUPER_MAGIC) commits every 5 s
#include <linux/btrfs.h>
if (f_type != PROC_SUPER_MAGIC) return;
if (f_type != FUSE_CTL_SUPER_MAGIC) return;
if (f_type != kFusectlSuperMagic) return;
return "nfsd is not a file system";
LOG(ERROR) << "a stopped ext4 does";
Mount("fuse.dcfs");
int next = 0xEF531;
Trace("statx, BTRFS_IOC_GET_SUBVOL_INFO");
)src"))),
              IsEmpty());
}

TEST(FilesystemChoices, PassesOverTestsAndThePlaceOfTheChoices) {
  for (std::string_view path :
       {"dcfs/x_test.cc", "dcfs/testonly/x.cc", "tools/x.cc",
        "bedrock/ioctl_requests.h", "dcfs/backing_filesystem.cc",
        "dcfs/cache_fs_regime.cc"}) {
    EXPECT_THAT(TextsOfRealRules(FilesystemChoices(
                    With(path, "int x = EXT4_SUPER_MAGIC;\n"))),
                IsEmpty())
        << path;
  }
}

TEST(FilesystemChoices, AllowsANameInItsFileAlone) {
  constexpr std::string_view kOverlay = "f(\"overlay\");\n";
  EXPECT_THAT(TextsOfRealRules(
                  FilesystemChoices(With("dcfs/mounts_below.cc", kOverlay))),
              IsEmpty());
  EXPECT_THAT(TextsOfRealRules(FilesystemChoices(With("dcfs/x.cc", kOverlay))),
              SizeIs(1));
  EXPECT_THAT(TextsOfRealRules(FilesystemChoices(
                  With("dcfs/mounts_below.cc", "f(\"xfs\");\n"))),
              SizeIs(1));
}

constexpr std::string_view kSteps = "tools/repo_shape_blocking_steps.txt";
constexpr std::string_view kStep =
    "Co F() {\n  co_await co::Blocking([&] { return Do(); });\n}\n";

// No proof: tried crux-llvm on this test, which ends in the absl::btree_map of
// the SourceTree, before the check runs.
TEST(BlockingSteps, RefusesAStepWithoutARow) {
  EXPECT_THAT(
      TextsOfRealRules(BlockingSteps(Tree(
          {{"dcfs/x.cc", std::string(kStep)},
           {std::string(kSteps), "dcfs/y.cc | F | why\ndcfs/x.cc | G | why\n"},
           {"dcfs/y.cc", std::string(kStep)}}))),
      ElementsAre(AllOf(StartsWith("dcfs/x.cc:2: "), HasSubstr("`F`"),
                        HasSubstr("co::syscalls")),
                  HasSubstr("lists dcfs/x.cc | G,")));
}

// No proof: tried in the first one, whose SourceTree this has too.
TEST(BlockingSteps, PassesOverTestsTextAndOtherNames) {
  for (std::string_view path :
       {"dcfs/x_test.cc", "dcfs/testonly/x.cc", "tools/x.cc"}) {
    EXPECT_THAT(TextsOfRealRules(BlockingSteps(With(path, kStep))), IsEmpty())
        << path;
  }
  EXPECT_THAT(
      TextsOfRealRules(BlockingSteps(With(
          "dcfs/x.cc",
          "// co::Blocking\nvoid F() { SetNonBlocking(\"Blocking\"); }\n"))),
      IsEmpty());
}

// No proof: tried in the first one, whose SourceTree this has too.
TEST(BlockingSteps, RefusesARowWithoutAReasonOrThereTwice) {
  for (std::string_view rows : {"dcfs/x.cc | F\ndcfs/x.cc | F | why\n",
                                "dcfs/x.cc | F |\ndcfs/x.cc | F | why\n",
                                "dcfs/x.cc | F | why\ndcfs/x.cc | F | why\n"}) {
    EXPECT_THAT(TextsOfRealRules(BlockingSteps(
                    Tree({{"dcfs/x.cc", std::string(kStep)},
                          {std::string(kSteps), std::string(rows)}}))),
                ElementsAre(HasSubstr("gives no reason or is there twice")))
        << rows;
  }
}

// No proof: tried in the first one, whose SourceTree this has too.
TEST(BelievedLocks, RefusesAnAssertOfTheProduct) {
  for (std::string_view mark :
       {"ABSL_ASSERT_EXCLUSIVE_LOCK(kMayWaitForDisk)",
        "ABSL_ASSERT_SHARED_LOCK(mutex_)", "ABSL_NO_THREAD_SAFETY_ANALYSIS",
        "__attribute__((assert_capability(kMayWaitForDisk)))"}) {
    EXPECT_THAT(TextsOfRealRules(BelievedLocks(With(
                    "dcfs/x.cc", absl::StrCat("void F() ", mark, " {}\n")))),
                ElementsAre(AllOf(StartsWith("dcfs/x.cc:1: "),
                                  HasSubstr("NoLockHeld"))))
        << mark;
  }
}

// No proof: tried in the first one, whose SourceTree this has too.
TEST(BelievedLocks, PassesOverTestsItsOwnHeaderAndOtherMarks) {
  constexpr std::string_view kAssert =
      "void F() ABSL_ASSERT_EXCLUSIVE_LOCK(kMayWaitForDisk) {}\n";
  for (std::string_view path :
       {"dcfs/x_test.cc", "dcfs/testonly/x.h", "dcfs/disk_wait.h"}) {
    EXPECT_THAT(TextsOfRealRules(BelievedLocks(With(path, kAssert))), IsEmpty())
        << path;
  }
  EXPECT_THAT(
      TextsOfRealRules(BelievedLocks(
          With("dcfs/x.cc",
               "// ABSL_NO_THREAD_SAFETY_ANALYSIS\n"
               "void F() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);\n"))),
      IsEmpty());
}

}  // namespace
}  // namespace dcfs
