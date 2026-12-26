// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// File-reader errors depend on the kernel, so these tests run in QEMU.
// Pure parsing and request precedence stay in pynfs_parser_test.cc.
#include <fcntl.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/pynfs/pynfs_files.h"
#include "third_party/pynfs/pynfs_tests.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::NotNull;
using ::testing::SizeIs;

std::string TestPath(std::string_view name) {
  return absl::StrCat(::testing::TempDir(), "/pynfs_tests_", name);
}

void WriteFile(const std::string &path, std::string_view text) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor file,
      syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  EXPECT_THAT(syscalls::write(file, text.data(), text.size()),
              IsOkAndHolds(text.size()));
}

TEST(ReadPynfsTestList, ReadsTheCheckedInShape) {
  std::string path = TestPath("shape");
  WriteFile(path, "# header\nLOCK1\n# why\n\nLOCK2\n");
  EXPECT_THAT(ReadPynfsTestList(path),
              IsOkAndHolds(ElementsAre("LOCK1", "LOCK2")));
}

TEST(ReadPynfsTestList, ReadsALineLongerThanOneRead) {
  // Two of bedrock/subprocess.cc:ReadAll's 4096-byte reads.
  std::string code(8192, 'L');
  std::string path = TestPath("long");
  WriteFile(path, absl::StrCat(code, "\n"));
  EXPECT_THAT(ReadPynfsTestList(path), IsOkAndHolds(ElementsAre(code)));
}

TEST(ReadPynfsTestList, RejectsAMissingList) {
  std::string path = TestPath("missing");
  auto result = ReadPynfsTestList(path);
  EXPECT_THAT(result, StatusIs(absl::StatusCode::kNotFound, HasSubstr(path)));
  EXPECT_THAT(GetErrnoFromStatus(result.status()), IsOkAndHolds(ENOENT));
}

TEST(ReadPynfsTestList, RejectsAReadError) {
  // A directory opens read-only, but reading it fails: the list must not be
  // accepted with the lines read before the error.
  std::string path = ::testing::TempDir();
  auto result = ReadPynfsTestList(path);
  EXPECT_THAT(result,
              StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr(path)));
  EXPECT_THAT(GetErrnoFromStatus(result.status()), IsOkAndHolds(EISDIR));
}

TEST(ReadPynfsTestList, RejectsAnEmptyList) {
  std::string path = TestPath("empty");
  WriteFile(path, "# only comments\n\n");
  EXPECT_THAT(
      ReadPynfsTestList(path),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr(path), HasSubstr("names no test codes"))));
}

constexpr std::string_view kLock18 =
    "LOCK18 40 FAILURE FAILURE can only concatenate str (not \"bytes\") to "
    "str | pynfs str+bytes TypeError, tests nothing\n";

TEST(ReadPynfsBaseline, ReadsTheFileAndNamesAMissingOne) {
  std::string path = TestPath("baseline");
  WriteFile(path, absl::StrCat("# header\n", kLock18));
  EXPECT_THAT(ReadPynfsBaseline(path), IsOkAndHolds(SizeIs(1)));
  auto result = ReadPynfsBaseline(TestPath("baseline_missing"));
  EXPECT_THAT(result, StatusIs(absl::StatusCode::kNotFound,
                               HasSubstr("baseline_missing")));
  EXPECT_THAT(GetErrnoFromStatus(result.status()), IsOkAndHolds(ENOENT));
}

TEST(ReadPynfsBaseline, PreservesTheReadErrorsCodePathAndErrno) {
  std::string path = ::testing::TempDir();
  auto result = ReadPynfsBaseline(path);
  EXPECT_THAT(result,
              StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr(path)));
  EXPECT_THAT(GetErrnoFromStatus(result.status()), IsOkAndHolds(EISDIR));
}

TEST(ReadPynfsBaseline, NamesTheFileAndTheParsersTextForAMalformedEntry) {
  std::string path = TestPath("baseline_malformed");
  WriteFile(path, "# header\nLOCK1 40 FAILURE FAILURE a message and a why\n");
  EXPECT_THAT(ReadPynfsBaseline(path),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr(path), HasSubstr("no bar"),
                             HasSubstr("LOCK1 40 FAILURE FAILURE a message"))));
}

PynfsOutcome Result(PynfsClass outcome, std::string_view msg) {
  return PynfsOutcome{outcome, absl::ZeroDuration(), std::string(msg)};
}

TEST(ReadPynfsBaseline, ReadsAMessageLongerThanOneRead) {
  // Two of bedrock/subprocess.cc:ReadAll's 4096-byte reads.
  std::string message(8192, 'm');
  std::string path = TestPath("long_baseline");
  WriteFile(path, absl::StrCat("LOCK1 40 FAILURE FAILURE ", message,
                               " | a long message\n"));
  ASSERT_OK_AND_ASSIGN(std::vector<PynfsBaselineEntry> entries,
                       ReadPynfsBaseline(path));
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK1",
                                Result(PynfsClass::kFailure, message),
                                Result(PynfsClass::kFailure, message)),
              NotNull());
}

TEST(SelectPynfsRequest, AnOverrideIsNeverReadFromTheList) {
  EXPECT_THAT(SelectPynfsRequest({"LOCK1"}, {"LOCK2"}, "/does/not/exist"),
              IsOkAndHolds(ElementsAre("LOCK1")));
  EXPECT_THAT(SelectPynfsRequest({}, {"LOCK2"}, "/does/not/exist"),
              IsOkAndHolds(ElementsAre("LOCK2")));
}

TEST(SelectPynfsRequest, TheListIsTheLastFallback) {
  std::string path = TestPath("fallback");
  WriteFile(path, "LOCK3\n");
  EXPECT_THAT(SelectPynfsRequest({}, {}, path),
              IsOkAndHolds(ElementsAre("LOCK3")));
}

}  // namespace
}  // namespace dcfs
