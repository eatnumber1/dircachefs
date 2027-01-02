// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks that every test of DirCacheFS runs under: the invariant checker
// finds each violation, and the counters and comparisons tell the truth.

#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep (RENAME_EXCHANGE)
#include <linux/fuse.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cache_vs_backing.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fake_bookkeeping.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/phase1_order_log.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;

// --- Runtime invariant checks --------------------------------------------
//
// Each test breaks one invariant on purpose and expects the checker the
// fixture installs (dcfs/testonly/invariant_checker.h) to abort, naming the
// invariant and the request. What breaks it is the test's own doing (a
// transaction it opens, a row it rewrites, DirCacheFS bookkeeping it
// shows the checker through InvariantChecker::TamperBookkeeping, a copy of
// the bookkeeping DirCacheFS reports with one entry changed), inside the
// death test's child, so that the fixture's own checks at DESTROY still
// pass: no production code is faulted. The child is a fresh process
// ("threadsafe" style), which runs the test again with a cache of its own:
// a forked one would share the parent's database file and its WAL index,
// and what it broke would reach the parent's DESTROY.

class DirCacheFSDeathTest : public DirCacheFSTest {
 protected:
  DirCacheFSDeathTest() {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    // The child makes the files again, with other inode numbers, and the
    // message that is expected of it names a nodeid.
    counted_nodeids_ = true;
  }

  // Runs `request`, which must die of `violation`.
  static void ExpectViolation(absl::FunctionRef<void()> request,
                              const std::string &violation) {
    // gtest's EXPECT_DEATH expands to an unchecked fprintf and an unbraced if.
    // NOLINTNEXTLINE(cert-err33-c,readability-inconsistent-ifelse-braces)
    EXPECT_DEATH(request(), violation);
  }
};

// A regex for "in request <op> nodeid <id>" in a violation's message.
std::string InRequest(std::string_view op, InodeId id) {
  return absl::StrCat("in request ", op, " nodeid ", id, "[,)]");
}

TEST_F(DirCacheFSDeathTest, TransactionOpenAtABackingSyscall) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  // Its GETATTR must reach the backing file (open_by_handle_at).
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("BEGIN"), IsOk());
        Getattr(f);
      },
      "invariant violated: FAILED_PRECONDITION: "
      "no-transaction-at-backing-call: a transaction is "
      "open.*open_by_handle_at.*" +
          InRequest("GETATTR", f));
}

TEST_F(DirCacheFSDeathTest, StatementMidStepAtABackingSyscall) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  EXPECT_DEATH(
      {
        // A read cursor part way through its rows holds a read transaction.
        absl::StatusOr<sqlite3::Statement> cursor =
            sqlite3::Statement::Prepare(db_, "SELECT id FROM inodes");
        ASSERT_THAT(cursor, IsOk());
        ASSERT_THAT(cursor->Step(), IsOkAndHolds(true));
        Getattr(f);
      },
      "invariant violated: FAILED_PRECONDITION: "
      "no-transaction-at-backing-call: a statement is "
      "part way through its rows: SELECT id FROM inodes.*" +
          InRequest("GETATTR", f));
}

TEST_F(DirCacheFSDeathTest, TransactionOpenAtARequestEnd) {
  Start();
  // The root's attributes are cached: its GETATTR makes no backing syscall.
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("BEGIN"), IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: no-transaction-at-request-end: "
      "a transaction is "
      "open.*" +
          InRequest("GETATTR", kRootInode));
}

// no-phase-1-refusal: d's entries change during an unlink's or rename's
// resolve in d, which the kernel's lock on d rules out: here a rename in d
// from the resolve's probe (as formal/'s finding rename_stale_source has
// it), or a create of the root's begun outside any request and still in
// flight. The code that verified refused the phase 1; the code that does
// not would act on a stale resolve.
class NoPhase1RefusalDeathTest : public DirCacheFSDeathTest {
 protected:
  // d with "a" and "c", "a"'s dentry gone, so that its resolve probes.
  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/a"));
    WriteFile(Path("d/c"));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
    ASSERT_THAT(MarkUnknown(ctx_, d_, std::vector<std::string>{"a"}), IsOk());
  }

  std::string Changed(std::string_view op) const {
    return absl::StrCat(
        "invariant violated: FAILED_PRECONDITION: no-phase-1-refusal: the "
        "entries of directory ",
        d_, " changed between the request's start and its phase 1.*",
        InRequest(op, d_));
  }

  InodeId d_ = 0;
};

TEST_F(NoPhase1RefusalDeathTest, EntriesChangedDuringAnUnlinksResolve) {
  Build();
  ExpectViolation(
      [this] {
        MutateDuringFills(1, [this](int) { Rename(d_, "c", d_, "a"); });
        Unlink(d_, "a");
      },
      Changed("UNLINK"));
}

TEST_F(NoPhase1RefusalDeathTest, EntriesChangedDuringARenamesResolve) {
  Build();
  ExpectViolation(
      [this] {
        MutateDuringFills(1, [this](int) { Rename(d_, "c", d_, "a"); });
        Rename(d_, "a", d_, "b");
      },
      Changed("RENAME"));
}

// A create of the root's, begun outside any request, is in flight when the
// request in the root reaches its phase 1.
std::string ChangingAtPhase1(std::string_view op) {
  return absl::StrCat(
      "invariant violated: FAILED_PRECONDITION: no-phase-1-refusal: the "
      "entries of directory 1 are changing \\(1 in flight\\) at the phase "
      "1.*",
      InRequest(op, kRootInode));
}

TEST_F(NoPhase1RefusalDeathTest, EntriesChangingAtAnUnlinksPhase1) {
  AssertMayWaitForDisk();
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(Id("a"), IsOk());
  ExpectViolation(
      [this] {
        absl::StatusOr<Mutation> other = BeginCreate(ctx_, kRootInode, "x");
        ASSERT_THAT(other, IsOk());
        Unlink(kRootInode, "a");
      },
      ChangingAtPhase1("UNLINK"));
}

TEST_F(NoPhase1RefusalDeathTest, EntriesChangingAtARenamesPhase1) {
  AssertMayWaitForDisk();
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(Id("a"), IsOk());
  ExpectViolation(
      [this] {
        absl::StatusOr<Mutation> other = BeginCreate(ctx_, kRootInode, "x");
        ASSERT_THAT(other, IsOk());
        Rename(kRootInode, "a", kRootInode, "b");
      },
      ChangingAtPhase1("RENAME"));
}

// The dirty-set bug phase 1's fast path could hide: an inode taken for
// durably dirty that has no dirty row, so that a phase 1 skips its insert.
TEST_F(DirCacheFSDeathTest, MutationInFlightWithoutADirtyRow) {
  Start();
  ASSERT_THAT(Dirty(), Not(Contains(kRootInode)));
  EXPECT_DEATH(
      {
        ctx_.dirty.durable.insert({kRootInode, DirtyNeeds::kChanged});
        Mkdir(kRootInode, "d");
      },
      "invariant violated: FAILED_PRECONDITION: dirty-set: inode 1 has a "
      "mutation in "
      "flight but no dirty row.*" +
          InRequest("MKDIR", kRootInode));
}

TEST_F(DirCacheFSDeathTest, DurablyDirtyWithoutADirtyRow) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_DEATH(
      {
        ctx_.dirty.durable.insert({f, DirtyNeeds::kChanged});
        Getattr(f);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: dirty-set: inode ",
                   f,
                   " is in Context::dirty.durable but has no dirty "
                   "row.*",
                   InRequest("GETATTR", f)));
}

// The fill rule (RecordChild): a row a fill inserts
// under a directory with a mutation's mark must be born with one too.
TEST_F(DirCacheFSDeathTest, AFillInsertsAnUnmarkedRowUnderAMarkedDirectory) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  const InodeId root[] = {kRootInode};
  ASSERT_THAT(MarkDirty(ctx_, root), IsOk());
  EXPECT_DEATH(
      ctx_.events->ChildRowRecorded(ctx_, kRootInode, f,
                                    /*filled=*/true, /*created=*/true),
      absl::StrCat("invariant violated: FAILED_PRECONDITION: dirty-set: inode ",
                   f,
                   " was inserted by a fill of directory 1, which "
                   "has a mutation's dirty row, but has none"));
}

TEST_F(DirCacheFSDeathTest, DirtySetSaidEmptyButIsNot) {
  Start();
  // A checked request first: the checker has read the table by now, so the
  // row below reaches it through the update hook alone.
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  EXPECT_DEATH(
      {
        ctx_.dirty.any = false;
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: dirty-set: Context::dirty.any "
      "is false "
      "but the dirty table has rows.*" +
          InRequest("GETATTR", kRootInode));
}

// The atime-only half of dirty-set, and held-unknown.
TEST_F(DirCacheFSDeathTest, DirtyAtimeSaidEmptyButIsNot) {
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  // A checked request first, as in DirtySetSaidEmptyButIsNot.
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  // A read and the last release: an atime-only row.
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  EXPECT_DEATH(
      {
        ctx_.dirty.atime = false;
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: dirty-set: "
      "Context::dirty.atime is false "
      "but the dirty table has atime-only rows.*" +
          InRequest("GETATTR", kRootInode));
}

// A dirty row written by SQL on the connection, between two requests, is
// seen by the update hook too: with the flag forged, the next request's end
// finds it.
TEST_F(DirCacheFSTest, ADirtyRowInsertedBetweenRequestsIsSeen) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(
      db_.Exec("INSERT INTO dirty VALUES (1, 'mutation', 1, 0, 1, 0, NULL)"),
      IsOk());
  ctx_.dirty.any = false;
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.any is false "
                                 "but the dirty table has rows")));
  ctx_.dirty.any = true;
}

TEST_F(DirCacheFSTest, AnAtimeRowInsertedBetweenRequestsIsSeen) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(
      db_.Exec("INSERT INTO dirty VALUES (1, 'atime', 1, 0, 1, 0, NULL)"),
      IsOk());
  ctx_.dirty.atime = false;
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.atime is false "
                                 "but the dirty table has atime-only rows")));
  ctx_.dirty.atime = true;
}

// answer-marks: a mark that a request leaves behind has every later answer of
// the file built twice.
// No proof, and none was tried: what is looked at is what the checker, which
// only tests run, says after a request of all of dcfs over a real database.
TEST_F(DirCacheFSTest, AMarkLeftBehindIsAViolation) {
  Start();
  checker_->RecordViolations(true);
  {
    AnswerMark mark(ctx_.answers, kRootInode);
    EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  }
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr("answer-marks: inode 1 is marked")));
  {
    AllAnswerMark mark(ctx_.answers);
    EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  }
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr("answer-marks: inode 1 is marked"),
                          HasSubstr("answer-marks: all files are marked")));
}

// held-unknown (formal/dcfs.tla, HeldUnknown): a held file's attributes
// are never recorded as current.
TEST_F(DirCacheFSTest, HeldFileWithCurrentAttributesIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE inodes SET attrs_valid = 1 WHERE id = ", f)),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(absl::StrCat(
                  "held-unknown: inode ", f,
                  " is held but its attributes are recorded as current"))));
}

// known-copy-only-when-held: a file open for writing keeps no copy of its
// attributes in its held_inodes row (formal/dcfs_atime.tla, FOpenW and
// WriterLeavesMark: a writer's last release is never clean).
TEST_F(DirCacheFSTest, AWriterWithACopyOfTheAttributesIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  // The writable open wrote its written hold, with no copy.
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE held_inodes SET copied = 1 WHERE inode = ", f)),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(absl::StrCat(
                  "known-copy-only-when-held: inode ", f,
                  " is open for writing but its held_inodes row keeps a "
                  "copy of its attributes"))));
}

// known-copy-only-when-held (formal/dcfs.tla, KnownCopyOnlyWhenHeld): a
// held_inodes row, and so a copy of attributes, exists only for an inode
// with a row (the foreign key's cascade; here bypassed).
TEST_F(DirCacheFSTest, AHeldRowOfNoInodeIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_THAT(db_.Exec("PRAGMA foreign_keys = OFF"), IsOk());
  ASSERT_THAT(
      db_.Exec("INSERT INTO held_inodes (inode, copied) VALUES (999, 0)"),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("known-copy-only-when-held: held_inodes row "
                                 "of inode 999, which has no row")));
}

// held-row: a held_inodes row stands for a hold of this run. Two rows no
// open holds (written behind dcfs here): the smaller inode is named.
TEST_F(DirCacheFSTest, AHeldRowNoOpenHoldsIsAViolation) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("INSERT INTO held_inodes (inode, copied) VALUES (",
                            g, ", 0), (", f, ", 0)")),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr(absl::StrCat(
                  "held-row: held_inodes row of inode ", std::min(f, g),
                  ", which no open of this run holds"))));
}

// held-row: a removed record's row stands for no hold of this run unless
// it is the written hold a resolve's reinstatement wrote (ReinstateInode),
// which the settle puts in written_. An open's hold there (the kind turned
// behind dcfs here, as the reinstatement writes it, and the settle failing)
// is a violation.
TEST_F(DirCacheFSTest, AnOpensHeldRowOfAnUnsettledRelinkIsAViolation) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER opens_kind AFTER INSERT ON "
                       "held_inodes BEGIN UPDATE held_inodes SET written = 0 "
                       "WHERE inode = NEW.inode; END"),
              IsOk());
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");  // The checker's look, at its end.
  observers_->Remove(corrupt.get());
  ASSERT_THAT(db_.Exec("DROP TRIGGER opens_kind"), IsOk());
  RepairRows();
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  ASSERT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(false)));
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(
                  absl::StrCat("held-row: held_inodes row of inode ", tmp.id,
                               ", which no open of this run holds"))));
}

// held-row: a file held only for reading has its held_inodes row (here
// deleted behind dcfs).
TEST_F(DirCacheFSTest, AHoldForReadingWithNoHeldRowIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec("DELETE FROM held_inodes"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr(absl::StrCat(
                  "held-row: inode ", f,
                  " is held for reading but has no held_inodes row"))));
}

// The held-row and written-kind checks look at the inodes that may have
// changed at a request's end (the update hook's rows, the differences of
// the sets, an allowance), not at all of them. Each of the next four has
// its fault on a file that the request does not name and that no set of
// the checker changed in it: only the file's rows changed, behind dcfs and
// between requests, or an allowance on it ended.

// held-row: a hold's row deleted behind it, with another file's hold
// beside it, which the request ends with.
TEST_F(DirCacheFSTest, ADeletedHeldRowOfOneOfTwoHoldsIsAViolation) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(g, O_RDONLY).first.error, 0);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(checker_->violations(), IsEmpty());
  ASSERT_THAT(
      db_.Exec(absl::StrCat("DELETE FROM held_inodes WHERE inode = ", f)),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr(absl::StrCat(
                  "held-row: inode ", f,
                  " is held for reading but has no held_inodes row"))));
}

// Two at once: a check names the first and ends there, and the next one
// still names the other, though nothing of it changed in between.
TEST_F(DirCacheFSTest, TheSecondOfTwoDeletedHeldRowsIsNamedAfterTheFirst) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(g, O_RDONLY).first.error, 0);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(checker_->violations(), IsEmpty());
  auto violation = [](InodeId id) {
    return HasSubstr(
        absl::StrCat("held-row: inode ", id,
                     " is held for reading but has no held_inodes row"));
  };
  ASSERT_THAT(db_.Exec("CREATE TEMP TABLE kept AS SELECT * FROM held_inodes"),
              IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM held_inodes"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(), ElementsAre(violation(std::min(f, g))));
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "INSERT INTO held_inodes SELECT * FROM kept WHERE inode = ",
                  std::min(f, g))),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(), Contains(violation(std::max(f, g))));
}

// written-kind: a written hold's kind turned off behind its file, which is
// in written_.
TEST_F(DirCacheFSTest, AWrittenHoldTurnedOffBehindItIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(checker_->violations(), IsEmpty());
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE held_inodes SET written = 0 WHERE inode = ", f)),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr(
                  absl::StrCat("written-kind: inode ", f,
                               " is in written_ but has no written hold"))));
}

// The row the checker keeps from the update hook is what a rolled-back
// savepoint left, not what its last statement wrote: the kind is turned
// off, turned on again inside a savepoint, and the savepoint rolled back.
TEST_F(DirCacheFSTest, ARolledBackSavepointOfAHeldRowLeavesItsFormerKind) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(checker_->violations(), IsEmpty());
  ASSERT_THAT(db_.ExecScript(absl::StrCat(
                  "BEGIN; UPDATE held_inodes SET written = 0 WHERE inode = ", f,
                  "; SAVEPOINT undone; UPDATE held_inodes SET written = 1 ",
                  "WHERE inode = ", f, "; ROLLBACK TO undone; COMMIT")),
              IsOk());
  ASSERT_THAT(HeldWritten(f), IsOkAndHolds(Optional(false)));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr(
                  absl::StrCat("written-kind: inode ", f,
                               " is in written_ but has no written hold"))));
}

// and the other way: a savepoint rolled back over a row's deletion leaves
// the row, and no violation is named for the hold that has it.
TEST_F(DirCacheFSTest, ARolledBackDeletionOfAHeldRowIsNoViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(db_.ExecScript(absl::StrCat(
                  "BEGIN; SAVEPOINT undone; DELETE FROM held_inodes WHERE ",
                  "inode = ", f, "; ROLLBACK TO undone; COMMIT")),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// held-row: the written hold a resolve's reinstatement wrote stands for no
// hold of this run only until the settle, which is the removed record's
// (IsRemoved); the record gone with no settle ends the allowance, with
// nothing changed in the sets the checker compares and no row touched.
TEST_F(DirCacheFSTest, AnUnsettledReinstatedHoldsAllowanceEndingIsAViolation) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  ASSERT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  // The row stays corrupt, so that the next settle fails too, and the
  // record is gone for the checker (not for dcfs) at the next request.
  std::string passed_by_the_allowance =
      absl::StrCat("held-row: held_inodes row of inode ", tmp.id,
                   ", which no open of this run holds");
  EXPECT_THAT(checker_->violations(),
              Not(Contains(HasSubstr(passed_by_the_allowance))));
  // By value: the checker keeps the function, and calls it at teardown too.
  checker_->TamperBookkeeping(
      [id = tmp.id](FakeBookkeeping &book) { book.removed.erase(id); });
  Getattr(kRootInode);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(passed_by_the_allowance)));
}

TEST_F(DirCacheFSDeathTest, AttributesCurrentWithNoLinks) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET nlink = 0 WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f, ": attributes recorded as current with nlink 0"));
}

TEST_F(DirCacheFSDeathTest, RefusedDentryWithoutAStub) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec("UPDATE dentries SET state = 'refused', inode = NULL "
                     "WHERE parent = 1 AND name = CAST('f' AS BLOB)"),
            IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: dentry \"f\" of "
      "inode 1 is "
      "refused but has no subvolume row");
}

TEST_F(DirCacheFSDeathTest, NonRootGenerationZero) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET fuse_gen = 0 WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: identity: inode ",
                   f, " has FUSE generation 0"));
}

TEST_F(DirCacheFSDeathTest, AttributesCurrentWhileOpenForWriting) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET attrs_valid = 1 WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but its attributes are "
          "recorded as current"));
}

TEST_F(DirCacheFSDeathTest, OpenForWritingWithoutADirtyRow) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
            IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but has no dirty row"));
}

TEST_F(DirCacheFSDeathTest, OpenForWritingButNotInWritten) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.written.erase(f); });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but not in written_.*",
          InRequest("GETATTR", f)));
}

TEST_F(DirCacheFSDeathTest, ForgetOfMoreLookupsThanCounted) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      Forget(f, 2),
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: lookup-count: FORGET of 2 "
          "lookups of nodeid ",
          f, ", but 1 counted.*", InRequest("FORGET", f)));
}

// The same nodeid twice in one BATCH_FORGET counts as one FORGET of both.
TEST_F(DirCacheFSDeathTest, BatchForgetOfMoreLookupsThanCounted) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      BatchForget({{f, 1}, {f, 1}}),
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: lookup-count: FORGET of 2 "
          "lookups of nodeid ",
          f, ", but 1 counted.*", InRequest("BATCH_FORGET", f)));
}

TEST_F(DirCacheFSDeathTest, ZeroLookupCountKept) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.lookups[f] = 0; });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: lookup-count: nodeid ", f,
          " has a lookup count of 0"));
}

// A held descriptor dropped without telling the count. WrittenFiles keeps
// the count and the entries together, so the daemon cannot make this state
// and a request's check no longer counts the entries again; the check made
// as DESTROY begins (FuseDispatch::Destroy), before Destroy empties them,
// still does, and a bookkeeping that disagrees with itself fails it.
TEST_F(DirCacheFSDeathTest, HeldDescriptorDroppedBehindTheCount) {
  Start();
  Created f = Create(kRootInode, "f", O_RDWR);
  ASSERT_EQ(f.reply.error, 0);
  ASSERT_EQ(Release(f.id, f.fh).error, 0);
  ASSERT_TRUE(FakeBookkeeping::CopyOf(fs_->bookkeeping()).written.at(f.id));
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.written[f.id] = false; });
        EndSession(se_);
      },
      "invariant violated: FAILED_PRECONDITION: held-fds: held_fds_ is 1 but 0 "
      "entries of written_ hold a descriptor \\(in DESTROY\\)");
}

TEST_F(DirCacheFSDeathTest, RemovedRecordWithoutALookup) {
  Start();
  constexpr InodeId kGone = 12345;
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.removed.insert(kGone); });
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: removed-record: nodeid 12345 "
      "has a "
      "removed record but the kernel holds no lookup of it");
}

// The cost counters: FUSE requests by opcode, SQLite steps and
// transactions (durable ones apart), backing calls; the invariant
// checker's own statements are not the daemon's cost.
TEST_F(DirCacheFSTest, CostCounterCountsRequestsStepsAndTransactions) {
  WriteFile(Path("f"));
  Start();
  counter_.Reset();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  const CostCounter::Counts counts = counter_.counts();
  EXPECT_EQ(counts.requests.at("LOOKUP"), 2);
  EXPECT_EQ(counts.requests.at("MKDIR"), 1);
  EXPECT_GT(counts.steps, 0);
  EXPECT_GT(counts.transactions, 0);
  // The mkdir's phase 1 is durable: the root was not yet durably dirty.
  EXPECT_GE(counts.durable_transactions, 1);
  EXPECT_GT(counts.backing_calls, 0);
  // The checker's statements are left out.
  ASSERT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  EXPECT_EQ(counter_.counts().steps, counts.steps);
}

// A daemon killed right after it replied has no chance to run the end of its
// request: what the counters file says must not depend on whether it did. The
// request is in the file by its reply (Replied), not by its end, which comes
// after it: the file read here is that of a daemon killed after replying, with
// no CheckRequestEnd, and a request that began is counted before it replies.
TEST_F(DirCacheFSTest, CostCounterFileHasTheCountsOfARepliedRequest) {
  Start();
  std::string counters = Path("cost-counters");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::Cwd(), Path("."), O_RDONLY | O_DIRECTORY));
  CostCounter killed(dir, "cost-counters");
  ProtocolRequest request{.op = Op::kLookup};
  killed.CheckRequestBegin(ctx_, *Book(), request);
  killed.SqliteStep("SELECT 1");
  killed.SqliteTransaction(/*durable=*/true);
  killed.BackingCall(ctx_, "StatFd", absl::SourceLocation::current());
  killed.SqliteStep("SELECT 2");
  killed.Replied(ctx_, 0);
  // No CheckRequestEnd: the daemon is gone.
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(counters));
  EXPECT_EQ(text, killed.Text());
  EXPECT_THAT(text, HasSubstr("steps 2\n"));
  EXPECT_THAT(text, HasSubstr("transactions 1\n"));
  EXPECT_THAT(text, HasSubstr("durable_transactions 1\n"));
  EXPECT_THAT(text, HasSubstr("backing_calls 1\n"));
}

// A value is a plain decimal, never padded with zeros: the guest scripts do
// arithmetic on them in the shell ($(( ))), where 08 is an error and 010 is
// eight. Every opcode still has its
// line from the start, so a line that is there says nothing of whether its
// request came.
TEST_F(DirCacheFSTest, CostCounterValuesHaveNoLeadingZero) {
  Start();
  CostCounter counter;
  std::string empty = counter.Text();
  EXPECT_THAT(empty, HasSubstr("request.LOOKUP 0\n"));
  EXPECT_THAT(empty, HasSubstr("request.FORGET 0\n"));
  EXPECT_THAT(empty, HasSubstr("steps 0\n"));
  ProtocolRequest request{.op = Op::kLookup};
  constexpr int kRequests = 12;
  for (int i = 0; i < kRequests; ++i) {
    counter.CheckRequestBegin(ctx_, *Book(), request);
    counter.SqliteStep("SELECT 1");
  }
  request.op = Op::kReaddirplus;
  counter.CheckRequestBegin(ctx_, *Book(), request);
  std::string later = counter.Text();
  EXPECT_THAT(later, HasSubstr("request.LOOKUP 12\n"));
  EXPECT_THAT(later, HasSubstr("request.READDIRPLUS 1\n"));
  EXPECT_THAT(later, HasSubstr("steps 12\n"));
  // Every opcode up to the sentinel has its line.
  for (int op = 0; op < static_cast<int>(Op::kCount); ++op) {
    EXPECT_THAT(empty, HasSubstr(absl::StrCat(
                           "request.", OpName(static_cast<Op>(op)), " 0\n")));
  }
  for (std::string_view line : absl::StrSplit(later, '\n', absl::SkipEmpty())) {
    size_t space = line.rfind(' ');
    ASSERT_NE(space, std::string_view::npos) << line;
    std::string_view value = line.substr(space + 1);
    EXPECT_TRUE(value == "0" || !value.starts_with('0')) << line;
  }
}

// Records each lifetime step with what the daemon keeps after it.
class LifetimeAfter : public ProtocolEvents {
 public:
  struct Step {
    Ino id;
    LifetimeStep step;
    uint64_t arg;
    uint64_t lookups;
  };
  void LifetimeChanged(Context &, Ino id, LifetimeStep step, uint64_t arg,
                       LifetimeFn after) override {
    steps.push_back(
        {.id = id, .step = step, .arg = arg, .lookups = after().lookups});
  }
  std::vector<Step> steps;
};

// A FORGET of more lookups than dcfs counted (a reply it failed to count,
// or a kernel bug) is taken as the last, and logged: the shipped daemon's
// path, which the invariant checker's lookup-count check stops in the
// other tests (DirCacheFSDeathTest.ForgetOfMoreLookupsThanCounted), so the
// requests here go to a recorder instead.
TEST_F(DirCacheFSTest, AForgetOfMoreThanCountedIsTakenAsTheLast) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_EQ(Book()->Lookups(g), std::nullopt);
  LifetimeAfter after;
  AllLogCapture capture;
  ctx_.events = &after;
  Forget(f, 2);
  Forget(g, 1);
  ctx_.events = &NoProtocolEvents();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          absl::StrCat("FORGET of 2 lookups of nodeid ", f,
                                       ", but only 1 counted")),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          absl::StrCat("FORGET of 1 lookups of nodeid ", g,
                                       ", but only 0 counted")),
            1)
      << capture.Dump();
  EXPECT_THAT(
      after.steps,
      ElementsAre(
          AllOf(Field(&LifetimeAfter::Step::id, f),
                Field(&LifetimeAfter::Step::step, LifetimeStep::kForgot),
                Field(&LifetimeAfter::Step::arg, 2u),
                Field(&LifetimeAfter::Step::lookups, 0u)),
          AllOf(Field(&LifetimeAfter::Step::id, g),
                Field(&LifetimeAfter::Step::step, LifetimeStep::kForgot),
                Field(&LifetimeAfter::Step::lookups, 0u))));
  EXPECT_EQ(Book()->Lookups(f), std::nullopt);
  // Gone with it: the next lookup counts one again.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_THAT(Book()->Lookups(f), Optional(1u));
}

// lookup_nodes is the number of inodes the daemon holds a kernel lookup for
// (nlookup > 0), exact after each request: it rises with the LOOKUP that
// hands out a node, and falls with the FORGET that drops its last lookup.
TEST_F(DirCacheFSTest, CostCounterLookupNodesFollowsLookupsAndForgets) {
  WriteFile(Path("f"));
  Start();
  size_t before = Book()->LookupEntries();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Book()->LookupEntries(), before + 1);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before + 1, "\n")));
  // A second lookup of the same node is one more lookup, not one more node.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before + 1, "\n")));
  Forget(f, 1);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before + 1, "\n")));
  Forget(f, 1);
  ASSERT_EQ(Book()->LookupEntries(), before);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before, "\n")));
}

// An OPEN the daemon refuses is in request.OPEN and not in ok.OPEN; one it
// grants is in both: the kernel sends a RELEASE for the second only.
TEST_F(DirCacheFSTest, CostCounterOkCountsOnlyTheOpensThatSucceeded) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(counter_.Text(), HasSubstr("ok.OPEN 0\n"));
  auto [granted, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(granted.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.OPEN 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ok.OPEN 1\n"));
  // A directory is not opened for writing (EISDIR).
  ASSERT_NE(Open(kRootInode, O_WRONLY).first.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.OPEN 2\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ok.OPEN 1\n"));
}

// root_lookups is the root's own lookup count: a LOOKUP of ".." from a
// top-level directory hands the kernel the root's entry and raises it by one;
// a lookup of a child does not.
TEST_F(DirCacheFSTest, CostCounterRootLookupsCountsDotDotOfATopLevelDirectory) {
  Start();
  auto [made, dir] = Mkdir(kRootInode, "d");
  ASSERT_EQ(made.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("root_lookups 0\n"));
  ASSERT_EQ(Lookup(dir, "..").first.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("root_lookups 1\n"));
  ASSERT_EQ(Lookup(dir, "..").first.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("root_lookups 2\n"));
}

// A request is counted when it begins (request.) and again when its work is
// over (ended.): a waiter compares a RELEASE's two with its OPEN's.
TEST_F(DirCacheFSTest, CostCounterEndedCountsCompletedRequests) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  counter_.Reset();
  auto [opened, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.OPEN 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ended.OPEN 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ended.RELEASE 0\n"));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.RELEASE 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ended.RELEASE 1\n"));
}

// The sentinel of the enum has no name.
TEST(OpNameTest, TheSentinelHasNoName) {
  EXPECT_EQ(OpName(Op::kCount), "?");
  EXPECT_EQ(OpName(Op::kLookup), "LOOKUP");
}

// A daemon's file is named by its pid and the process's own start time (field
// 22 of /proc/<pid>/stat, in clock ticks since boot: an attribute of the
// process, not a reading of the clock; a pid that comes round again in a long
// guest starts later): it must not open the counts of an earlier daemon.
TEST_F(DirCacheFSTest, CostCounterFileOfAReusedPidHasAnotherName) {
  EXPECT_EQ(CountersFileIn("/tmp/c", 516, 1000), "/tmp/c/daemon.516.1000");
  EXPECT_NE(CountersFileIn("/tmp/c", 516, 1000),
            CountersFileIn("/tmp/c", 516, 2000));
}

// proc(5): the command name is in parentheses and may hold spaces and
// parentheses, so the fields are counted from the last ")": state is field 3,
// starttime field 22.
TEST_F(DirCacheFSTest, ProcessStartTicksIsField22OfProcStat) {
  constexpr int kFirstUnused = 4;  // state is field 3
  constexpr int kLastUnused = 21;
  constexpr int64_t kStart = 98765;
  std::string stat = "123 (ev il) x) S";
  for (int field = kFirstUnused; field <= kLastUnused; ++field) {
    absl::StrAppend(&stat, " ", field);
  }
  absl::StrAppend(&stat, " ", kStart, " 99 100\n");
  EXPECT_THAT(ProcessStartTicks(stat), testing::Optional(kStart));
  EXPECT_EQ(ProcessStartTicks("123 (x) S 1 2\n"), std::nullopt);
  EXPECT_EQ(ProcessStartTicks("no parenthesis"), std::nullopt);
}

// What the fault sweep calls after an injected fault: the checks as a status.
TEST_F(DirCacheFSTest, InvariantChecksReportAsAStatus) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  EXPECT_THAT(checker_->CheckBackingCall(ctx_), IsOk());
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  book.lookups[f] = 0;
  absl::Status all = checker_->CheckAll(ctx_, &book);
  EXPECT_EQ(all.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(all, StatusIs(absl::StatusCode::kFailedPrecondition,
                            ::testing::StartsWith("lookup-count: ")));
  book.lookups[f] = 1;
  EXPECT_THAT(checker_->CheckAll(ctx_, &book), IsOk());
}

// The checker names the same violation in every build: where a walk stops
// at the first violation, that is the smallest id, not the first one the
// hash table yields (which follows the binary's layout).
TEST_F(DirCacheFSTest, InvariantCheckerNamesTheSmallestInFlightId) {
  Start();
  // kCount ids with no dirty row, inserted in a scrambled order: kStep is
  // coprime to kCount, so the ids are a permutation of kFirst..kFirst+63.
  constexpr int64_t kFirst = 1000;
  constexpr int64_t kCount = 64;
  constexpr int64_t kStep = 37;
  for (int64_t i = 0; i < kCount; ++i) {
    ctx_.fills.inflight[kFirst + ((i * kStep) % kCount)] = 1;
  }
  EXPECT_THAT(checker_->CheckBackingCall(ctx_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith("dirty-set: inode 1000 ")));
  ctx_.fills.inflight.clear();
}

TEST_F(DirCacheFSTest, InvariantCheckerNamesTheSmallestLookuplessNodeid) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  constexpr Ino kFirst = 1000;
  constexpr Ino kEnd = kFirst + 64;
  for (Ino id = kFirst; id < kEnd; ++id) book.lookups[id] = 0;
  EXPECT_THAT(checker_->CheckAll(ctx_, &book),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith("lookup-count: nodeid 1000 ")));
}

// A sync point's one-statement clear, DELETE FROM dirty with no WHERE
// (SQLite's truncate optimisation, which its update hook does not see),
// dropping the row of an inode open for writing that the request does not
// name (a passthrough-written file: no WRITE reaches dcfs).
TEST_F(DirCacheFSDeathTest, DirtyRowOfAnOpenFileTruncatedAway) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but has no dirty row.*",
          InRequest("GETATTR", kRootInode)));
}

// The same for a durably dirty inode the request does not name.
TEST_F(DirCacheFSDeathTest, DurableDirtyRowTruncatedAway) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_TRUE(ctx_.dirty.durable.contains(kRootInode));
  // The new row is born durably dirty too; the checker names
  // whichever of the two it looks at first.
  ASSERT_TRUE(ctx_.dirty.durable.contains(d));
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: dirty-set: inode (1|", d,
          ") is in Context::dirty.durable but has no dirty row.*",
          InRequest("GETATTR", f)));
}

constexpr std::string_view kInsertStub =
    "INSERT INTO subvolumes (id, parent, name, fuse_gen, mode, nlink, uid, "
    "gid, rdev, size, blocks, blksize, atime_s, atime_ns, mtime_s, mtime_ns, "
    "ctime_s, ctime_ns, btime_s, btime_ns) VALUES (-5, 1, CAST('";

constexpr std::string_view kInsertStubEnd =
    "' AS BLOB), 7, 16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, 0)";

TEST_F(DirCacheFSDeathTest, StubWithoutARefusedDentry) {
  Start();
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(kInsertStub, "x", kInsertStubEnd)),
                    IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: stub [0-9]+ of "
      "dentry \"x\" of inode 1 "
      "whose dentry is missing");
}

TEST_F(DirCacheFSDeathTest, DentryWithAStubButNotRefused) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(kInsertStub, "f", kInsertStubEnd)),
                    IsOk());
        ASSERT_THAT(db_.Exec("UPDATE dentries SET inode = inode "
                             "WHERE parent = 1 AND name = CAST('f' AS BLOB)"),
                    IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: dentry \"f\" of "
      "inode 1 is present but "
      "has a stub");
}

TEST_F(DirCacheFSDeathTest, AttributesCurrentWithAColumnNull) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET mode = NULL WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f, ": attributes recorded as current with a column NULL"));
}

struct HalfABirthTime {
  std::string_view name;
  // What the row has in btime_s and btime_ns.
  std::string_view seconds;
  std::string_view nanoseconds;
};

class HalfABirthTimeDeathTest
    : public DirCacheFSDeathTest,
      public testing::WithParamInterface<HalfABirthTime> {};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, HalfABirthTimeDeathTest,
                         testing::Values(HalfABirthTime{"Seconds", "NULL", "5"},
                                         HalfABirthTime{"Nanoseconds", "5",
                                                        "NULL"}),
                         bedrock::CaseName());

// Schema v7 (btime design note, T19): an unknown birth time is both columns
// NULL, so exactly one of them NULL is a corrupt row. The check does not wait
// for the attributes to be recorded as current, and it names the pair, not
// "a column NULL".
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HalfABirthTimeDeathTest, OfAnInode) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ExpectViolation(
      [&] {
        EXPECT_THAT(
            db_.Exec(absl::StrCat(
                "UPDATE inodes SET btime_s = ", GetParam().seconds,
                ", btime_ns = ", GetParam().nanoseconds, " WHERE id = ", f)),
            IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f, ": btime_s and btime_ns are not both NULL or both set"));
}

TEST_F(DirCacheFSDeathTest, GenerationAbove32Bits) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat(
                "UPDATE inodes SET fuse_gen = 4294967296 WHERE id = ", f)),
            IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: identity: inode ",
                   f, " has FUSE generation 4294967296"));
}

TEST_F(DirCacheFSDeathTest, HeldDescriptorsAboveTheCap) {
  Start();
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [](FakeBookkeeping &book) { book.held_fds = 65; });
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: held-fds: held_fds_ is 65, "
      "above max_held_fds_ "
      "64");
}

TEST_F(DirCacheFSDeathTest, SharedFileWithNoRefs) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.shared.at(f).refs = 0; });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          "'s shared backing file has refs 0 and writable_refs 1"));
}

TEST_F(DirCacheFSDeathTest, SharedFileWithMoreWritableRefsThanRefs) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping([&](FakeBookkeeping &book) {
          book.shared.at(f).writable_refs = 2;
        });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          "'s shared backing file has refs 1 and writable_refs 2"));
}

// open-count, recorded at a request's end over a tampered copy of the
// bookkeeping (two read-only opens of f): a shared backing file counting
// one open fewer than the kernel holds (row F3013's join that counted
// nothing), open files whose shared backing file is gone (its undo that
// erased the other opens' entry), and a shared backing file no open file
// counts.
TEST_F(DirCacheFSTest, OpenCountComparesTheSharedFileWithTheOpenFiles) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  checker_->RecordViolations(true);
  struct Case {
    absl::AnyInvocable<void(FakeBookkeeping &)> tamper;
    std::string violation;
  };
  std::string shared =
      absl::StrCat("open-count: inode ", f, "'s shared backing file has refs ");
  Case cases[] = {
      {.tamper = [&](FakeBookkeeping &book) { book.shared.at(f).refs = 1; },
       .violation = absl::StrCat(shared,
                                 "1 and writable_refs 0 but the kernel holds "
                                 "2 open files, 0 writable, 0 more opening")},
      {.tamper = [&](FakeBookkeeping &book) { book.shared.erase(f); },
       .violation =
           absl::StrCat("open-count: inode ", f,
                        " has 2 open files but no shared backing file")},
      {.tamper = [&](FakeBookkeeping &book) { book.open_files.clear(); },
       .violation = absl::StrCat(shared,
                                 "2 and writable_refs 0 but the kernel holds "
                                 "0 open files, 0 writable, 0 more opening")},
  };
  for (Case &c : cases) {
    SCOPED_TRACE(c.violation);
    checker_->TamperBookkeeping(std::move(c.tamper));
    EXPECT_EQ(Getattr(f).first.error, 0);
    EXPECT_THAT(checker_->violations(), Contains(HasSubstr(c.violation)));
  }
  checker_->TamperBookkeeping({});
}

TEST_F(DirCacheFSDeathTest, WritableSharedFileNotOpenForWriting) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.open_for_write.erase(f); });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " has writable opens but is not open for writing"));
}

TEST_F(DirCacheFSDeathTest, OpenForWriteSetNotDirCacheFSs) {
  Start();
  absl::flat_hash_set<int64_t> other;
  EXPECT_DEATH(
      {
        ctx_.open_for_write = &other;
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: writable-open: "
      "Context::open_for_write is not "
      "DirCacheFS's set");
}

TEST_F(DirCacheFSDeathTest, RemovedRecordBesideAWrittenEntry) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping([&](FakeBookkeeping &book) {
          book.removed.insert(f);
          book.written[f] = false;
        });
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: removed-record: nodeid ", f,
          " has both a removed record and a written_ entry"));
}

// Startup's full check (after its probe of the recovered rows) finds what
// no request changed, and names itself.
TEST_F(DirCacheFSDeathTest, FullCheckAtStartup) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET nlink = 0 WHERE id = ", f)),
                    IsOk());
        ASSERT_THAT(Restart("boot"), IsOk());
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f,
                   ": attributes recorded as current with nlink 0 \\(in "
                   "Startup\\)"));
}

// Schema v5: a stub outlives its refusal while the name is unknown (a
// mutation's phase 1 forgot it, so that refusing it again keeps its
// nodeid), not once the name is recorded present or absent.
TEST_F(DirCacheFSTest, StubOfAnUnknownDentryIsLegal) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat(kInsertStub, "u", kInsertStubEnd)), IsOk());
  ASSERT_THAT(db_.Exec("INSERT INTO dentries (parent, name, state) "
                       "VALUES (1, CAST('u' AS BLOB), 'unknown')"),
              IsOk());
  EXPECT_THAT(checker_->CheckChanged(ctx_, Book(), {}), IsOk());
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM subvolumes WHERE id = -5"), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('u' AS BLOB)"),
              IsOk());
}

// Schema v7: the both-or-neither rule holds for a stub's birth time too, which
// `GetSubvolume` reads as unknown whenever the seconds are NULL.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HalfABirthTimeDeathTest, OfAStub) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ExpectViolation(
      [&] {
        EXPECT_THAT(
            db_.Exec(absl::StrCat(
                kInsertStub, "u",
                "' AS BLOB), 7, 16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, "
                "0, 0, ",
                GetParam().seconds, ", ", GetParam().nanoseconds, ")")),
            IsOk());
        EXPECT_THAT(db_.Exec("INSERT INTO dentries (parent, name, state) "
                             "VALUES (1, CAST('u' AS BLOB), 'unknown')"),
                    IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: stub [0-9]+: "
      "btime_s and btime_ns are not both NULL or both set");
}

// Schema v7 (btime design note, T18): attributes recorded as current may have
// no birth time (both columns NULL: the backing did not report one), where
// every other attribute column must be set.
TEST_F(DirCacheFSTest, AttributesCurrentWithAnUnknownBirthTimeAreLegal) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET btime_s = NULL, "
                                    "btime_ns = NULL WHERE id = ",
                                    f)),
              IsOk());
  EXPECT_THAT(checker_->CheckChanged(ctx_, Book(), {}), IsOk());
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  // The fixture's DESTROY checks again; leave the row as a v6 writer would.
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET btime_s = 0, "
                                    "btime_ns = 0 WHERE id = ",
                                    f)),
              IsOk());
}

// DESTROY's full check names itself, and finds a file that was still open
// for writing without its dirty row (Destroy ended its writes, so the dirty
// set's check names it, not the open's).
TEST_F(DirCacheFSDeathTest, FullCheckAtDestroy) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
            IsOk());
        EndSession(se_);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: dirty-set: inode ",
                   f,
                   " is in Context::dirty.durable but has no dirty row \\(in "
                   "DESTROY\\)"));
}

class IoOrderTest : public DirCacheFSTest {
 protected:
  static constexpr int kFiles = 30;

  // Makes the files "f00" .. "f29" on the backing, and after Start, looks
  // each up: their inodes with their names, in ascending order of the
  // inodes (not that of their names).
  void MakeFilesNamed(std::vector<std::pair<InodeId, std::string>> &files) {
    std::vector<std::string> names;
    names.reserve(kFiles);
    for (int i = 0; i < kFiles; ++i) {
      names.push_back(absl::StrFormat("f%02d", i));
      WriteFile(Path(names.back()));
    }
    Start();
    for (const std::string &name : names) {
      auto [lookup, entry] = Lookup(kRootInode, name);
      ASSERT_EQ(lookup.error, 0);
      files.emplace_back(static_cast<InodeId>(entry.nodeid), name);
    }
    absl::c_sort(files);
  }

  // As MakeFilesNamed: the names, and the inodes in ascending order.
  void MakeFiles(std::vector<std::string> &names, std::vector<InodeId> &ids) {
    std::vector<std::pair<InodeId, std::string>> files;
    ASSERT_NO_FATAL_FAILURE(MakeFilesNamed(files));
    for (const auto &[id, name] : files) {
      ids.push_back(id);
      names.push_back(name);
    }
  }
};

// DESTROY keeps the files still open for writing one inode after the
// other: each one's written hold becomes an open's (KeepHolds), logged here
// beside the phase-1 writes.
TEST_F(IoOrderTest, DestroyKeepsTheOpenFilesInInodeOrder) {
  std::vector<std::string> names;
  std::vector<InodeId> ids;
  ASSERT_NO_FATAL_FAILURE(MakeFiles(names, ids));
  for (InodeId id : std::views::reverse(ids)) {
    ASSERT_EQ(Open(id, O_WRONLY).first.error, 0);
  }
  ASSERT_THAT(StartPhase1OrderLog(db_), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER held_update AFTER UPDATE ON "
                       "main.held_inodes BEGIN INSERT INTO phase1_writes "
                       "(inode) VALUES (NEW.inode); END"),
              IsOk());
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> touched, Phase1Order(db_));
  EXPECT_THAT(touched, ElementsAreArray(ids));
}

// DESTROY reconciles the written files the kernel still held (it sends no
// FORGETs at unmount) in inode order: each one's dirty row, which a sync
// point cleared, is logged as it is written.
TEST_F(IoOrderTest, DestroyReconcilesWrittenFilesInInodeOrder) {
  std::vector<std::string> names;
  std::vector<InodeId> ids;
  ASSERT_NO_FATAL_FAILURE(MakeFiles(names, ids));
  for (InodeId id : std::views::reverse(ids)) {
    auto [open, fh] = Open(id, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  for (const std::string &name : names) AppendToFile(Path(name), "stored");
  ASSERT_THAT(StartPhase1OrderLog(db_), IsOk());
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> touched, Phase1Order(db_));
  EXPECT_THAT(touched, ElementsAreArray(ids));
}

// The last close of an unlinked file evicts it, and that is the backing
// filesystem's metadata I/O: dcfs lets go of the descriptors the kernel's
// nodeids pinned (removed objects, below) and of its open files in inode
// order. The descriptors' backing inodes are read from the closes
// (CloseRecorder).

// DESTROY lets go of the removed objects the kernel still held in inode
// order. Each file is replaced by another under its name after its lookup, so
// that its object has no row and its record holds the descriptor.
TEST_F(IoOrderTest, DestroyClosesTheRemovedObjectsInInodeOrder) {
  for (int i = 0; i < kFiles; ++i) WriteFile(Path(absl::StrFormat("g%02d", i)));
  std::vector<std::pair<InodeId, std::string>> files;
  ASSERT_NO_FATAL_FAILURE(MakeFilesNamed(files));
  std::vector<ino_t> expected;
  expected.reserve(files.size());
  for (const auto &[id, name] : files) {
    expected.push_back(BackingIno(name));
    std::string other = "g" + name.substr(1);
    ASSERT_EQ(Rename(kRootInode, other, kRootInode, name).error, 0);
    ASSERT_TRUE(fs_->bookkeeping().IsRemoved(id));
  }
  CloseRecorder recorder;
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(recorder.Among(expected), ElementsAreArray(expected));
}

// The daemon's destruction lets go of the open files' descriptors in inode
// order (DirCacheFS::~DirCacheFS).
TEST_F(IoOrderTest, DestructionClosesTheOpenFilesInInodeOrder) {
  std::vector<std::pair<InodeId, std::string>> files;
  ASSERT_NO_FATAL_FAILURE(MakeFilesNamed(files));
  std::vector<ino_t> expected;
  for (const auto &[id, name] : std::views::reverse(files)) {
    ASSERT_EQ(Open(id, O_RDONLY).first.error, 0);
  }
  expected.reserve(files.size());
  for (const auto &[id, name] : files) expected.push_back(BackingIno(name));
  EndSession(se_);
  se_ = nullptr;
  CloseRecorder recorder;
  fs_.reset();
  EXPECT_THAT(recorder.Among(expected), ElementsAreArray(expected));
}

// An open older than the run (the harness standing for a crash: StartRun
// under a live DirCacheFS) is left out, but only until it is released: a
// writable open of this run is checked again.
TEST_F(DirCacheFSDeathTest, OpenOlderThanTheRunIsLeftOutUntilReleased) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  absl::StatusOr<RowsToRecover> recovered =
      StartRun(ctx_, request_, "boot", kMountId);
  // Recovered; and taken out of the dirty set, as the first sync point
  // after the start would (the old open is not one of this run's).
  ASSERT_THAT(recovered, Recovers(Contains(f)));
  ASSERT_THAT(db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
              IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // Left out: no abort.
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
            IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but has no dirty row"));
}

// held-fds: the whole check counts the entries that hold a descriptor and
// compares the number with the count the run keeps. (A request's check does
// not: InvariantChecksDoNotWalkTheWrittenEntries.)
TEST_F(DirCacheFSTest, InvariantChecksCountTheHeldEntriesInTheWholeCheck) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  constexpr InodeId kFake = 1'000'000;
  book.written[kFake] = false;  // An entry holding no descriptor.
  ++book.held_fds;              // The count says one does.
  EXPECT_THAT(checker_->CheckAll(ctx_, &book),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith("held-fds: ")));
  --book.held_fds;
  EXPECT_THAT(checker_->CheckAll(ctx_, &book), IsOk());
}

// A request's end hands out no entry of written_ to the check, whatever
// their number. (A walk of every entry for each request, up to
// kRecountLimit, was 12 to 19% of the checking daemon's CPU in setid_diff,
// growing with the files written.)
TEST_F(DirCacheFSTest, InvariantChecksDoNotWalkTheWrittenEntries) {
  Start();
  auto visits_of_a_request_with = [&](size_t entries) {
    FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
    constexpr InodeId kFake = 1'000'000;
    for (InodeId id = kFake; book.written.size() < entries; ++id) {
      book.written[id] = false;
    }
    book.written_visits = 0;
    EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
    return book.written_visits;
  };
  constexpr size_t kFew = 100;
  constexpr size_t kMany = 10 * kFew;
  size_t few = visits_of_a_request_with(kFew);
  size_t many = visits_of_a_request_with(kMany);
  absl::PrintF("WRITTEN-VISITS entries=%d visits=%d entries=%d visits=%d\n",
               kFew, few, kMany, many);
  EXPECT_EQ(few, 0);
  EXPECT_EQ(many, 0);
}

// A fake bookkeeping with `files` more files, each open once read-only and
// counted by its shared backing file (the counts agree).
constexpr InodeId kFakeFirstId = 2'000'000;

constexpr size_t kOthersOpen = 200;

constexpr InodeId kHiddenId = kFakeFirstId + static_cast<InodeId>(kOthersOpen);

constexpr InodeId kBrokenId = kFakeFirstId + 100;

constexpr InodeId kUnsharedId = kFakeFirstId + 150;

constexpr size_t kManyOpen = 3 * InvariantChecker::kRecountLimit;

void AddFakeOpenFiles(FakeBookkeeping &book, size_t files) {
  for (InodeId id = kFakeFirstId;
       id < kFakeFirstId + static_cast<InodeId>(files); ++id) {
    book.shared[id] = Bookkeeping::SharedFile{.refs = 1, .writable_refs = 0};
    book.open_files.emplace_back(id, false);
  }
}

// open-count is checked over every open file at every request's end: a
// count broken on a file the request did not touch is found at that
// request, with many other files open.
TEST_F(DirCacheFSTest, OpenCountFindsABrokenCountOfAnUntouchedFile) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  AddFakeOpenFiles(book, kOthersOpen);
  ASSERT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  book.shared.at(kBrokenId).refs = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith(absl::StrCat(
                           "open-count: inode ", kBrokenId,
                           "'s shared backing file has refs 0 and "
                           "writable_refs 0 but the kernel holds 1 open "
                           "files, 0 writable, 0 more opening"))));
  book.shared.at(kBrokenId).refs = 1;
  book.shared.erase(kUnsharedId);
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith(absl::StrCat(
                           "open-count: inode ", kUnsharedId,
                           " has 1 open files but no shared backing "
                           "file"))));
}

// A request's end hands each open file to the open-count check once: one
// pass, not a sort of them (two walks and a sort of each) for every request.
// (Release of 1000 open files took 411 s in dir_cache_fs_slope_test.)
TEST_F(DirCacheFSTest, OpenCountVisitsEachOpenFileOnce) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  AddFakeOpenFiles(book, kManyOpen);
  book.open_file_visits = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  absl::PrintF("OPEN-FILE-VISITS open=%d visits=%d\n", book.open_files.size(),
               book.open_file_visits);
  EXPECT_LE(book.open_file_visits, book.open_files.size());
}

// ... and looks no shared backing file up by its inode when the counts
// hold: the pass over the shared backing files has each one's counts
// already. (The ordered walk that names a violation looks each up, once per
// open inode, so a check that always took it did kOthersOpen lookups.)
TEST_F(DirCacheFSTest, OpenCountLooksUpNoSharedFileWhenItHolds) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  // The first check of a view sees its holds appear and looks them up.
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  book.shared_file_lookups = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  size_t without = book.shared_file_lookups;  // the request's own
  AddFakeOpenFiles(book, kOthersOpen);
  book.shared_file_lookups = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  absl::PrintF("SHARED-FILE-LOOKUPS open=%d lookups=%d without=%d\n",
               book.open_files.size(), book.shared_file_lookups, without);
  EXPECT_EQ(book.shared_file_lookups, without);
}

// A view whose passes over the shared backing files disagree with its
// lookups by inode (ForEachSharedFile yields a file with a wrong count that
// SharedFileOf denies having) is a violation of its own, not an OK.
TEST_F(DirCacheFSTest, OpenCountViolationTheOrderedWalkCannotNameIsOne) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  AddFakeOpenFiles(book, kOthersOpen);
  book.shared[kHiddenId] =
      Bookkeeping::SharedFile{.refs = 1, .writable_refs = 0};  // no open file
  book.shared_hidden_from_lookup.insert(kHiddenId);
  EXPECT_THAT(
      checker_->CheckChanged(ctx_, &book, {}),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               ::testing::StartsWith(
                   "open-count: the one-pass check found a violation the "
                   "ordered walk could not name")));
}

// A request's end checks the dirty set's flags (Context::dirty.any and
// .atime false: no row of that kind) without reading the table: the work of
// a request, in SQLite instructions, does not grow with the rows in it. (A
// scan of every row for each request made the checking build quadratic in
// the files written, 52% of its daemon CPU at 8,000 files.)
TEST_F(DirCacheFSTest, InvariantChecksDoNotScanTheDirtyTable) {
  Start();
  auto create_files = [&](int first, int count) {
    for (int i = first; i < first + count; ++i) {
      Created c = Create(kRootInode, absl::StrCat("f", i), O_WRONLY);
      ASSERT_EQ(c.reply.error, 0);
      ASSERT_EQ(Release(c.id, c.fh).error, 0);
    }
  };
  // The instructions SQLite runs for one cached GETATTR, the checks at its
  // end included.
  auto getattr_instructions = [&] {
    EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // Warm.
    int64_t count = 0;
    sqlite3_progress_handler(
        db_.Get(), 1,
        [](void *arg) {
          ++*static_cast<int64_t *>(arg);
          return 0;
        },
        &count);
    EXPECT_EQ(Getattr(kRootInode).first.error, 0);
    sqlite3_progress_handler(db_.Get(), 0, nullptr, nullptr);
    return count;
  };
  // chosen: the counts are compared for equality, so a scan shows at any two
  // sizes, by its instructions for each row; each file costs an emulated guest
  // 25 ms.
  constexpr int kFew = 5;
  constexpr int kMany = 20 * kFew;
  ASSERT_NO_FATAL_FAILURE(create_files(0, kFew));
  // Every row so far is a mutation's, none atime-only: the flag may say so.
  ctx_.dirty.atime = false;
  size_t few_rows = Dirty().size();
  int64_t few = getattr_instructions();
  ASSERT_NO_FATAL_FAILURE(create_files(kFew, kMany - kFew));
  ctx_.dirty.atime = false;
  size_t many_rows = Dirty().size();
  int64_t many = getattr_instructions();
  absl::PrintF(
      "INSTRUCTIONS dirty_rows=%d instructions=%d dirty_rows=%d "
      "instructions=%d\n",
      few_rows, few, many_rows, many);
  ASSERT_GE(many_rows, 10 * few_rows);
  EXPECT_GT(few, 0);
  EXPECT_EQ(many, few) << "with " << few_rows << " and " << many_rows
                       << " dirty rows";
}

// A checker that attaches to another connection starts over there: its view
// of the dirty table is read again, and the TEMP trigger that makes a DELETE
// with no WHERE name each row it removes is made on that connection too (it
// is the connection's only), so a table emptied by one is not still full in
// the checker's view.
TEST_F(DirCacheFSTest, ACheckerAttachedToAnotherConnectionStartsOver) {
  opens_cache_again_ = true;
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection other,
                       sqlite3::ConnectionFactory{.path = DbPath()}.Open());
  Context other_ctx{.db = other, .mounts = mounts_, .rng = bitgen_};
  checker_->BackingCall(other_ctx, "attach", absl::SourceLocation::current());
  ASSERT_THAT(checker_->CheckChanged(other_ctx, nullptr, {}), IsOk());
  ASSERT_THAT(other.Exec("INSERT OR REPLACE INTO dirty (inode, reason, seq) "
                         "VALUES (1, 'mutation', 1)"),
              IsOk());
  ASSERT_THAT(checker_->CheckChanged(other_ctx, nullptr, {}), IsOk());
  ASSERT_THAT(other.Exec("DELETE FROM dirty"), IsOk());
  other_ctx.dirty.any = false;
  other_ctx.dirty.atime = false;
  EXPECT_THAT(checker_->CheckChanged(other_ctx, nullptr, {}), IsOk());
  // Back on the fixture's connection, which outlives `other`.
  checker_->BackingCall(ctx_, "attach", absl::SourceLocation::current());
}

// The backstop under the hooks: a backing syscall made where no hook was
// called (here StatFd, a descriptor-only helper whose callers
// call the hook) while a transaction is open still aborts, at the wrapped
// libc call (see __wrap_statx at the top of this file).
TEST_F(DirCacheFSDeathTest, UnhookedBackingSyscallInATransaction) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), source_, O_PATH));
  EXPECT_DEATH(
      {
        ASSERT_THAT(ctx_.db.Transaction([&]() -> absl::Status {
          return StatFd(ctx_, request_, fd).status();
        }),
                    IsOk());
      },
      "invariant violated: no-transaction-at-backing-call "
      "\\(the harness's "
      "backstop\\): statx while a transaction is open");
}

// --- CacheDisagreements (dcfs/testonly/cache_vs_backing.h) ----------------
//
// The crash sweep's comparison of the cache with the backing filesystem:
// each kind of disagreement it reports, made by changing the backing
// behind dcfs's back or a row of the cache, and a cache that agrees.

class CacheDisagreementsTest : public DirCacheFSTest {
 protected:
  // f (a file with user.k), g (a file), d and e (empty directories), s (a
  // symlink to f), all cached: the root and d listed whole with their
  // attributes, user.k's value and f's xattr set, g's user.gone (an absent
  // row: set and removed through dcfs), e's "x" (an absent dentry in a
  // directory not listed whole), s's target.
  void Populate() {
    WriteFile(Path("f"), "contents");
    WriteFile(Path("g"));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), kDirMode), IsOk());
    ASSERT_THAT(BackingSymlinkat("f", DirFd::Cwd(), Path("s")), IsOk());
    ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", Bytes("v"), 0), IsOk());
    Start();
    ASSERT_THAT(List(kRootInode, true), IsOk());
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    ASSERT_OK_AND_ASSIGN(g_, Id("g"));
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_OK_AND_ASSIGN(s_, Id("s"));
    ASSERT_OK_AND_ASSIGN(e_, Id("e"));
    ASSERT_THAT(List(d_, true), IsOk());
    // An absent row, made by hand: a complete listing keeps none.
    Sql(
        absl::StrCat("UPDATE directories SET children_complete = 0 WHERE "
                     "inode = ",
                     e_));
    Sql(absl::StrCat("INSERT INTO dentries (parent, name, state) VALUES (", e_,
                     ", CAST('x' AS BLOB), 'absent')"));
    ASSERT_EQ(Getxattr(f_, "user.k").error, 0);
    ASSERT_EQ(Listxattr(f_).error, 0);
    ASSERT_EQ(Setxattr(g_, "user.gone", "1").error, 0);
    ASSERT_EQ(Removexattr(g_, "user.gone").error, 0);
    ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s_), "").error, 0);
  }

  std::vector<std::string> Found() {
    absl::StatusOr<std::vector<std::string>> found = CacheDisagreements(ctx_);
    EXPECT_THAT(found, IsOk());
    return found.ok() ? *found : std::vector<std::string>{};
  }

  static std::span<const uint8_t> Bytes(std::string_view s) {
    return BlobOf(s);
  }

  void Sql(std::string_view sql) { ASSERT_THAT(db_.Exec(sql), IsOk()); }

  static constexpr mode_t kDirMode = 0755;
  InodeId f_ = 0;
  InodeId g_ = 0;
  InodeId d_ = 0;
  InodeId s_ = 0;
  InodeId e_ = 0;
};

TEST_F(CacheDisagreementsTest, ACacheThatAgreesReportsNothing) {
  Populate();
  EXPECT_THAT(Found(), ::testing::IsEmpty());
}

TEST_F(CacheDisagreementsTest, ValidAttributesOfAGoneObject) {
  Populate();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("g"), 0), IsOk());
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("row ", g_,
                                              ": valid attributes of an object "
                                              "that is gone"))));
}

TEST_F(CacheDisagreementsTest, AHandleThatReachesAnotherInode) {
  Populate();
  Sql(
      absl::StrCat("UPDATE inodes SET backing_ino = backing_ino + 1000 "
                   "WHERE id = ",
                   f_));
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "row ", f_, ": its handle reaches inode"))));
}

// Each attribute the comparison reads, changed in the row and put back.
TEST_F(CacheDisagreementsTest, EachAttributeThatDiffers) {
  Populate();
  struct Case {
    std::string_view field;
    std::string_view change;
    std::string_view back;
  };
  for (const Case &c : std::vector<Case>{
           {.field = " mode ",
            .change = "mode = mode + 1",
            .back = "mode = mode - 1"},
           {.field = " nlink ",
            .change = "nlink = nlink + 1",
            .back = "nlink = nlink - 1"},
           {.field = " uid ",
            .change = "uid = uid + 1",
            .back = "uid = uid - 1"},
           {.field = " gid ",
            .change = "gid = gid + 1",
            .back = "gid = gid - 1"},
           {.field = " rdev ",
            .change = "rdev = rdev + 1",
            .back = "rdev = rdev - 1"},
           {.field = " size ",
            .change = "size = size + 1",
            .back = "size = size - 1"},
           {.field = " mtime ",
            .change = "mtime_s = mtime_s + 1",
            .back = "mtime_s = mtime_s - 1"},
           {.field = " ctime ",
            .change = "ctime_s = ctime_s + 1",
            .back = "ctime_s = ctime_s - 1"},
       }) {
    SCOPED_TRACE(c.field);
    std::string where = absl::StrCat(" WHERE id = ", f_);
    Sql(absl::StrCat("UPDATE inodes SET ", c.change, where));
    EXPECT_THAT(Found(), Contains(AllOf(HasSubstr(absl::StrCat("row ", f_,
                                                               ": valid "
                                                               "attributes")),
                                        HasSubstr(c.field))));
    Sql(absl::StrCat("UPDATE inodes SET ", c.back, where));
  }
  EXPECT_THAT(Found(), ::testing::IsEmpty()) << "every change put back";
}

// Valid attributes with no times: the row cannot say the object's.
TEST_F(CacheDisagreementsTest, ValidAttributesWithNoTimes) {
  Populate();
  Sql(
      absl::StrCat("UPDATE inodes SET atime_s = NULL, atime_ns = NULL, "
                   "mtime_s = NULL, mtime_ns = NULL, ctime_s = NULL, "
                   "ctime_ns = NULL WHERE id = ",
                   f_));
  EXPECT_THAT(Found(), Contains(HasSubstr(" times none/some")));
  // Not current any more, so that TearDown's checks of the row hold.
  Sql(absl::StrCat("UPDATE inodes SET attrs_valid = 0 WHERE id = ", f_));
}

TEST_F(CacheDisagreementsTest, APresentNameTheDirectoryDoesNotHold) {
  Populate();
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("g"), DirFd::Cwd(), Path("d/g"), 0),
      IsOk());
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "dentry 1/\"g\": present (row ", g_,
                           "), but the directory does not hold it"))));
}

TEST_F(CacheDisagreementsTest, AnAbsentNameTheDirectoryHolds) {
  Populate();
  WriteFile(Path("e/x"));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("dentry ", e_,
                                              "/\"x\": absent, but the "
                                              "directory holds it"))));
}

// f and g swap names behind dcfs: each name holds the other's object.
TEST_F(CacheDisagreementsTest, ANameThatHoldsAnotherObject) {
  Populate();
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"),
                               RENAME_EXCHANGE),
              IsOk());
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "dentry 1/\"f\": names row ", f_, " (inode"))));
}

// g's object goes and a new file takes its name: the dentry names a row
// whose object is gone, whatever inode number the new file got.
TEST_F(CacheDisagreementsTest, ANameWhoseRowsObjectIsGone) {
  Populate();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("g"), 0), IsOk());
  WriteFile(Path("g"));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("dentry 1/\"g\": names row ", g_,
                                              ", whose object is gone"))));
}

TEST_F(CacheDisagreementsTest, NamesInADirectoryThatIsGone) {
  Populate();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("e"), AT_REMOVEDIR), IsOk());
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("dentry ", e_,
                                              "/\"x\" (absent): its directory "
                                              "is gone"))));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("directory ", d_,
                                              ": a complete listing of a "
                                              "directory that is gone"))));
}

TEST_F(CacheDisagreementsTest, ACompleteListingThatMissesAName) {
  Populate();
  WriteFile(Path("new"));
  EXPECT_THAT(Found(), Contains(HasSubstr("directory 1: complete, but "
                                          "\"new\" on the backing")));
}

TEST_F(CacheDisagreementsTest, AnXattrValueThatDiffers) {
  Populate();
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", Bytes("w2"), 0), IsOk());
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "xattr ", f_,
                           "/\"user.k\": present (1 bytes), "
                           "the object's value differs (2 bytes)"))));
}

TEST_F(CacheDisagreementsTest, APresentXattrTheObjectLacks) {
  Populate();
  ASSERT_THAT(BackingRemovexattr(Path("f"), "user.k"), IsOk());
  EXPECT_THAT(
      Found(),
      Contains(HasSubstr(absl::StrCat("xattr ", f_,
                                      "/\"user.k\": present, the object "
                                      "has none"))));
}

TEST_F(CacheDisagreementsTest, AnAbsentXattrTheObjectHas) {
  Populate();
  ASSERT_THAT(BackingSetxattr(Path("g"), "user.gone", Bytes("1"), 0), IsOk());
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("xattr ", g_,
                                              "/\"user.gone\": absent, the "
                                              "object has it"))));
}

TEST_F(CacheDisagreementsTest, ACompleteXattrSetThatMissesAName) {
  Populate();
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.extra", Bytes("1"), 0), IsOk());
  EXPECT_THAT(
      Found(),
      Contains(HasSubstr(absl::StrCat("row ", f_,
                                      ": xattrs complete, but the object's "
                                      "\"user.extra\""))));
}

// A symlink's cached xattrs are compared too, read as dcfs reads them
// (through the symlink's own O_PATH descriptor): a row the object lacks.
TEST_F(CacheDisagreementsTest, AStaleXattrRowOfASymlink) {
  Populate();
  Sql(absl::StrCat("INSERT INTO xattrs (inode, name, state, value) VALUES (",
                   s_,
                   ", CAST('trusted.x' AS BLOB), 'present', CAST('v' AS "
                   "BLOB))"));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("xattr ", s_,
                                              "/\"trusted.x\": present, the "
                                              "object has none"))));
}

TEST_F(CacheDisagreementsTest, ASymlinkTargetThatDiffers) {
  Populate();
  Sql(
      absl::StrCat("UPDATE symlinks SET target = CAST('g' AS BLOB) WHERE "
                   "inode = ",
                   s_));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("symlink ", s_,
                                              ": target \"g\", the object's "
                                              "\"f\""))));
}

}  // namespace
}  // namespace dcfs
