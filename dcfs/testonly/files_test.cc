// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/files.h"

#include <fcntl.h>
#include <sys/socket.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

// A directory of its own on the guest's disk (TEST_TMPDIR).
std::string NewDirectory(std::string_view name) {
  std::string dir =
      absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"), "/", name);
  EXPECT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  return dir;
}

void Touch(const std::string &path) {
  ASSERT_THAT(syscalls::open(path, O_WRONLY | O_CREAT, 0644), IsOk());
}

TEST(ListDirectoryTest, NamesAreSortedBytesWithoutDots) {
  std::string dir = NewDirectory("names");
  Touch(dir + "/b");
  Touch(dir + "/a\nc");
  Touch(dir + "/\xff");
  EXPECT_THAT(testonly::ListDirectory(dir),
              IsOkAndHolds(ElementsAre("a\nc", "b", "\xff")));
}

TEST(ListDirectoryTest, AMissingDirectoryIsNotFound) {
  EXPECT_THAT(testonly::ListDirectory(absl::StrCat(::testing::TempDir(), "/x")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(WriteStringToFileTest, ReplacesTheFileWithTheText) {
  std::string path = NewDirectory("write") + "/f";
  // chosen: more than one 4 KiB page, so the write is not one block.
  constexpr size_t kTextBytes = 10000;
  std::string text(kTextBytes, 'y');
  ASSERT_THAT(testonly::WriteStringToFile(path, "longer, to be replaced"),
              IsOk());
  ASSERT_THAT(testonly::WriteStringToFile(path, text), IsOk());
  EXPECT_THAT(testonly::ReadFileToString(path), IsOkAndHolds(text));
}

TEST(MakeTempDirectoryTest, EachCallMakesANewEmptyDirectory) {
  std::string parent = NewDirectory("temp");
  ASSERT_OK_AND_ASSIGN(std::string first,
                       testonly::MakeTempDirectory(parent, "t."));
  ASSERT_OK_AND_ASSIGN(std::string second,
                       testonly::MakeTempDirectory(parent, "t."));
  EXPECT_NE(first, second);
  EXPECT_TRUE(absl::StartsWith(first, absl::StrCat(parent, "/t.")));
  EXPECT_THAT(testonly::ListDirectory(first), IsOkAndHolds(ElementsAre()));
}

TEST(ReadAllTest, ReadsEverythingUpToTheEnd) {
  // chosen: more than two of ReadAll's 4 KiB reads (files.h), so the loop
  // goes round more than twice; sent in two halves.
  constexpr size_t kContentsBytes = 10000;
  constexpr size_t kHalfBytes = kContentsBytes / 2;
  std::string contents(kContentsBytes, 'x');
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(syscalls::send(pair.first, contents.data(), kHalfBytes, 0),
              IsOk());
  ASSERT_THAT(syscalls::send(pair.first, contents.data(), kHalfBytes, 0),
              IsOk());
  ASSERT_THAT(pair.first.Close(), IsOk());
  EXPECT_THAT(testonly::ReadAll(pair.second), IsOkAndHolds(contents));
}

}  // namespace
}  // namespace dcfs
