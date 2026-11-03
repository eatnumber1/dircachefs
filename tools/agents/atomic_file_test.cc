// SPDX-License-Identifier: MIT
#include "tools/agents/atomic_file.h"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/types.h>

#include <atomic>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman_io.h"

namespace dcfs::agents {
namespace {

// The modes and sizes the tests use.
constexpr mode_t kFileMode = 0644;
constexpr mode_t kRestrictedMode = 0640;
constexpr mode_t kDirMode = 0755;
constexpr mode_t kTestUmask = 0022;
constexpr mode_t kModeBits = 07777;
constexpr size_t kOneMiB = size_t{1} << 20;
// The file size limit of the failed-write test, and a write past it.
constexpr rlim_t kFileSizeLimit = 1024;
constexpr size_t kPastTheLimit = 4096;
// The bound of the bounded-read tests: smaller than a read chunk, so that the
// byte past it is in the first read.
constexpr size_t kBound = 10;

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AnyOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

class AtomicFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/atomic_file.XXXXXX"));
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  // A path under the temporary root.
  std::string Path(std::string_view name) const {
    return absl::StrCat(root_, "/", name);
  }

  std::string root_;
};

// open(2) masks the mode of a created file with the process's umask (umask(2)),
// so the test fixes the umask and puts the old one back: the mode read back is
// the mode asked for, whatever the machine's default is.
TEST_F(AtomicFileTest, WritesTheContentAndTheModeAskedFor) {
  mode_t old_umask = syscalls::umask(kTestUmask);
  absl::Cleanup restore = [old_umask] { syscalls::umask(old_umask); };

  ASSERT_THAT(WriteFileAtomically(root_, "note", "hello", kRestrictedMode),
              IsOk());
  EXPECT_THAT(ReadFileContents(Path("note")),
              IsOkAndHolds(std::string("hello")));
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(Path("note")));
  EXPECT_EQ(st.st_mode & kModeBits, kRestrictedMode);
}

TEST_F(AtomicFileTest, LeavesNoTempFileBehind) {
  ASSERT_THAT(WriteFileAtomically(root_, "report.json", "{}", kFileMode),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, ElementsAre("report.json"));
}

TEST_F(AtomicFileTest, ReplacesAnExistingFileWhole) {
  ASSERT_THAT(WriteFileAtomically(root_, "data", "old contents", kFileMode),
              IsOk());
  ASSERT_THAT(WriteFileAtomically(root_, "data", "new", kFileMode), IsOk());
  EXPECT_THAT(ReadFileContents(Path("data")), IsOkAndHolds(std::string("new")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, ElementsAre("data"));
}

// A write that must not replace (Existing::kRefuse) onto a name that is taken
// is AlreadyExists, the file there is untouched and the temp file is gone; onto
// a free name it writes as usual.
TEST_F(AtomicFileTest, ARefusedReplacementLeavesTheExistingFileAlone) {
  ASSERT_THAT(WriteFileAtomically(root_, "data", "old", kFileMode), IsOk());
  EXPECT_THAT(
      WriteFileAtomically(root_, "data", "new", kFileMode, Existing::kRefuse),
      StatusIs(absl::StatusCode::kAlreadyExists));
  EXPECT_THAT(ReadFileContents(Path("data")), IsOkAndHolds(std::string("old")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, ElementsAre("data"));
}

TEST_F(AtomicFileTest, AWriteThatRefusesReplacementWritesAFreeName) {
  EXPECT_THAT(
      WriteFileAtomically(root_, "data", "new", kFileMode, Existing::kRefuse),
      IsOk());
  EXPECT_THAT(ReadFileContents(Path("data")), IsOkAndHolds(std::string("new")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, ElementsAre("data"));
}

TEST_F(AtomicFileTest, OverwritesAStaleTempFile) {
  // A crashed write leaves its temp file behind; the next write starts from
  // that name (O_TRUNC), so the stale bytes never reach the final file.
  ASSERT_OK_AND_ASSIGN(FileDescriptor stale,
                       syscalls::open(Path(".data.tmp"),
                                      O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  ASSERT_THAT(foreman::WriteAll(stale, "bytes of a crashed write"), IsOk());
  ASSERT_THAT(stale.Close(), IsOk());

  ASSERT_THAT(WriteFileAtomically(root_, "data", "fresh", kFileMode), IsOk());
  EXPECT_THAT(ReadFileContents(Path("data")),
              IsOkAndHolds(std::string("fresh")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, ElementsAre("data"));
}

// A name is one component of `directory`: "a/b" would write outside the
// directory given, "." and ".." name directories, and a leading '.' is
// reserved for the temp files (`.NAME.tmp`) and the hidden files readers
// skip. Refused before anything is created.
TEST_F(AtomicFileTest, ARefusedNameCreatesNothing) {
  for (std::string_view name : {"", "a/b", ".hidden", ".", ".."}) {
    EXPECT_THAT(WriteFileAtomically(root_, name, "data", kFileMode),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << "name: \"" << name << "\"";
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, IsEmpty());
}

TEST_F(AtomicFileTest, AMissingDirectoryIsNotFoundAndCreatesNothing) {
  EXPECT_THAT(WriteFileAtomically(Path("missing"), "data", "x", kFileMode),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, IsEmpty());
}

TEST_F(AtomicFileTest, OneMebibyteOfDataRoundTrips) {
  // Bytes that vary along the file, so a truncated or partial write cannot
  // round-trip.
  std::string data(kOneMiB, '\0');
  for (size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<char>(i);
  }

  ASSERT_THAT(WriteFileAtomically(root_, "blob", data, kFileMode), IsOk());
  EXPECT_THAT(ReadFileContents(Path("blob")), IsOkAndHolds(data));
}

// read(2) of a directory fails with EISDIR (read(2), "ERRORS"): the read loop
// returns that error and not a partial string.
TEST_F(AtomicFileTest, AReadThatFailsReturnsItsError) {
  EXPECT_THAT(ReadFileContents(root_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// A write past RLIMIT_FSIZE fails with EFBIG (setrlimit(2)); the process gets
// SIGXFSZ too (signal(7)), which is ignored for the test so that the write
// returns the error. The temp file exists by then and must be removed.
TEST_F(AtomicFileTest, AFailedWriteRemovesTheTempFile) {
  ASSERT_OK_AND_ASSIGN(struct rlimit old_limit,
                       syscalls::getrlimit(RLIMIT_FSIZE));
  void (*old_handler)(int) = signal(SIGXFSZ, SIG_IGN);
  absl::Cleanup restore = [&old_limit, old_handler] {
    syscalls::setrlimit(RLIMIT_FSIZE, old_limit).IgnoreError();
    static_cast<void>(signal(SIGXFSZ, old_handler));
  };
  struct rlimit small = old_limit;
  small.rlim_cur = kFileSizeLimit;
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_FSIZE, small), IsOk());

  std::string data(kPastTheLimit, 'x');
  EXPECT_THAT(WriteFileAtomically(root_, "big", data, kFileMode), Not(IsOk()));

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(names, IsEmpty());
}

TEST_F(AtomicFileTest, AReadOfAMissingFileIsNotFound) {
  EXPECT_THAT(ReadFileContents(Path("absent")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(AtomicFileTest, AFailedRenameRemovesTheTempFile) {
  // rename(2) refuses (EISDIR) a file renamed onto a directory, which is the
  // one failure after the temp file exists that a caller can arrange without
  // fault injection: the destination name is taken by a directory. It holds a
  // file so that the test can show the directory is left as it was.
  ASSERT_THAT(syscalls::mkdir(Path("taken"), kDirMode), IsOk());
  ASSERT_THAT(
      WriteFileAtomically(Path("taken"), "inside", "occupied", kFileMode),
      IsOk());

  EXPECT_THAT(WriteFileAtomically(root_, "taken", "data", kFileMode),
              StatusIs(absl::StatusCode::kFailedPrecondition));

  // The temp file is gone and the occupying directory is untouched.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> root_names,
                       testonly::ListDirectory(root_));
  EXPECT_THAT(root_names, ElementsAre("taken"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> taken_names,
                       testonly::ListDirectory(Path("taken")));
  EXPECT_THAT(taken_names, ElementsAre("inside"));
}

// The bounded read of what another party writes (ReadBoundedRegularFile): a
// regular file is read whole up to the bound, and one byte past it when the
// file is larger, so the caller's parser sees the excess and refuses it.
TEST_F(AtomicFileTest, ABoundedReadReturnsAFileWithinTheBoundWhole) {
  ASSERT_THAT(WriteFileAtomically(root_, "small", "0123456789", kFileMode),
              IsOk());
  ASSERT_THAT(WriteFileAtomically(root_, "empty", "", kFileMode), IsOk());
  EXPECT_THAT(ReadBoundedRegularFile(Path("small"), kBound),
              IsOkAndHolds(std::string("0123456789")));
  EXPECT_THAT(ReadBoundedRegularFile(Path("empty"), kBound),
              IsOkAndHolds(std::string()));
}

TEST_F(AtomicFileTest, ABoundedReadStopsOneByteAfterTheBound) {
  ASSERT_THAT(
      WriteFileAtomically(root_, "big", std::string(kOneMiB, 'x'), kFileMode),
      IsOk());
  EXPECT_THAT(ReadBoundedRegularFile(Path("big"), kBound),
              IsOkAndHolds(std::string(kBound + 1, 'x')));
}

TEST_F(AtomicFileTest, ABoundedReadOfAMissingFileIsNotFound) {
  EXPECT_THAT(ReadBoundedRegularFile(Path("absent"), kBound),
              StatusIs(absl::StatusCode::kNotFound));
}

// A FIFO with no writer blocks an open(2) without O_NONBLOCK for ever
// (fifo(7)): the bounded read refuses it, and the test returns only because the
// open does not block.
TEST_F(AtomicFileTest, ABoundedReadRefusesAFifoWithoutBlocking) {
  ASSERT_THAT(
      backing::Mknodat(DirFd::Cwd(), Path("fifo"), S_IFIFO | kFileMode, 0),
      IsOk());
  EXPECT_THAT(ReadBoundedRegularFile(Path("fifo"), kBound),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not a regular file")));
}

TEST_F(AtomicFileTest, ABoundedReadRefusesADirectory) {
  EXPECT_THAT(ReadBoundedRegularFile(root_, kBound),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not a regular file")));
}

// A symlink is not followed (O_NOFOLLOW): a link to a regular file is refused
// as not a regular file, not reported as a missing file (a reader that waits
// for a missing file would wait for ever).
TEST_F(AtomicFileTest, ABoundedReadDoesNotFollowASymlink) {
  ASSERT_THAT(WriteFileAtomically(root_, "target", "contents", kFileMode),
              IsOk());
  ASSERT_THAT(syscalls::symlink(Path("target"), Path("link")), IsOk());
  EXPECT_THAT(ReadBoundedRegularFile(Path("link"), kBound),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not a regular file")));
}

// The size of the two contents of the alternation test: 64 KiB, more than one
// read chunk (4 KiB), so that a reader crosses read boundaries.
constexpr size_t kAlternatedBytes = 64 << 10;

// The writer's writes: chosen, enough alternations that a reader reading
// while the writer works (microseconds per read, against a write that fsyncs
// twice) crosses several of them.
constexpr int kWriterWrites = 64;

// The reader's own bound: the loop also ends on the writer's completion, so
// the bound exists only so that a writer thread that never ends cannot hang
// the test past Bazel's `small` timeout (60 s,
// https://bazel.build/reference/test-encyclopedia, "Test timeout").
constexpr int kMaxReads = 100000;

// rename(2) replaces the destination "so that there is no point at which
// another process attempting to access newpath will find it missing": a
// reader of the final name sees the old file or the whole new one, never
// part. The reader is bounded and sleeps never; the writer alternates two
// different 64 KiB contents under it.
TEST_F(AtomicFileTest, AConcurrentReaderSeesOnlyWholeContents) {
  std::string first(kAlternatedBytes, 'a');
  std::string second(kAlternatedBytes, 'b');
  // The file exists before the reader starts, so the reader's every open
  // finds the file (the writer's first rename has nothing to replace).
  ASSERT_THAT(WriteFileAtomically(root_, "alternating", first, kFileMode),
              IsOk());

  std::atomic<bool> writer_done{false};
  std::atomic<int> failed_writes{0};
  std::thread writer([&] {
    for (int i = 0; i < kWriterWrites; ++i) {
      const std::string &content = i % 2 == 0 ? second : first;
      if (!WriteFileAtomically(root_, "alternating", content, kFileMode).ok()) {
        failed_writes.fetch_add(1);
      }
    }
    writer_done.store(true);
  });
  // The thread is joined on every path out of the scope: a joinable thread at
  // scope exit would terminate the test binary.
  auto join = absl::Cleanup([&] {
    if (writer.joinable()) writer.join();
  });

  // An open of the final name answers with the old or the new file, and the
  // descriptor keeps that one file, so the bytes read must be exactly one of
  // the two contents.
  int reads = 0;
  while (!writer_done.load() && reads < kMaxReads) {
    absl::StatusOr<std::string> seen = ReadFileContents(Path("alternating"));
    ASSERT_THAT(seen, IsOk());
    EXPECT_THAT(*seen, AnyOf(first, second)) << "read #" << reads;
    ++reads;
  }

  // One whole read after the writer is done: the last content, whole.
  ASSERT_OK_AND_ASSIGN(std::string last, ReadFileContents(Path("alternating")));
  EXPECT_THAT(last, AnyOf(first, second));

  EXPECT_EQ(failed_writes.load(), 0);
}

// Two writers that refuse replacement (Existing::kRefuse) of the same name
// must not share a temporary path: one writer finding another writer's temp
// file present must not truncate or replace it, and the final file must not
// be corrupted by the other writer's operations.
TEST_F(AtomicFileTest, ARefusedWriteDoesNotShareItsTempPathWithAnotherWriter) {
  std::string first = "first writer's in-progress temp";
  std::string second = "second writer's complete content";

  ASSERT_OK_AND_ASSIGN(FileDescriptor w1,
                       syscalls::open(Path(".data.tmp"),
                                      O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  ASSERT_THAT(foreman::WriteAll(w1, first), IsOk());

  // A concurrent writer of the same name with Existing::kRefuse must use its
  // own per-writer temp file, not truncate or rename the other writer's temp.
  ASSERT_THAT(
      WriteFileAtomically(root_, "data", second, kFileMode, Existing::kRefuse),
      IsOk());

  // Writer 1 writes more data to its in-progress descriptor. If the second
  // writer shared the temp path, this write would corrupt the final file.
  ASSERT_THAT(foreman::WriteAll(w1, " extra bytes"), IsOk());
  ASSERT_THAT(w1.Close(), IsOk());

  // The final file must be the second writer's content, whole and uncorrupted.
  EXPECT_THAT(ReadFileContents(Path("data")), IsOkAndHolds(second));

  // The second writer finding the first's temp did not replace or remove it;
  // the first writer's temp is still in place with its full content.
  EXPECT_THAT(ReadFileContents(Path(".data.tmp")),
              IsOkAndHolds(absl::StrCat(first, " extra bytes")));
}

}  // namespace
}  // namespace dcfs::agents
