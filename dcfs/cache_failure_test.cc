// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a start makes of the record of a cache whose disk failed
// (dcfs/cache_failure.h). That a daemon makes one, and that a mount is refused
// for it, is poison_cache_test's.
#include "dcfs/cache_failure.h"

#include <fcntl.h>
// SIGXFSZ and SIG_IGN: misc-include-cleaner attributes the POSIX macros to
// this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/resource.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Optional;

constexpr std::string_view kCacheDb = "/var/lib/dcfs/a.db";
constexpr uint32_t kOne = 45;
constexpr uint32_t kOther = 46;

// A record that names `connections`.
auto Names(auto connections) {
  return IsOkAndHolds(Optional(Field(&CacheFailure::connections, connections)));
}

class CacheFailureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(tmp_, syscalls::mkdtemp("/tmp/cache_failure_XXXXXX"));
    ASSERT_THAT(MakeDirectory(absl::StrCat(tmp_, "/run")), IsOk());
    ASSERT_THAT(MakeDirectory(absl::StrCat(tmp_, "/fusectl")), IsOk());
    ASSERT_OK_AND_ASSIGN(fusectl_, Directory("fusectl"));
    ASSERT_OK_AND_ASSIGN(database_,
                         BackingOpenat(DirFd::kCwd, absl::StrCat(tmp_, "/db"),
                                       O_RDWR | O_CREAT, 0600));
    ASSERT_NO_FATAL_FAILURE(NewRun());
  }

  absl::StatusOr<FileDescriptor> Directory(std::string_view name) {
    return BackingOpenat(DirFd::kCwd, absl::StrCat(tmp_, "/", name),
                         O_PATH | O_DIRECTORY);
  }

  // Another process that looks at the record of the same database.
  void NewRun() {
    ASSERT_OK_AND_ASSIGN(FileDescriptor run, Directory("run"));
    record_ = std::make_unique<CacheFailureRecord>(std::move(run), kCacheDb);
  }

  void Fails(const CacheFailure &failure) {
    ASSERT_THAT(record_->Write(absl::UnavailableError("disk I/O error"),
                               failure.connections),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(NewRun());
  }

  absl::Status Start() {
    return RefuseFailedCache(*record_, kCacheDb, database_, fusectl_);
  }

  std::string tmp_;
  FileDescriptor fusectl_;
  FileDescriptor database_;
  absl_nullable std::unique_ptr<CacheFailureRecord> record_;
};

TEST_F(CacheFailureTest, TheRecordIsOfOneDatabaseAndNamesItsConnections) {
  EXPECT_THAT(record_->Read(), IsOkAndHolds(Eq(std::nullopt)));
  ASSERT_NO_FATAL_FAILURE(Fails({.connections = {{kOne, kOther}}}));
  EXPECT_THAT(record_->Read(), Names(Optional(ElementsAre(kOne, kOther))));
  ASSERT_OK_AND_ASSIGN(FileDescriptor run, Directory("run"));
  EXPECT_THAT(CacheFailureRecord(std::move(run), "/var/lib/dcfs/b.db").Read(),
              IsOkAndHolds(Eq(std::nullopt)));

  ASSERT_NO_FATAL_FAILURE(Fails({.connections = std::vector<uint32_t>()}));
  EXPECT_THAT(record_->Read(), Names(Optional(ElementsAre())));
  ASSERT_NO_FATAL_FAILURE(Fails({.connections = std::nullopt}));
  EXPECT_THAT(record_->Read(), Names(Eq(std::nullopt)));
}

// As a full /run leaves it: the file is there, and tells of the failure alone.
TEST_F(CacheFailureTest, ARecordCutShortNamesNoConnections) {
  ASSERT_NO_FATAL_FAILURE(Fails({.connections = {{kOne, kOther}}}));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       ListDirectory(absl::StrCat(tmp_, "/run")));
  ASSERT_THAT(names, ElementsAre(HasSubstr(".failed")));
  std::string path = absl::StrCat(tmp_, "/run/", names.front());
  for (std::string_view text :
       {"", "connections: 4", "x\n", "connections: x\n"}) {
    ASSERT_THAT(WriteStringToFile(path, text), IsOk());
    EXPECT_THAT(record_->Read(), Names(Eq(std::nullopt))) << text;
  }
}

// A /run with no place left: that the file is there says enough.
TEST_F(CacheFailureTest, ARecordThatCannotBeWrittenOutStillRefusesAStart) {
  ASSERT_THAT(WriteStringToFile(absl::StrCat(tmp_, "/db"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(struct rlimit was, syscalls::getrlimit(RLIMIT_FSIZE));
  ASSERT_THAT(syscalls::sigaction(SIGXFSZ, SIG_IGN), IsOk());
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_FSIZE,
                                  {.rlim_cur = 0, .rlim_max = was.rlim_max}),
              IsOk());
  absl::Status written =
      record_->Write(absl::UnavailableError("disk I/O error"), std::nullopt);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_FSIZE, was), IsOk());

  EXPECT_EQ(StatusToErrno(written), EFBIG) << written;
  EXPECT_FALSE(record_->IsMade());
  EXPECT_THAT(Start(), StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(CacheFailureTest, ARecordThatCannotBeMadeSaysSo) {
  ASSERT_THAT(
      BackingUnlinkat(DirFd::kCwd, absl::StrCat(tmp_, "/run"), AT_REMOVEDIR),
      IsOk());
  absl::Status written =
      record_->Write(absl::UnavailableError("disk I/O error"), std::nullopt);
  EXPECT_EQ(StatusToErrno(written), ENOENT) << written;
  EXPECT_FALSE(record_->IsMade());
}

TEST_F(CacheFailureTest, AStartRefusesARecordThatItCannotRead) {
  std::string path = record_->Path();
  ASSERT_THAT(
      MakeDirectory(absl::StrCat(tmp_, "/run", path.substr(path.rfind('/')))),
      IsOk());
  EXPECT_EQ(StatusToErrno(Start()), EISDIR);
}

TEST_F(CacheFailureTest, AStartRefusesTheDatabaseUntilTheRecordHasGone) {
  ASSERT_THAT(WriteStringToFile(absl::StrCat(tmp_, "/db"), "x"), IsOk());
  EXPECT_THAT(Start(), IsOk());
  ASSERT_NO_FATAL_FAILURE(Fails({.connections = std::vector<uint32_t>()}));

  for (int start = 0; start < 2; ++start) {
    EXPECT_THAT(Start(),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         AllOf(HasSubstr(kCacheDb), HasSubstr("reboot"),
                               HasSubstr("delete the database"))));
  }
  ASSERT_THAT(record_->Remove(), IsOk());
  EXPECT_THAT(Start(), IsOk());
}

TEST_F(CacheFailureTest, ANewDatabaseIsTakenOnceNoEarlierMountLives) {
  std::string connection = absl::StrCat(tmp_, "/fusectl/", kOther);
  ASSERT_THAT(MakeDirectory(connection), IsOk());
  ASSERT_NO_FATAL_FAILURE(Fails({.connections = {{kOne, kOther}}}));

  EXPECT_THAT(Start(),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr(absl::StrCat("connection, ", kOther)),
                             HasSubstr(record_->Path()))));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, connection, AT_REMOVEDIR), IsOk());
  EXPECT_THAT(Start(), IsOk());
  // The failure was the old database's.
  EXPECT_THAT(record_->Read(), IsOkAndHolds(Eq(std::nullopt)));
}

TEST_F(CacheFailureTest, ANewDatabaseIsRefusedIfTheEarlierMountsAreNotKnown) {
  ASSERT_NO_FATAL_FAILURE(Fails({.connections = std::nullopt}));
  EXPECT_THAT(Start(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                HasSubstr("reboot")));
}

}  // namespace
}  // namespace dcfs
