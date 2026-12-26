// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// mke2fs, run with the checked-in mke2fs.conf (MKE2FS_CONFIG), produces the
// ext4 feature set the config names, never what the host's /etc/mke2fs.conf or
// a default of the build says. `mke2fs -t ext4` is what mkfs.ext4 does, and
// debugfs reads the superblock, so the host's e2fsprogs is not needed.
#include <sys/types.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::IsSupersetOf;
using ::testing::Not;

using Features = absl::btree_set<std::string>;

constexpr off_t kMebibyte = 1 << 20;

// e2fsprogs 1.47.4's own default profile, which the checked-in config
// reproduces.
Features ExpectedFeatures() {
  return {"64bit",
          "dir_index",
          "dir_nlink",
          "ext_attr",
          "extent",
          "extra_isize",
          "filetype",
          "flex_bg",
          "has_journal",
          "huge_file",
          "large_file",
          "metadata_csum",
          "metadata_csum_seed",
          "orphan_file",
          "resize_inode",
          "sparse_super"};
}

// The value of the line `key = value`, or "" if `line` is not one of `key`.
std::string_view ValueOf(std::string_view line, std::string_view key) {
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(line, absl::MaxSplits('=', 1));
  if (absl::StripAsciiWhitespace(parts.first) != key) return "";
  return absl::StripAsciiWhitespace(parts.second);
}

// The features `config` asks for on ext4: base_features and those of the ext4
// stanza.
Features ConfiguredFeatures(std::string_view config) {
  Features features;
  bool in_ext4 = false;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    std::string_view value = ValueOf(line, "base_features");
    if (ValueOf(line, "ext4") == "{") in_ext4 = true;
    if (in_ext4 && value.empty()) value = ValueOf(line, "features");
    if (absl::StripAsciiWhitespace(line) == "}") in_ext4 = false;
    for (std::string_view feature :
         absl::StrSplit(value, ',', absl::SkipWhitespace())) {
      features.emplace(absl::StripAsciiWhitespace(feature));
    }
  }
  return features;
}

// Runs the program at `path`; an exit status other than 0 is an error with
// what it printed.
absl::StatusOr<std::string> Run(
    std::string_view path, const std::vector<std::string> &args,
    const std::vector<std::pair<std::string, std::string>> &environment = {}) {
  ASSIGN_OR_RETURN(ScriptOutcome outcome,
                   RunScript(path, args, {.environment = environment}));
  if (outcome.exit_code != 0) {
    return InternalErrorBuilder()
           << path << ": exit status " << outcome.exit_code << ": "
           << outcome.output;
  }
  return outcome.output;
}

// Makes a sparse file of `size` bytes named `name` in the test's directory
// with an ext4 made under the mke2fs profile `config`, and returns its path.
absl::StatusOr<std::string> MakeExt4(std::string_view name, off_t size,
                                     const std::string &config) {
  std::string image = absl::StrCat(ScriptEnv("TEST_TMPDIR"), "/", name);
  RETURN_IF_ERROR(ScriptWriteFile(image, ""));
  RETURN_IF_ERROR(BackingTruncate(image, size));
  RETURN_IF_ERROR(Run(ScriptPathFromEnv("MKE2FS"),
                      {"-q", "-F", "-t", "ext4", image},
                      {{"MKE2FS_CONFIG", config}})
                      .status());
  return image;
}

// The value of the line `field: value` of the superblock of `image`.
absl::StatusOr<std::string> SuperblockField(const std::string &image,
                                            std::string_view field) {
  ASSIGN_OR_RETURN(
      std::string stats,
      Run(ScriptPathFromEnv("DEBUGFS"), {"-R", "show_super_stats -h", image}));
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    if (absl::ConsumePrefix(&line, absl::StrCat(field, ":"))) {
      return std::string(absl::StripAsciiWhitespace(line));
    }
  }
  return NotFoundErrorBuilder()
         << image << " has no '" << field << "' line: " << stats;
}

absl::StatusOr<Features> FeaturesOf(const std::string &image) {
  ASSIGN_OR_RETURN(std::string features,
                   SuperblockField(image, "Filesystem features"));
  return Features(absl::StrSplit(features, ' ', absl::SkipEmpty()));
}

// An edit of the config without this test's expectation fails, and the
// reverse.
TEST(Mke2fsConfTest, TheConfigNamesTheExpectedFeatures) {
  ASSERT_OK_AND_ASSIGN(std::string config,
                       ScriptReadFile(ScriptPathFromEnv("CONF")));
  EXPECT_EQ(ConfiguredFeatures(config), ExpectedFeatures());
}

TEST(Mke2fsConfTest, AnExt4HasTheFeaturesOfTheConfig) {
  ASSERT_OK_AND_ASSIGN(
      std::string image,
      MakeExt4("features.img", 256 * kMebibyte, ScriptPathFromEnv("CONF")));
  ASSERT_OK_AND_ASSIGN(Features features, FeaturesOf(image));
  EXPECT_EQ(features, ExpectedFeatures());
}

// Test images resemble a real disk: 1.47.4's own "small" and "floppy" profiles
// would give 1 KiB blocks below 512 MiB and 3 MiB.
TEST(Mke2fsConfTest, EverySizeHasBlocksOf4096Bytes) {
  for (off_t mebibytes : {2, 64, 256}) {
    SCOPED_TRACE(absl::StrCat(mebibytes, " MiB"));
    ASSERT_OK_AND_ASSIGN(
        std::string image,
        MakeExt4(absl::StrCat("blocks", mebibytes, ".img"),
                 mebibytes * kMebibyte, ScriptPathFromEnv("CONF")));
    ASSERT_OK_AND_ASSIGN(std::string block_size,
                         SuperblockField(image, "Block size"));
    EXPECT_EQ(block_size, "4096");
  }
}

// The environment variable decides, not a file of the host or a path in the
// binary: another config gives another result.
TEST(Mke2fsConfTest, AnotherConfigGivesOtherFeatures) {
  std::string config = absl::StrCat(ScriptEnv("TEST_TMPDIR"), "/other.conf");
  ASSERT_THAT(ScriptWriteFile(config,
                              "[fs_types]\n"
                              "\text4 = {\n"
                              "\t\tfeatures = has_journal,extent\n"
                              "\t}\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string image,
                       MakeExt4("other.img", 256 * kMebibyte, config));
  ASSERT_OK_AND_ASSIGN(Features features, FeaturesOf(image));
  EXPECT_THAT(features, IsSupersetOf({"has_journal", "extent"}));
  EXPECT_THAT(features, Not(Contains("orphan_file")));
}

}  // namespace
}  // namespace dcfs
