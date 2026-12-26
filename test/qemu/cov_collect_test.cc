// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host's half of the coverage pipeline (cov_collect.h): the tar the guest
// leaves on its coverage disk becomes profile files, and the script's lcov
// lands in COVERAGE_DIR under the run's name. The script here is a stand-in
// that writes what it was given into the lcov.
#include "test/qemu/cov_collect.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

constexpr std::size_t kBlock = 512;
constexpr std::size_t kSizeOffset = 124;
constexpr std::size_t kSizeDigits = 11;
constexpr std::size_t kTypeOffset = 156;
constexpr std::size_t kTwoBlocksOfZeros = 2 * kBlock;
// Bigger than a block, so that an entry has padding and spans two blocks.
constexpr std::size_t kLongProfileBytes = kBlock + 188;
constexpr std::size_t kCutAtBytes = kBlock + 1000;
constexpr std::size_t kUnwrittenDiskBytes = 4096;

// A tar entry: the header and the bytes padded to a block.
std::string TarEntry(std::string_view name, std::string_view bytes,
                     char type = '0') {
  std::string header(kBlock, '\0');
  header.replace(0, name.size(), name);
  header.replace(kSizeOffset, kSizeDigits,
                 absl::StrFormat("%011o", bytes.size()));
  header[kTypeOffset] = type;
  std::string data(bytes);
  data.resize((bytes.size() + kBlock - 1) / kBlock * kBlock, '\0');
  return header + data;
}

std::string TarEnd() {
  std::string end(kTwoBlocksOfZeros, '\0');
  return end;
}

class CovCollectTest : public testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::string> work =
        MakeTempDirectory(TestEnvironmentValue("TEST_TMPDIR"), "cov.");
    ASSERT_TRUE(work.ok()) << work.status();
    work_ = *work;
    ASSERT_TRUE(MakeDirectory(Path("coverage")).ok());
    ASSERT_TRUE(MakeDirectory(Path("copy")).ok());
    ASSERT_TRUE(MakeDirectory(Path("raw")).ok());
    // The declared host tools: a directory whose `sh` is the stand-in.
    ASSERT_TRUE(MakeDirectory(Path("tools")).ok());
    ASSERT_TRUE(WriteStringToFile(Path("tools/marker"), "").ok());
    ASSERT_TRUE(syscalls::symlink(FakeScript(), Path("tools/sh")).ok());
  }

  void TearDown() override { RemoveAll(work_); }

  // The stand-in for cov-lcov.sh, as Bazel's runfiles name it.
  static std::string FakeScript() {
    std::string path = TestEnvironmentValue("FAKE_COV_SCRIPT");
    if (!path.starts_with('/')) {
      absl::StatusOr<std::string> here = syscalls::getcwd();
      EXPECT_TRUE(here.ok()) << here.status();
      path = absl::StrCat(here.ok() ? *here : ".", "/", path);
    }
    return path;
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(work_, "/", name);
  }

  bool Exists(std::string_view name) const { return FileSize(Path(name)).ok(); }

  CoverageCollection Collection(std::string_view tar) {
    EXPECT_TRUE(WriteStringToFile(Path("disk"), tar).ok());
    return {.disk = Path("disk"),
            .host_tools = Path("tools/marker"),
            .script = "cov-lcov.sh",
            .llvm_profdata = "profdata",
            .llvm_cov = "cov",
            .coverage_dir = Path("coverage"),
            .name = "uml-//t:a b",
            .lcov_copy_dir = Path("copy"),
            .objects = {"obj1", "obj2"}};
  }

  std::string work_;
};

TEST_F(CovCollectTest, ProfilesAreExtractedByTheirLastNameComponent) {
  std::string tar = absl::StrCat(
      TarEntry("./", "", '5'), TarEntry("./a.profraw", "AAA"),
      TarEntry("sub/b.profraw", std::string(kLongProfileBytes, 'B')), TarEnd());
  ASSERT_TRUE(WriteStringToFile(Path("disk"), tar).ok());
  absl::StatusOr<int> count = ExtractProfiles(Path("disk"), Path("raw"));
  ASSERT_TRUE(count.ok()) << count.status();
  EXPECT_EQ(*count, 2);
  EXPECT_EQ(*ReadFileToString(Path("raw/a.profraw")), "AAA");
  EXPECT_EQ(ReadFileToString(Path("raw/b.profraw"))->size(), kLongProfileBytes);
}

TEST_F(CovCollectTest, ADiskNobodyWroteHasNoProfiles) {
  ASSERT_TRUE(
      WriteStringToFile(Path("disk"), std::string(kUnwrittenDiskBytes, '\0'))
          .ok());
  absl::StatusOr<int> count = ExtractProfiles(Path("disk"), Path("raw"));
  ASSERT_TRUE(count.ok()) << count.status();
  EXPECT_EQ(*count, 0);
}

TEST_F(CovCollectTest, ATruncatedTarIsAnError) {
  std::string tar = TarEntry("a.profraw", std::string(2 * kBlock, 'A'));
  tar.resize(kCutAtBytes);
  ASSERT_TRUE(WriteStringToFile(Path("disk"), tar).ok());
  EXPECT_EQ(ExtractProfiles(Path("disk"), Path("raw")).status().code(),
            absl::StatusCode::kDataLoss);
}

TEST_F(CovCollectTest, ASizeThatIsNotOctalIsAnError) {
  std::string tar = TarEntry("a.profraw", "A");
  tar[kSizeOffset] = 'x';
  ASSERT_TRUE(WriteStringToFile(Path("disk"), tar).ok());
  EXPECT_EQ(ExtractProfiles(Path("disk"), Path("raw")).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(CovCollectTest, AMissingDiskIsAnError) {
  EXPECT_EQ(ExtractProfiles(Path("none"), Path("raw")).status().code(),
            absl::StatusCode::kNotFound);
}

TEST_F(CovCollectTest, TheNameIsMadeSafeForAFile) {
  EXPECT_EQ(CoverageFileName("uml-//t:a b"), "uml-__t_a_b.dat");
}

TEST_F(CovCollectTest, TheScriptGetsTheProfilesAndItsLcovLandsInCoverageDir) {
  CoverageCollection collection =
      Collection(absl::StrCat(TarEntry("x.profraw", "X"), TarEnd()));
  absl::Status status = CollectCoverage(collection);
  ASSERT_TRUE(status.ok()) << status;
  absl::StatusOr<std::string> lcov =
      ReadFileToString(Path("coverage/uml-__t_a_b.dat"));
  ASSERT_TRUE(lcov.ok()) << lcov.status();
  // The script ran as the declared tools' sh, with their directory as PATH.
  EXPECT_EQ(*lcov, absl::StrCat("cov-lcov.sh profdata cov obj1 obj2\nPATH=",
                                Path("tools"), "\nx.profraw\n"));
  EXPECT_EQ(*ReadFileToString(Path("copy/uml-__t_a_b.dat")), *lcov);
  EXPECT_FALSE(Exists("disk")) << "the disk was not removed";
}

TEST_F(CovCollectTest, RawProfilesAreKeptWhenAsked) {
  CoverageCollection collection =
      Collection(absl::StrCat(TarEntry("x.profraw", "X"), TarEnd()));
  collection.keep_profraw = true;
  ASSERT_TRUE(CollectCoverage(collection).ok());
  EXPECT_EQ(*ReadFileToString(Path("copy/profraw/x.profraw")), "X");
}

TEST_F(CovCollectTest, RawProfilesAreNotKeptUnlessAsked) {
  CoverageCollection collection =
      Collection(absl::StrCat(TarEntry("x.profraw", "X"), TarEnd()));
  ASSERT_TRUE(CollectCoverage(collection).ok());
  EXPECT_FALSE(Exists("copy/profraw"));
}

TEST_F(CovCollectTest, ADiskWithNoProfileStillRunsTheScript) {
  CoverageCollection collection = Collection(std::string(kBlock, '\0'));
  ASSERT_TRUE(CollectCoverage(collection).ok());
  EXPECT_EQ(*ReadFileToString(Path("coverage/uml-__t_a_b.dat")),
            absl::StrCat("cov-lcov.sh profdata cov obj1 obj2\nPATH=",
                         Path("tools"), "\n"));
}

// The runs of one test (a power-cut test's boots) keep their profiles in one
// directory: the second run merges into it, as `cp -r` did.
TEST_F(CovCollectTest, RawProfilesOfASecondRunAreKeptBesideTheFirsts) {
  CoverageCollection first =
      Collection(absl::StrCat(TarEntry("x.profraw", "X"), TarEnd()));
  first.keep_profraw = true;
  ASSERT_TRUE(CollectCoverage(first).ok());
  CoverageCollection second =
      Collection(absl::StrCat(TarEntry("y.profraw", "Y"), TarEnd()));
  second.keep_profraw = true;
  ASSERT_TRUE(CollectCoverage(second).ok());
  EXPECT_EQ(*ReadFileToString(Path("copy/profraw/x.profraw")), "X");
  EXPECT_EQ(*ReadFileToString(Path("copy/profraw/y.profraw")), "Y");
}

TEST_F(CovCollectTest, AFailingScriptFailsTheCollection) {
  CoverageCollection collection = Collection(std::string(kBlock, '\0'));
  collection.llvm_profdata = "fail";
  absl::Status status = CollectCoverage(collection);
  EXPECT_FALSE(status.ok());
  EXPECT_TRUE(
      absl::StrContains(status.ToString(), "could not be turned into lcov"))
      << status;
}

TEST_F(CovCollectTest, AScriptThatCannotStartFailsTheCollection) {
  CoverageCollection collection = Collection(std::string(kBlock, '\0'));
  collection.host_tools = Path("no-such-tools/marker");
  EXPECT_FALSE(CollectCoverage(collection).ok());
}

}  // namespace
}  // namespace dcfs
