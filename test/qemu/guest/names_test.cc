// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// File names are bytes. The corpus of difficult names (tools/base/testutil.c's
// names-* commands: about 60, one for each class of hazard) goes through every
// operation, on each backing filesystem: made on the backing filesystem before
// dcfs meets it, and made through dcfs. Each tree is checked against the corpus
// (the listing's bytes, stat, readlink, xattrs, content, file handles) and
// compared with the backing filesystem's own view, before and after a restart.
// The comments name the checks of the shell script this replaced.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/names_corpus.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kMnt = "/mnt";

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

// Each test has a source directory and a cache of its own.
class NamesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(Mkdir(cache_), IsOk());
  }

  // mount; again, restart-mount.
  absl::Status Start(std::vector<std::string> flags = {}) {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = cache_ + "/dcfs.db",
                                             .flags = std::move(flags)}));
    return absl::OkStatus();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }

  // The corpus made in the new directory `root`.
  static absl::Status MakeCorpus(const std::string &root) {
    RETURN_IF_ERROR(Mkdir(root));
    return NamesCommand("create", {root}).status();
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  std::string cache_ = absl::StrCat("/cache/", name_);
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// backing-create, backing-verify, pre-verify, pre-matches-backing, pre-remove.
TEST_F(NamesTest, NamesOfTheBackingFilesystemAreServed) {
  ASSERT_THAT(MakeCorpus(Src("pre")), IsOk());
  ASSERT_THAT(NamesCommand("verify", {Src("pre"), "open"}), IsOk());
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(NamesCommand("verify", {Mnt("pre"), "open"}), IsOk());
  EXPECT_THAT(CompareNames(Mnt("pre"), Src("pre")), IsOk());
  EXPECT_THAT(NamesCommand("remove", {Mnt("pre")}), IsOk());
  EXPECT_THAT(ListDirectory(Src("pre")), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(mount_->Unmount(), IsOk());
}

// post-create, post-verify, post-matches-backing, post-backing-verify,
// post-remove, remove-backing-empty.
TEST_F(NamesTest, NamesMadeThroughDcfsReachTheBackingFilesystem) {
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(MakeCorpus(Mnt("post")), IsOk());
  EXPECT_THAT(NamesCommand("verify", {Mnt("post"), "open"}), IsOk());
  EXPECT_THAT(CompareNames(Mnt("post"), Src("post")), IsOk());
  EXPECT_THAT(NamesCommand("verify", {Src("post")}), IsOk());
  EXPECT_THAT(NamesCommand("remove", {Mnt("post")}), IsOk());
  EXPECT_THAT(ListDirectory(Src("post")), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(mount_->Unmount(), IsOk());
}

// errno-parity: ".", ".." and names of 256 bytes.
TEST_F(NamesTest, ANameThatIsRefusedHasTheBackingFilesystemsErrno) {
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(Mkdir(Mnt("errs")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served, NamesCommand("errs", {Mnt("errs")}));
  ASSERT_OK_AND_ASSIGN(std::string backing,
                       NamesCommand("errs", {Src("errs")}));
  EXPECT_THAT(backing, Not(IsEmpty()));
  EXPECT_THAT(DifferingLines(served, backing), IsEmpty());
  EXPECT_THAT(mount_->Unmount(), IsOk());
}

// chain-create, chain-check, chain-backing-check, restart-chain-check.
TEST_F(NamesTest, AChainOfDirectoriesIsDeeperThanAPathMayBeLong) {
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(Mkdir(Mnt("chain")), IsOk());
  ASSERT_THAT(NamesCommand("chain-create", {Mnt("chain")}), IsOk());
  EXPECT_THAT(NamesCommand("chain-check", {Mnt("chain")}), IsOk());
  EXPECT_THAT(NamesCommand("chain-check", {Src("chain")}), IsOk());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(NamesCommand("chain-check", {Mnt("chain")}), IsOk());
  EXPECT_THAT(mount_->Unmount(), IsOk());
}

// log-no-forged-line, log-shows-escape. The directory is listed, then the name
// is made behind dcfs's back, so a mkdir of it through dcfs reaches the backing
// filesystem, fails with EEXIST, and dcfs resolves the name again and logs it
// (backing.cc, ResolveName, at v=1).
TEST_F(NamesTest, ANewlineInANameForgesNoLineOfTheLog) {
  constexpr std::string_view kName = "bdir/fake\nFORGED line";
  ASSERT_THAT(Mkdir(Src("bdir")), IsOk());
  ASSERT_THAT(Start({"stderrthreshold=0", "v=1"}), IsOk());
  ASSERT_THAT(ListDirectory(Mnt("bdir")), IsOk());
  ASSERT_THAT(Mkdir(Src(kName)), IsOk());
  EXPECT_THAT(Mkdir(Mnt(kName)), StatusIs(absl::StatusCode::kAlreadyExists));
  ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
  EXPECT_THAT(log, Not(HasSubstr("\nFORGED")));
  EXPECT_THAT(log, HasSubstr("resolving fake\\nFORGED line in directory"));
  EXPECT_THAT(mount_->Unmount(), IsOk());
}

// restart-*: what dcfs knows of the names outlives it, and so do the handles.
TEST_F(NamesTest, ARestartKeepsEveryName) {
  // More than btrfs keeps with the file's metadata.
  constexpr size_t kLarge = size_t{1} << 16U;
  ASSERT_THAT(WriteFile(Src("large"), std::string(kLarge, 'x')), IsOk());
  ASSERT_THAT(MakeCorpus(Src("pre")), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(NamesCommand("verify", {Mnt("pre"), "open"}), IsOk());
  // "verify" asks for each name alone; this lists the directories.
  ASSERT_THAT(NamesCommand("dump", {Mnt("pre"), "meta"}), IsOk());
  ASSERT_THAT(MakeCorpus(Mnt("post")), IsOk());
  auto handles = [](std::string_view tree) {
    return absl::StrCat("/tmp/handles-", tree);
  };
  for (std::string_view tree : {"pre", "post"}) {
    ASSERT_THAT(NamesCommand("handles-save", {Mnt(tree), handles(tree)}),
                IsOk());
  }
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());

  for (std::string_view tree : {"pre", "post"}) {
    SCOPED_TRACE(tree);
    // restart-pre-verify, restart-post-verify.
    EXPECT_THAT(NamesCommand("verify", {Mnt(tree)}), IsOk());
    // restart-handles-pre, restart-handles-post.
    EXPECT_THAT(NamesCommand("handles-open", {Mnt(tree), handles(tree)}),
                IsOk());
  }

  // restart-warm-vdb: the names and attributes come from the cache alone.
  ASSERT_THAT(DropCaches(source_), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
  for (std::string_view tree : {"pre", "post"}) {
    EXPECT_THAT(NamesCommand("dump", {Mnt(tree), "meta"}), IsOk());
  }
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
  // The counter sees a read.
  EXPECT_THAT(ReadFileToString(Mnt("large")), IsOkAndHolds(SizeIs(kLarge)));
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));

  // restart-pre-matches-backing, restart-post-matches-backing.
  for (std::string_view tree : {"pre", "post"}) {
    EXPECT_THAT(CompareNames(Mnt(tree), Src(tree)), IsOk());
  }
  EXPECT_THAT(mount_->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
