// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Names of random bytes (any byte but NUL and '/', 1 to 255 of them), seeded,
// made directly on the backing filesystem and through dcfs, and compared both
// ways. The comments name the checks of the shell script this replaced.
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/names_corpus.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// chosen: 1000 names in all, half in each direction.
constexpr std::string_view kNamesPerDirection = "500";
// chosen: two different streams of names.
constexpr std::string_view kDirectSeed = "7";
constexpr std::string_view kServedSeed = "11";

TEST(NamesRandomTest, ATreeOfRandomNamesIsTheSameBothWays) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  std::string direct = absl::StrCat(source, "/direct");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(Mkdir(direct), IsOk());
  // backing-create: names that dcfs meets for the first time in the backing
  // filesystem.
  ASSERT_THAT(NamesCommand("random", {direct, kDirectSeed, kNamesPerDirection}),
              IsOk());
  // mount.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = source,
                                       .mountpoint = "/mnt",
                                       .cache_db = "/cache/dcfs.db"}));
  // direct-seen-through-dcfs.
  EXPECT_THAT(CompareNames("/mnt/direct", direct), IsOk());

  // dcfs-create, dcfs-created-matches-backing: names that dcfs makes.
  std::string served = absl::StrCat(source, "/viadcfs");
  ASSERT_THAT(Mkdir("/mnt/viadcfs"), IsOk());
  ASSERT_THAT(
      NamesCommand("random", {"/mnt/viadcfs", kServedSeed, kNamesPerDirection}),
      IsOk());
  EXPECT_THAT(CompareNames("/mnt/viadcfs", served), IsOk());

  // reference-create, dcfs-created-matches-reference: the same names made
  // without dcfs give the same tree.
  std::string reference = absl::StrCat(source, "/ref");
  ASSERT_THAT(Mkdir(reference), IsOk());
  ASSERT_THAT(
      NamesCommand("random", {reference, kServedSeed, kNamesPerDirection}),
      IsOk());
  EXPECT_THAT(CompareNames("/mnt/viadcfs", reference), IsOk());
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
