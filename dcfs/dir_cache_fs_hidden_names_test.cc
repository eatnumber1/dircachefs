// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The hidden names by which DirCacheFS keeps a removed file that is still open.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep (RENAME_EXCHANGE)
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/stat.h>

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
#include <deque>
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
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/interrupts.h"
#include "dcfs/listing_part.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/session_loop.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// Where the server forgets a file with its last name, dcfs keeps a removed one
// by a hidden name for as long as the kernel has it: it is there for a program
// that has its O_PATH descriptor, as natively, with no link. One that has
// another name, and that nothing has opened by this one, needs none.
TEST_F(DirCacheFSTest, ARemovedFileStaysByAHiddenNameUntilItsForget) {
  AssertMayWaitForDisk();
  WriteFile(Path("a"), "text");
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("a"), DirFd::Cwd(), Path("b"), 0),
      IsOk());
  Start();
  HideRemovedFiles();
  InodeId file = static_cast<InodeId>(Lookup(kRootInode, "a").second.nodeid);
  ASSERT_EQ(Lookup(kRootInode, "b").first.error, 0);
  EXPECT_EQ(Unlink(kRootInode, "b").error, 0);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Getattr(file).second.nlink, 1u);
  EXPECT_FALSE(fs_->AwaitsForgets());

  EXPECT_EQ(Unlink(kRootInode, "a").error, 0);
  EXPECT_TRUE(fs_->AwaitsForgets());
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(List(kRootInode, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
  auto [kept, attr] = Getattr(file);
  EXPECT_EQ(kept.error, 0);
  EXPECT_EQ(attr.nlink, 0u);
  EXPECT_EQ(attr.size, 4u);

  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
  EXPECT_FALSE(fs_->AwaitsForgets());
  EXPECT_EQ(Getattr(file).first.error, -ESTALE);
}

// A rename whose outcome could not be recorded leaves a file without a name in
// the cache. An open of it asks for the names that it does not know, so that
// the client knows it by one; a name that cannot be read is no matter.
TEST_F(DirCacheFSTest, AnOpenAsksForTheNamesThatTheCacheLost) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/after"), "text");
  Start();
  HideRemovedFiles();
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  InodeId file = static_cast<InodeId>(Lookup(dir, "after").second.nodeid);
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"gone"}),
              IsOk());
  ASSERT_THAT(
      MarkUnknown(ctx_, dir, std::vector<std::string>{"before", "after"}),
      IsOk());
  ASSERT_THAT(PresentName(ctx_, file),
              IsOkAndHolds(::testing::Eq(std::nullopt)));

  RootOpenFailure() = EIO;
  ASSERT_EQ(Open(file, O_RDONLY).first.error, 0);
  RootOpenFailure() = 0;
  EXPECT_EQ(Cached(kRootInode, "gone").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(Cached(dir, "after").first, LookupResult::Kind::kFound);
  // The hidden name keeps the file for the program, as it was opened by one.
  EXPECT_EQ(Unlink(dir, "after").error, 0);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(1)));
}

// After a crash every name of a changed directory is unknown. One that cannot
// be opened is tried once by an open, not once for each, and what is below a
// name of mountpoints= is not asked for, as nothing of it is recorded.
TEST_F(DirCacheFSTest, AnOpenTriesADirectoryWithLostNamesOnce) {
  constexpr std::array<std::string_view, 4> kDirectories = {"1", "2", "3", "4"};
  for (std::string_view name : kDirectories) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
    WriteFile(Path(absl::StrCat(name, "/f")), "text");
  }
  Start();
  HideRemovedFiles();
  // In the order in which they are asked for, whatever ids they got.
  std::array<std::pair<InodeId, std::string_view>, kDirectories.size()> by_id;
  for (size_t i = 0; i < kDirectories.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(by_id.at(i).first, Id(kDirectories.at(i)));
    by_id.at(i).second = kDirectories.at(i);
  }
  std::ranges::sort(by_id);
  auto [below_and_name, bad_and_name, other_and_name, good_and_name] = by_id;
  auto [below, below_name] = below_and_name;
  InodeId bad = bad_and_name.first;
  InodeId other = other_and_name.first;
  InodeId good = good_and_name.first;
  InodeId file = static_cast<InodeId>(Lookup(good, "f").second.nodeid);
  ctx_.mountpoints.names.insert(std::string(below_name));
  ASSERT_THAT(NoteInRoot(ctx_, below_name, below), IsOk());
  std::vector<std::string> lost = {"a", "b", "c"};
  for (InodeId dir : {below, bad, other}) {
    ASSERT_THAT(MarkUnknown(ctx_, dir, lost), IsOk());
  }
  ASSERT_THAT(MarkUnknown(ctx_, good, std::vector<std::string>{"f"}), IsOk());

  // The open of `bad` for its first name, and the one that shows why.
  OpenByHandleFailures() = {EIO, EIO};
  ASSERT_EQ(Open(file, O_RDONLY).first.error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  for (const std::string &name : lost) {
    SCOPED_TRACE(name);
    EXPECT_EQ(Cached(below, name).first, LookupResult::Kind::kUnknown);
    EXPECT_EQ(Cached(bad, name).first, LookupResult::Kind::kUnknown);
    EXPECT_EQ(Cached(other, name).first, LookupResult::Kind::kNegative);
  }
  EXPECT_EQ(Cached(good, "f").first, LookupResult::Kind::kFound);
}

// What it cannot read of the cache, it leaves for the open to tell.
TEST_F(DirCacheFSTest, LostNamesThatCannotBeReadAreNotAskedFor) {
  WriteFile(Path("f"), "text");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("f"));
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"f"}),
              IsOk());
  for (const auto &[damage, repair] :
       std::to_array<std::pair<std::string, std::string>>(
           {{"ALTER TABLE dentries RENAME COLUMN name TO taken",
             "ALTER TABLE dentries RENAME COLUMN taken TO name"},
            {"ALTER TABLE dentries RENAME TO taken",
             "ALTER TABLE taken RENAME TO dentries"}})) {
    SCOPED_TRACE(damage);
    ASSERT_THAT(ctx_.db.Exec(damage), IsOk());
    EXPECT_THAT(AskForLostNames(ctx_, request_, file), IsOk());
    ASSERT_THAT(ctx_.db.Exec(repair), IsOk());
    EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  }
  EXPECT_THAT(AskForLostNames(ctx_, request_, file), IsOk());
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kFound);
}

// The daemon's loop serves that FORGET before a request that the kernel sent
// after it, though it read that first.
TEST_F(DirCacheFSTest, TheForgetOfARemovedFileComesFirst) {
  WriteFile(Path("a"), "text");
  Start();
  HideRemovedFiles();
  InodeId file = static_cast<InodeId>(Lookup(kRootInode, "a").second.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "a").error, 0);
  std::string body;
  AppendBytes(body, fuse_getattr_in{});
  uint64_t unique =
      QueueRequest(FUSE_GETATTR, static_cast<uint64_t>(file), body);
  body.clear();
  AppendBytes(body,
              fuse_forget_in{.nlookup = LookupsHeld(fs_->bookkeeping(), file)});
  QueueRequest(FUSE_FORGET, static_cast<uint64_t>(file), body);
  QueueDeviceGone();
  EXPECT_THAT(LoopFor(se_).Run(), IsOk());
  EXPECT_EQ(TakeReply(unique).error, -ESTALE);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
}

// A program that names a hidden name itself finds nothing there, and may make
// its own: the removed file, which another has open, stays by a new one. If the
// server refuses that, the program's change fails before it can replace it.
TEST_F(DirCacheFSTest, AHiddenNameGivesWayToAProgramsOwn) {
  std::vector<std::string> kinds = {"mkdir", "link", "rename", "unlink"};
  for (const std::string &kind : kinds) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(kind), 0755), IsOk());
    WriteFile(Path(absl::StrCat(kind, "/file")), "text");
    WriteFile(Path(absl::StrCat(kind, "/other")));
  }
  Start();
  HideRemovedFiles();
  for (const std::string &kind : kinds) {
    SCOPED_TRACE(kind);
    InodeId dir = static_cast<InodeId>(Lookup(kRootInode, kind).second.nodeid);
    InodeId file = static_cast<InodeId>(Lookup(dir, "file").second.nodeid);
    InodeId other = static_cast<InodeId>(Lookup(dir, "other").second.nodeid);
    ASSERT_EQ(Open(file, O_RDONLY).first.error, 0);
    ASSERT_EQ(Unlink(dir, "file").error, 0);
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> hidden, HiddenIn(Path(kind)));
    ASSERT_THAT(hidden, SizeIs(1));
    std::string name = hidden.front();
    auto change = [&] {
      if (kind == "mkdir") return Mkdir(dir, name).first.error;
      if (kind == "link") return Link(other, dir, name).error;
      if (kind == "rename") return Rename(dir, "other", dir, name).error;
      return Unlink(dir, name).error;
    };
    NameChanges() = {NameChange::kRefused};
    EXPECT_EQ(change(), -EIO);
    EXPECT_THAT(HiddenIn(Path(kind)), IsOkAndHolds(ElementsAre(name)));
    EXPECT_EQ(change(), kind == "unlink" ? -ENOENT : 0);
    EXPECT_EQ(Lookup(dir, name).second.nodeid == 0, kind == "unlink");
    EXPECT_EQ(Getattr(file).second.size, 4u);
    std::vector<HiddenFiles::HiddenName> names = hidden_->Names();
    EXPECT_THAT(names,
                Contains(Field(&HiddenFiles::HiddenName::name,
                               Field(&NameInDirectory::directory, dir))));
    EXPECT_THAT(names,
                Not(Contains(Field(&HiddenFiles::HiddenName::name,
                                   Field(&NameInDirectory::name, name)))));
  }
  // The same name in another directory is of nobody.
  std::string elsewhere = hidden_->Names().front().name.name;
  EXPECT_EQ(Mkdir(kRootInode, elsewhere).first.error, 0);
  EXPECT_NE(Lookup(kRootInode, elsewhere).second.nodeid, 0u);
}

// A name that the NFS client gave a removed file goes when the client will,
// which tells nobody. Until a listing has none, the kernel keeps nothing of it,
// of its directory and of its file, and neither does dcfs.
TEST_F(DirCacheFSTest, ANameOfTheNfsClientsIsAskedForEachTime) {
  for (std::string_view dir : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  WriteFile(Path("d/file"), "text");
  for (std::string_view name : {"d/plain", "e/other"}) {
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("d/file"), DirFd::Cwd(),
                              Path(name), 0),
                IsOk());
  }
  Start();
  HideRemovedFiles();
  InodeId d = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  InodeId e = static_cast<InodeId>(Lookup(kRootInode, "e").second.nodeid);
  uint64_t file = Lookup(e, "other").second.nodeid;
  EXPECT_THAT(List(d, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "file", "plain")));
  ASSERT_EQ(Unlink(d, "plain").error, 0);
  EXPECT_FALSE(hidden_->IsSuspect(d));

  // As the client's rename and its removal of the file.
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("e/other"), DirFd::Cwd(),
                            Path("d/.nfs01"), 0),
              IsOk());
  ClientMade(1);
  ASSERT_EQ(Unlink(d, "file").error, 0);
  for (bool plus : {false, true}) {
    EXPECT_THAT(List(d, plus),
                IsOkAndHolds(UnorderedElementsAre(".", "..", ".nfs01")));
  }
  struct fuse_entry_out name = Lookup(d, ".nfs01").second;
  EXPECT_EQ(name.nodeid, file);
  EXPECT_EQ(name.entry_valid, 0u);
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d));
  EXPECT_EQ(entries[".nfs01"].entry_valid, 0u);
  struct fuse_entry_out other = Lookup(e, "other").second;
  EXPECT_EQ(other.attr.nlink, 2u);
  EXPECT_EQ(other.attr_valid, 0u);
  EXPECT_GT(other.entry_valid, 0u);
  EXPECT_EQ(Lookup(kRootInode, "d").second.attr_valid, 0u);

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/.nfs01"), 0), IsOk());
  EXPECT_EQ(Lookup(e, "other").second.attr.nlink, 1u);
  auto [answered, absent] = Lookup(d, ".nfs01");
  EXPECT_EQ(answered.error, 0);
  EXPECT_EQ(absent.nodeid, 0u);
  EXPECT_EQ(absent.entry_valid, 0u);
  EXPECT_THAT(List(d, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
  EXPECT_THAT(hidden_->Marked(), IsEmpty());
  EXPECT_GT(Lookup(e, "other").second.attr_valid, 0u);
  EXPECT_GT(Lookup(kRootInode, "d").second.attr_valid, 0u);
}

// A listing that a change overlapped does not say that the client has none.
TEST_F(DirCacheFSTest, AListingDuringAChangeEndsNoSuspicion) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // Nor does a name like the client's that is not there make a directory one
  // to list again.
  ASSERT_THAT(List(d, /*plus=*/false), IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, d, std::vector<std::string>{".nfs01"}), IsOk());
  EXPECT_EQ(Lookup(d, ".nfs01").second.nodeid, 0u);
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));

  hidden_->Suspect(AnswerMark(ctx_.answers, d), d, {});
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  AtBackingCall change("getdents64", [&](int count) {
    if (count == 1) EXPECT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  });
  observers_->Add(&change);
  EXPECT_THAT(ListAndProbe(ctx_, d), IsOk());
  EXPECT_TRUE(hidden_->IsSuspect(d));
  EXPECT_THAT(ListAndProbe(ctx_, d), IsOk());
  observers_->Remove(&change);
  EXPECT_FALSE(hidden_->IsSuspect(d));
}

// What is read of a file once the client's name of it is gone. One that has no
// other goes, however many links its row counted, if a name shows it; else its
// row waits for that, as does that of one which a program has open.
TEST_F(DirCacheFSTest, AFileWithoutTheClientsNameIsReadAgain) {
  for (std::string_view dir : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  WriteFile(Path("d/.nfs01"));
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("d/.nfs01"), DirFd::Cwd(),
                            Path("e/shown"), 0),
              IsOk());
  WriteFile(Path("d/.nfs02"));
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("d/.nfs02"), DirFd::Cwd(),
                            Path("e/not_shown"), 0),
              IsOk());
  WriteFile(Path("d/.nfs03"));
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  ASSERT_OK_AND_ASSIGN(InodeId shown, Id(".nfs01", d));
  ASSERT_OK_AND_ASSIGN(InodeId not_shown, Id(".nfs02", d));
  ASSERT_OK_AND_ASSIGN(InodeId open, Id(".nfs03", d));
  ASSERT_THAT(Id("shown", e), IsOkAndHolds(shown));
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = "
                       "CAST('not_shown' AS BLOB)"),
              IsOk());
  ASSERT_EQ(Open(open, O_WRONLY).first.error, 0);
  InodeId closed[] = {shown, not_shown};
  hidden_->Suspect(AnswerMark(ctx_.answers, {{d, shown, not_shown}}), d,
                   closed);
  for (std::string_view name :
       {"d/.nfs01", "e/shown", "d/.nfs02", "e/not_shown", "d/.nfs03"}) {
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(name), 0), IsOk());
  }
  EXPECT_THAT(ListAndProbe(ctx_, d), IsOk());
  EXPECT_FALSE(hidden_->IsSuspect(d));
  EXPECT_THAT(GetAttr(ctx_, shown), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, not_shown), IsOk());

  // The server has it no more, though dcfs's own descriptor holds it here.
  InodeId files[] = {open};
  hidden_->Suspect(AnswerMark(ctx_.answers, {{d, open}}), d, files);
  AtBackingCall opens("open_by_handle_at", [&](int) {
    if (hidden_->IsSuspect(open)) return;
    OpenByHandleFailures() = {ESTALE};
  });
  observers_->Add(&opens);
  EXPECT_THAT(ListAndProbe(ctx_, d), IsOk());
  observers_->Remove(&opens);
  OpenByHandleFailures().clear();
  EXPECT_FALSE(hidden_->IsSuspect(d));
  EXPECT_THAT(GetAttr(ctx_, open), IsOk());
}

// A file whose last name the server would not have dcfs hide, and that the
// client gave one of its own: its row goes as that of any removed file, once
// nothing has it open, though the server counts a link. What dcfs had open
// answers the kernel until its FORGET.
TEST_F(DirCacheFSTest, ARemovedFileThatTheNfsClientKeepsHasNoRow) {
  WriteFile(Path("open"), "text");
  WriteFile(Path("path"), "text");
  Start();
  HideRemovedFiles();
  uint64_t made = 0;
  for (std::string name : {"open", "path"}) {
    SCOPED_TRACE(name);
    InodeId id = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
    uint64_t fh = 0;
    if (name == "open") {
      auto [opened, handle] = Open(id, O_RDONLY);
      ASSERT_EQ(opened.error, 0);
      fh = handle;
    }
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(absl::StrCat(".nfs", name)), 0),
                IsOk());
    ClientMade(++made);
    NameChanges() = {NameChange::kRefused};
    ASSERT_EQ(Unlink(kRootInode, name).error, 0);
    EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
    if (name == "open") {
      EXPECT_THAT(GetAttr(ctx_, id), IsOk());
      ASSERT_EQ(Release(id, fh).error, 0);
    }
    EXPECT_THAT(GetAttr(ctx_, id), StatusIs(absl::StatusCode::kNotFound));
    EXPECT_EQ(Getattr(id).first.error, name == "open" ? 0 : -ESTALE);
    Forget(id, LookupsHeld(fs_->bookkeeping(), id));
    EXPECT_EQ(Getattr(id).first.error, -ESTALE);
  }
  // Nor has what the client's name was looked up as, once that has gone.
  InodeId kept =
      static_cast<InodeId>(Lookup(kRootInode, ".nfspath").second.nodeid);
  EXPECT_THAT(GetAttr(ctx_, kept), IsOk());
  for (std::string_view name : {".nfsopen", ".nfspath"}) {
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(name), 0), IsOk());
  }
  EXPECT_THAT(List(kRootInode, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
  EXPECT_THAT(GetAttr(ctx_, kept), StatusIs(absl::StatusCode::kNotFound));
}

// Every call that removes a name asks, one that fails too. A directory that is
// gone has none.
TEST_F(DirCacheFSTest, EachRemovalAsksForANameOfTheNfsClients) {
  for (std::string_view dir : {"over", "forgotten"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  for (std::string_view name : {"over/a", "over/b", "forgotten/f", ".nfs01"}) {
    WriteFile(Path(name));
  }
  Start();
  HideRemovedFiles();
  auto id = [&](InodeId dir, std::string_view name) {
    return static_cast<InodeId>(Lookup(dir, name).second.nodeid);
  };
  InodeId over = id(kRootInode, "over");
  InodeId replaced = id(over, "b");
  uint64_t made = 0;
  ClientMade(++made);
  ASSERT_EQ(Rename(over, "a", over, "b").error, 0);
  EXPECT_THAT(hidden_->Marked(), testing::IsSupersetOf({over, replaced}));
  EXPECT_TRUE(hidden_->IsSuspect(over));
  EXPECT_TRUE(hidden_->IsSuspect(replaced));

  InodeId forgotten = id(kRootInode, "forgotten");
  InodeId f = id(forgotten, "f");
  ASSERT_EQ(Unlink(forgotten, "f").error, 0);
  EXPECT_FALSE(hidden_->IsSuspect(forgotten));
  ClientMade(++made);
  Forget(f, LookupsHeld(fs_->bookkeeping(), f));
  EXPECT_TRUE(hidden_->IsSuspect(forgotten));

  EXPECT_THAT(hidden_->Marked(), testing::Contains(forgotten));
  auto rmdir = [&](std::string_view name) {
    return Send(FUSE_RMDIR, static_cast<uint64_t>(kRootInode), NameBody(name))
        .error;
  };
  ASSERT_EQ(rmdir("forgotten"), 0);
  EXPECT_FALSE(hidden_->MayHaveClientsName(forgotten));

  EXPECT_FALSE(hidden_->MayHaveClientsName(kRootInode));
  ClientMade(++made);
  ASSERT_EQ(rmdir("over"), -ENOTEMPTY);
  EXPECT_TRUE(hidden_->MayHaveClientsName(kRootInode));
}

// The same of a file that is open as its last name goes, and that the kernel
// forgets with others, in a batch.
TEST_F(DirCacheFSTest, AnOpenFileThatIsRemovedStaysUntilItsForget) {
  WriteFile(Path("f"), "text");
  Start();
  HideRemovedFiles();
  InodeId f = static_cast<InodeId>(Lookup(kRootInode, "f").second.nodeid);
  auto [opened, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(opened.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_EQ(Getattr(f).second.nlink, 0u);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(1)));
  EXPECT_EQ(Getattr(f).second.nlink, 0u);
  std::vector<std::pair<InodeId, uint64_t>> forgets = {
      {f, LookupsHeld(fs_->bookkeeping(), f)}};
  BatchForget(forgets);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
}

// A file of two names that dcfs has opened by the one that goes, whose
// descriptor a program may have yet, is hidden too: and also after a rename of
// that name.
TEST_F(DirCacheFSTest, ANameThatAFileWasOpenedByIsHidden) {
  for (std::string_view name : {"by", "moved"}) {
    WriteFile(Path(name));
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(absl::StrCat("spare_", name)), 0),
                IsOk());
  }
  Start();
  HideRemovedFiles();
  size_t hidden = 0;
  for (std::string_view name : {"by", "moved"}) {
    SCOPED_TRACE(name);
    InodeId id = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
    auto [opened, fh] = Open(id, O_RDONLY);
    ASSERT_EQ(opened.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
    std::string now(name);
    if (name == "moved") {
      now = "elsewhere";
      ASSERT_EQ(Rename(kRootInode, name, kRootInode, now).error, 0);
      ASSERT_EQ(Getattr(id).first.error, 0);
    }
    ASSERT_EQ(Unlink(kRootInode, now).error, 0);
    EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(++hidden)));
    EXPECT_EQ(Getattr(id).second.nlink, 1u);
  }
}

// And after an exchange of two names. A rename between two names of one file
// changes nothing, and hides nothing.
TEST_F(DirCacheFSTest, ANameThatWasExchangedIsHidden) {
  // The other names, which the cache does not know, so that no file is opened
  // by them.
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("others"), 0755), IsOk());
  for (std::string_view name : {"one", "two"}) {
    WriteFile(Path(name));
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(absl::StrCat("others/", name)), 0),
                IsOk());
  }
  WriteFile(Path("same"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("same"), DirFd::Cwd(), Path("file"), 0),
      IsOk());
  Start();
  HideRemovedFiles();
  for (std::string_view name : {"one", "two"}) {
    InodeId id = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
    auto [opened, fh] = Open(id, O_RDONLY);
    ASSERT_EQ(opened.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }
  uint64_t same = Lookup(kRootInode, "same").second.nodeid;
  ASSERT_EQ(Lookup(kRootInode, "file").second.nodeid, same);
  EXPECT_EQ(Rename(kRootInode, "same", kRootInode, "file").error, 0);
  EXPECT_EQ(Lookup(kRootInode, "same").second.nodeid, same);
  EXPECT_EQ(
      Rename2(kRootInode, "one", kRootInode, "two", RENAME_EXCHANGE).error, 0);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
  size_t hidden = 0;
  for (std::string_view name : {"one", "two"}) {
    ASSERT_EQ(Unlink(kRootInode, name).error, 0);
    EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(++hidden)));
  }
}

// One that has gone meanwhile, as when the client sent its removal twice, is
// removed.
TEST_F(DirCacheFSTest, AHiddenNameThatIsGoneIsForgotten) {
  WriteFile(Path("f"));
  Start();
  HideRemovedFiles();
  InodeId f = static_cast<InodeId>(Lookup(kRootInode, "f").second.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, HiddenIn(source_));
  ASSERT_THAT(names, SizeIs(1));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(names.front()), 0), IsOk());
  Forget(f, LookupsHeld(fs_->bookkeeping(), f));
  EXPECT_THAT(hidden_->Names(), IsEmpty());
}

// A directory whose time is none has none kept; and a file whose row counts no
// link, as one read between two removals, still has none after another.
TEST_F(DirCacheFSTest, AFileIsHiddenWhereNothingIsKnownOfTheTimesOrLinks) {
  WriteFile(Path("f"));
  Start();
  HideRemovedFiles();
  InodeId f = static_cast<InodeId>(Lookup(kRootInode, "f").second.nodeid);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE inodes SET nlink = 0 WHERE id = ", f)),
      IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  NotATime().mtime = true;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  NotATime().mtime = false;
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(1)));
  EXPECT_FALSE(hidden_->KeptTime(BackingIno(".")).has_value());
  EXPECT_EQ(Getattr(f).second.nlink, 0u);
}

// One whose time cannot be read hides nothing, and nothing is removed.
TEST_F(DirCacheFSTest, AFileIsNotHiddenWhereTheTimeCannotBeRead) {
  WriteFile(Path("f"));
  Start();
  HideRemovedFiles();
  InodeId f = static_cast<InodeId>(Lookup(kRootInode, "f").second.nodeid);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  AtBackingCall stat("statx", [](int n) {
    if (n == 1) StatxFailure() = EIO;
  });
  observers_->Add(&stat);
  EXPECT_EQ(Unlink(kRootInode, "f").error, -EIO);
  observers_->Remove(&stat);
  StatxFailure() = 0;
  EXPECT_GT(stat.count(), 0);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Lookup(kRootInode, "f").second.nodeid, static_cast<uint64_t>(f));
}

// A link of a file that has no name: as any other that was made, or was not.
TEST_F(DirCacheFSTest, ALinkOfAnUnnamedFileAsksWhetherItWasMade) {
  Start();
  HideRemovedFiles();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NameChanges() = {NameChange::kRefused};
  EXPECT_EQ(Link(tmp.id, kRootInode, "named").error, -EIO);
  EXPECT_EQ(Lookup(kRootInode, "named").second.nodeid, 0u);
  NameChanges() = {NameChange::kDoneButFailed};
  EXPECT_EQ(Link(tmp.id, kRootInode, "named").error, -ESTALE);
  EXPECT_EQ(Lookup(kRootInode, "named").first.error, -EIO);
  EXPECT_NE(Lookup(kRootInode, "named").second.nodeid, 0u);
}

// A program's sync leaves the rows of a hidden file and its directory.
TEST_F(DirCacheFSTest, AProgramsSyncKeepsTheRowsOfAHiddenName) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  WriteFile(Path("f"));
  Start();
  HideRemovedFiles();
  InodeId f = static_cast<InodeId>(Lookup(kRootInode, "f").second.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(IsDirty(ctx_, kRootInode), IsOkAndHolds(true));
  Forget(f, LookupsHeld(fs_->bookkeeping(), f));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(IsDirty(ctx_, kRootInode), IsOkAndHolds(false));
}

// The hidden name is there though the server says no to the rename, or it is
// not, and the file goes at once.
TEST_F(DirCacheFSTest, AnUnlinkAsksWhatBecameOfARenameThatFailed) {
  struct Case {
    std::string name;
    NameChange change = NameChange::kDone;
    size_t hidden = 0;
  };
  Case cases[] = {
      {.name = "refused", .change = NameChange::kRefused, .hidden = 0},
      {.name = "done", .change = NameChange::kDoneButFailed, .hidden = 1}};
  for (const Case &c : cases) WriteFile(Path(c.name));
  Start();
  HideRemovedFiles();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    InodeId id = static_cast<InodeId>(Lookup(kRootInode, c.name).second.nodeid);
    NameChanges() = {c.change};
    EXPECT_EQ(Unlink(kRootInode, c.name).error, 0);
    EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(c.hidden)));
    EXPECT_EQ(Getattr(id).first.error, c.hidden == 0 ? -ESTALE : 0);
    EXPECT_EQ(Lookup(kRootInode, c.name).second.nodeid, 0u);
  }
}

// A change of names that the server did, though its answer was lost, is told as
// done, or a program would try again what cannot be done twice. One that made a
// name is asked again (FailedMakeTest); where nobody asks again, EEXIST has the
// kernel look the name up again.
TEST_F(DirCacheFSTest, AChangeThatWasDoneThoughItFailedIsNoFailure) {
  for (std::string_view name : {"unlinked", "linked", "moved", "over"}) {
    WriteFile(Path(name));
  }
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("unlinked"), DirFd::Cwd(),
                            Path("second"), 0),
              IsOk());
  for (std::string_view name : {"removed", "from", "to"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  Start();
  HideRemovedFiles();
  auto id = [&](std::string_view name) {
    return static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
  };
  auto rmdir = [&](std::string_view name) {
    return Send(FUSE_RMDIR, static_cast<uint64_t>(kRootInode), NameBody(name))
        .error;
  };
  InodeId unlinked = id("unlinked");
  InodeId linked = id("linked");
  ASSERT_NE(id("removed"), 0);
  struct Case {
    NameChange change;
    int removal;    // what a removal and a rename answer
    int made;       // what a make and a link answer
    int nfsd_made;  // and one of nfsd's
    int asked;      // what a lookup of a name made says then
    uint32_t unlinked_links;
    uint32_t linked_links;
  };
  constexpr Case kRefusedCase = {.change = NameChange::kRefused,
                                 .removal = -EIO,
                                 .made = -EIO,
                                 .nfsd_made = -EIO,
                                 .asked = 0,
                                 .unlinked_links = 2,
                                 .linked_links = 1};
  constexpr Case kDoneCase = {.change = NameChange::kDoneButFailed,
                              .removal = 0,
                              .made = -ESTALE,
                              .nfsd_made = -EEXIST,
                              .asked = -EIO,
                              .unlinked_links = 1,
                              .linked_links = 3};
  for (const auto &[change, removal, made, nfsd_made, asked, unlinked_links,
                    linked_links] : {kRefusedCase, kDoneCase}) {
    bool done = change == NameChange::kDoneButFailed;
    SCOPED_TRACE(done);
    OtherChanges() = {change};
    EXPECT_EQ(Unlink(kRootInode, "unlinked").error, removal);
    EXPECT_EQ(Getattr(unlinked).second.nlink, unlinked_links);
    OtherChanges() = {change};
    EXPECT_EQ(rmdir("removed"), removal);
    NameChanges() = {change};
    EXPECT_EQ(Rename(kRootInode, "from", kRootInode, "to").error, removal);
    // To no name that is there, and over a file that gets no hidden name.
    NameChanges() = {change};
    EXPECT_EQ(Rename(kRootInode, "moved", kRootInode, "new").error, removal);
    OtherChanges() = {change};
    EXPECT_EQ(Mkdir(kRootInode, "made").first.error, made);
    EXPECT_EQ(Lookup(kRootInode, "made").first.error, asked);
    NameChanges() = {change};
    EXPECT_EQ(Link(linked, kRootInode, "other").error, made);
    EXPECT_EQ(Lookup(kRootInode, "other").first.error, asked);
    // As nfsd's threads, no pid of which dcfs is told.
    request_pid_ = 0;
    OtherChanges() = {change};
    EXPECT_EQ(Mkdir(kRootInode, "nfsd's").first.error, nfsd_made);
    NameChanges() = {change};
    WatchDrops();
    EXPECT_EQ(Link(linked, kRootInode, "nfsd's link").error, nfsd_made);
    // Its link count, which the kernel would keep.
    if (done) ExpectDrops({kRootInode, linked, kRootInode});
    request_pid_.reset();
    EXPECT_EQ(Getattr(linked).second.nlink, linked_links);
    for (std::string_view name : {"unlinked", "removed", "from", "moved"}) {
      EXPECT_EQ(id(name) == 0, done) << name;
    }
    for (std::string_view name :
         {"new", "made", "other", "nfsd's", "nfsd's link"}) {
      EXPECT_EQ(id(name) != 0, done) << name;
    }
  }
  NameChanges() = {NameChange::kRefused, NameChange::kDoneButFailed};
  EXPECT_EQ(Rename(kRootInode, "new", kRootInode, "over").error, 0);
  EXPECT_EQ(id("new"), 0);
}

// So does a file stay that a rename replaces: by a hidden link of it from
// before; or, if a program may have it open by the name, the name is renamed
// first. One with another name needs neither, if it was not opened by this one.
TEST_F(DirCacheFSTest, AReplacedFileStaysByAHiddenNameUntilItsForget) {
  constexpr std::string_view kOld = "old";
  constexpr std::string_view kNew = "newer";
  struct Case {
    std::string dir;
    bool linked = false;
    bool opened = false;
    bool is_open = false;
    size_t hidden = 1;
  };
  Case cases[] = {
      {.dir = "unopened"},
      {.dir = "opened", .opened = true},
      {.dir = "open", .opened = true, .is_open = true},
      {.dir = "linked", .linked = true, .hidden = 0},
      {.dir = "linked_opened", .linked = true, .opened = true},
      {.dir = "linked_open", .linked = true, .opened = true, .is_open = true}};
  // The other names, which the cache does not know, so that no file is opened
  // by them.
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("others"), 0755), IsOk());
  for (const Case &c : cases) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(c.dir), 0755), IsOk());
    WriteFile(Path(absl::StrCat(c.dir, "/file")), kOld);
    WriteFile(Path(absl::StrCat(c.dir, "/new")), kNew);
    if (c.linked) {
      ASSERT_THAT(
          BackingLinkat(DirFd::Cwd(), Path(absl::StrCat(c.dir, "/file")),
                        DirFd::Cwd(), Path(absl::StrCat("others/", c.dir)), 0),
          IsOk());
    }
  }
  Start();
  HideRemovedFiles();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.dir);
    InodeId dir = static_cast<InodeId>(Lookup(kRootInode, c.dir).second.nodeid);
    InodeId old = static_cast<InodeId>(Lookup(dir, "file").second.nodeid);
    uint64_t fh = 0;
    if (c.opened) {
      Reply opened;
      std::tie(opened, fh) = Open(old, O_RDONLY);
      ASSERT_EQ(opened.error, 0);
      if (!c.is_open) ASSERT_EQ(Release(old, fh).error, 0);
    }
    ASSERT_EQ(Rename(dir, "new", dir, "file").error, 0);
    EXPECT_THAT(HiddenIn(Path(c.dir)), IsOkAndHolds(SizeIs(c.hidden)));
    EXPECT_FALSE(hidden_->unreturned().has_value());
    EXPECT_THAT(List(dir, /*plus=*/false),
                IsOkAndHolds(UnorderedElementsAre(".", "..", "file")));
    EXPECT_EQ(Lookup(dir, "file").second.attr.size, kNew.size());
    auto [kept, attr] = Getattr(old);
    EXPECT_EQ(kept.error, 0);
    EXPECT_EQ(attr.nlink, c.linked ? 1u : 0u);
    EXPECT_EQ(attr.size, kOld.size());
    if (c.is_open) ASSERT_EQ(Release(old, fh).error, 0);
    if (c.linked) continue;
    Forget(old, LookupsHeld(fs_->bookkeeping(), old));
    EXPECT_THAT(HiddenIn(Path(c.dir)), IsOkAndHolds(IsEmpty()));
  }
}

// What becomes of a replacement if the server says no to a call of it, which it
// has done all the same or has not: the name is one file's or the other's, and
// the program is told which, unless the server refuses to give it back too.
TEST_F(DirCacheFSTest, AReplacementAsksWhatBecameOfACallThatFailed) {
  using enum NameChange;
  constexpr uint64_t kOld = 3;
  constexpr uint64_t kNew = 5;
  struct Case {
    std::string dir;
    bool open = false;  // so its name is renamed first, not linked
    std::deque<NameChange> changes;
    int error = 0;
    size_t hidden = 0;
    uint64_t size = kNew;  // of the file that has the name after
  };
  Case cases[] = {
      {.dir = "no_link", .changes = {kRefused}},
      {.dir = "link_done", .changes = {kDoneButFailed}, .hidden = 1},
      {.dir = "linked_for_nothing",
       .changes = {kDone, kRefused},
       .error = -EIO,
       .size = kOld},
      {.dir = "linked_and_done",
       .changes = {kDone, kDoneButFailed},
       .hidden = 1},
      {.dir = "not_taken", .open = true, .changes = {kRefused}, .hidden = 1},
      {.dir = "neither", .open = true, .changes = {kRefused, kRefused}},
      {.dir = "taken_done",
       .open = true,
       .changes = {kDoneButFailed},
       .hidden = 1},
      {.dir = "rename_done",
       .open = true,
       .changes = {kDone, kDoneButFailed},
       .hidden = 1},
      {.dir = "returned",
       .open = true,
       .changes = {kDone, kRefused},
       .error = -EIO,
       .size = kOld},
      {.dir = "return_done",
       .open = true,
       .changes = {kDone, kRefused, kDoneButFailed},
       .error = -EIO,
       .size = kOld},
      {.dir = "returned_later",
       .open = true,
       .changes = {kDone, kRefused, kRefused},
       .error = -EIO,
       .size = kOld}};
  for (const Case &c : cases) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(c.dir), 0755), IsOk());
    WriteFile(Path(absl::StrCat(c.dir, "/file")), "old");
    WriteFile(Path(absl::StrCat(c.dir, "/new")), "newer");
  }
  Start();
  HideRemovedFiles();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.dir);
    InodeId dir = static_cast<InodeId>(Lookup(kRootInode, c.dir).second.nodeid);
    InodeId old = static_cast<InodeId>(Lookup(dir, "file").second.nodeid);
    if (c.open) ASSERT_EQ(Open(old, O_RDONLY).first.error, 0);
    NameChanges() = c.changes;
    EXPECT_EQ(Rename(dir, "new", dir, "file").error, c.error);
    EXPECT_THAT(NameChanges(), IsEmpty());
    EXPECT_THAT(HiddenIn(Path(c.dir)), IsOkAndHolds(SizeIs(c.hidden)));
    EXPECT_EQ(Lookup(dir, "file").second.attr.size, c.size);
    EXPECT_FALSE(hidden_->unreturned().has_value());
  }
}

// A later run looks for the connection that this one had when it hid a file:
// while it lives a program may have the file.
TEST_F(DirCacheFSTest, ANoteOfAHiddenNameHasTheRunsConnection) {
  AssertMayWaitForDisk();
  WriteFile(Path("file"));
  Start();
  HideRemovedFiles();
  constexpr uint32_t kConnection = 7;
  fs_->NoteOwnConnection(kConnection);
  ASSERT_EQ(Lookup(kRootInode, "file").first.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "file").error, 0);
  EXPECT_THAT(hidden_->Directories(),
              IsOkAndHolds(ElementsAre(
                  Field(&NotedDirectory::connection, kConnection))));
}

// A file that has another name gets no hidden name where that cannot be noted:
// nothing would say after a crash that the hidden one counts for no program.
TEST_F(DirCacheFSTest, AFileWithAnotherNameIsNotHiddenWhereItCannotBeNoted) {
  for (std::string_view name : {"file", "replaced"}) {
    WriteFile(Path(name));
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(absl::StrCat("other_", name)), 0),
                IsOk());
  }
  WriteFile(Path("new"));
  Start();
  HideRemovedFiles();
  for (std::string_view name : {"file", "replaced"}) {
    InodeId id = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
    ASSERT_EQ(Open(id, O_RDONLY).first.error, 0);
  }
  ASSERT_THAT(db_.Exec("ALTER TABLE noted_directories RENAME TO away"), IsOk());
  EXPECT_EQ(Unlink(kRootInode, "file").error, 0);
  EXPECT_EQ(Rename(kRootInode, "new", kRootInode, "replaced").error, 0);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(db_.Exec("ALTER TABLE away RENAME TO noted_directories"), IsOk());
}

// While the server does not give back a name that dcfs took, what needs the
// directory fails, and no program is told that the name is not there.
TEST_F(DirCacheFSTest, ANameThatDoesNotComeBackIsNotToldToBeGone) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/file"), "old");
  WriteFile(Path("d/new"), "newer");
  WriteFile(Path("removed"));
  Start();
  HideRemovedFiles();
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  InodeId old = static_cast<InodeId>(Lookup(dir, "file").second.nodeid);
  InodeId removed =
      static_cast<InodeId>(Lookup(kRootInode, "removed").second.nodeid);
  ASSERT_EQ(Open(old, O_RDONLY).first.error, 0);
  NameChanges() = {NameChange::kDone};
  constexpr size_t kUntilCleared = 100;
  NameChanges().resize(kUntilCleared, NameChange::kRefused);
  EXPECT_EQ(Rename(dir, "new", dir, "file").error, -EINTR);
  EXPECT_EQ(Lookup(dir, "file").first.error, -EIO);
  EXPECT_THAT(List(dir, /*plus=*/false), Not(IsOk()));
  EXPECT_EQ(Unlink(dir, "new").error, -EIO);
  EXPECT_TRUE(hidden_->unreturned().has_value());
  // Nor does a hidden name go meanwhile: it may be the file's only one.
  std::deque<NameChange> refusals = std::exchange(NameChanges(), {});
  ASSERT_EQ(Unlink(kRootInode, "removed").error, 0);
  NameChanges() = std::move(refusals);
  Forget(removed, LookupsHeld(fs_->bookkeeping(), removed));
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(SizeIs(1)));

  NameChanges().clear();
  // The name goes back inside this lookup: what was read of the file and of
  // the directory before may not be recorded after it.
  CacheFill fill = BeginFill(ctx_);
  ASSERT_TRUE(CanFill(ctx_, fill, old));
  ASSERT_TRUE(CanFill(ctx_, fill, dir));
  AtBackingCall back("renameat2", [&](int /*n*/) {
    EXPECT_FALSE(CanFill(ctx_, fill, old));
    EXPECT_FALSE(CanFill(ctx_, fill, dir));
  });
  observers_->Add(&back);
  EXPECT_EQ(Lookup(dir, "file").second.nodeid, static_cast<uint64_t>(old));
  observers_->Remove(&back);
  EXPECT_EQ(back.count(), 1);
  EXPECT_FALSE(CanFill(ctx_, fill, old));
  EXPECT_FALSE(CanFill(ctx_, fill, dir));
  // The lookup itself read the name after that, and records it.
  EXPECT_THAT(CachedLookup(ctx_, dir, "file"),
              IsOkAndHolds(testing::Field(&LookupResult::kind,
                                          LookupResult::Kind::kFound)));
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(IsEmpty()));
  EXPECT_FALSE(hidden_->unreturned().has_value());
  // It goes with the next change of its directory.
  ASSERT_EQ(Mkdir(kRootInode, "made").first.error, 0);
  EXPECT_THAT(HiddenIn(source_), IsOkAndHolds(IsEmpty()));
}

// A time that dcfs gives a directory back is a change as a program's is: marked
// before it is made, so that a start after a kill knows of it.
TEST_F(DirCacheFSTest, ATimeIsPutBackOnceItsDirectoryIsMarked) {
  Start();
  HideRemovedFiles();
  constexpr int64_t kLongAgo = 1'000'000'000;
  hidden_->KeepTime(BackingIno("."), kRootInode,
                    absl::FromUnixSeconds(kLongAgo));
  std::optional<CacheFill> fill;
  AtBackingCall put("utimensat, statx", [&](int /*n*/) {
    EXPECT_THAT(HasMutationMark(ctx_, kRootInode), IsOkAndHolds(true));
    EXPECT_THAT(GetAttr(ctx_, kRootInode),
                IsOkAndHolds(testing::Field(&CachedAttr::valid, false)));
    EXPECT_FALSE(CanFill(ctx_, *fill, kRootInode));
  });
  observers_->Add(&put);
  // (Its attributes are read once they are not known.)
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  // Nor may what was read before the time was put back be recorded after it.
  fill = BeginFill(ctx_);
  ASSERT_TRUE(CanFill(ctx_, *fill, kRootInode));
  Getattr(kRootInode);
  EXPECT_FALSE(CanFill(ctx_, *fill, kRootInode));
  observers_->Remove(&put);
  EXPECT_EQ(put.count(), 1);
}

// A call that failed, and of which the server did not say either at first what
// it did: where it was done, the answer is EINTR, on which the kernel asks for
// the names again, and the time kept for the directory is not put back.
TEST_F(DirCacheFSTest, AChangeThatWasDoneUnseenHasTheKernelAskAgain) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("directory"), 0755), IsOk());
  for (std::string_view name : {"kept", "gone", "replaced"}) {
    WriteFile(Path(name), "old");
  }
  WriteFile(Path("new"), "newer");
  Start();
  HideRemovedFiles();
  // The look after call `last` of `syscall` fails.
  constexpr int64_t kLongAgo = 1'000'000'000;
  absl::Time kept_time = absl::FromUnixSeconds(kLongAgo);
  auto unseen = [&](int last, absl::FunctionRef<Reply()> call,
                    std::string_view syscall = "renameat2") {
    hidden_->DropTimeOf(BackingIno("."));
    hidden_->KeepTime(BackingIno("."), kRootInode, kept_time);
    AtBackingCall renames(syscall, [&](int count) {
      if (count == last) StatxFailure() = EIO;
    });
    observers_->Add(&renames);
    int error = call().error;
    observers_->Remove(&renames);
    return error;
  };
  auto id = [&](std::string_view name) {
    return static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
  };
  auto has_kept_time = [&] {
    auto attr = Getattr(kRootInode).second;
    return absl::FromUnixSeconds(static_cast<int64_t>(attr.mtime)) == kept_time;
  };
  InodeId kept = id("kept");
  NameChanges() = {NameChange::kRefused};
  EXPECT_EQ(unseen(1, [&] { return Unlink(kRootInode, "kept"); }), -EIO);
  EXPECT_EQ(id("kept"), kept);
  EXPECT_TRUE(has_kept_time());

  InodeId gone = id("gone");
  ASSERT_NE(gone, 0);
  uint64_t gone_ino = BackingIno("gone");
  NameChanges() = {NameChange::kDoneButFailed};
  EXPECT_EQ(unseen(1, [&] { return Unlink(kRootInode, "gone"); }), -EINTR);
  EXPECT_FALSE(has_kept_time());
  EXPECT_EQ(id("gone"), 0);
  // The file's next look asks for the hidden name, which is there.
  EXPECT_THAT(hidden_->DoubtedOf(gone_ino), SizeIs(1));
  EXPECT_EQ(Getattr(gone).second.nlink, 0u);
  EXPECT_THAT(hidden_->DoubtedOf(gone_ino), IsEmpty());

  ASSERT_NE(id("directory"), 0);
  OtherChanges() = {NameChange::kDoneButFailed};
  EXPECT_EQ(
      unseen(
          1,
          [&] { return Send(FUSE_RMDIR, kRootInode, NameBody("directory")); },
          "unlinkat"),
      -EINTR);
  EXPECT_FALSE(has_kept_time());
  EXPECT_EQ(id("directory"), 0);

  // The kernel has no entry of a name that is to be made, and asks again.
  OtherChanges() = {NameChange::kDoneButFailed};
  EXPECT_EQ(unseen(
                1, [&] { return Mkdir(kRootInode, "made").first; }, "mkdirat"),
            -ESTALE);
  EXPECT_FALSE(has_kept_time());
  // The client sent the call twice.
  ASSERT_EQ(id("twice"), 0);
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("twice"), 0755), IsOk());
  EXPECT_EQ(unseen(
                0, [&] { return Mkdir(kRootInode, "twice").first; }, "mkdirat"),
            -EEXIST);
  EXPECT_FALSE(has_kept_time());

  InodeId replaced = id("replaced");
  ASSERT_EQ(Open(replaced, O_RDONLY).first.error, 0);
  NameChanges() = {NameChange::kDone, NameChange::kDoneButFailed};
  EXPECT_EQ(
      unseen(2,
             [&] { return Rename(kRootInode, "new", kRootInode, "replaced"); }),
      -EINTR);
  EXPECT_FALSE(has_kept_time());
  EXPECT_NE(id("replaced"), replaced);
  EXPECT_EQ(id("new"), 0);

  // To a name that was not there.
  ASSERT_EQ(id("elsewhere"), 0);
  NameChanges() = {NameChange::kDoneButFailed};
  EXPECT_EQ(unseen(1,
                   [&] {
                     return Rename(kRootInode, "kept", kRootInode, "elsewhere");
                   }),
            -EINTR);
  EXPECT_FALSE(has_kept_time());
  EXPECT_EQ(id("elsewhere"), kept);
}

// The hidden name of a file that has another name waits for the next change of
// its directory once the kernel has forgotten the file: it holds no space, and
// its removal would move the directory's times.
TEST_F(DirCacheFSTest, AHiddenNameOfAFileWithAnotherWaitsForAChange) {
  for (std::string_view name : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  WriteFile(Path("d/a"));
  // The cache does not know it yet, so the file is opened by the other one.
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("d/a"), DirFd::Cwd(), Path("e/b"), 0),
      IsOk());
  Start();
  HideRemovedFiles();
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  InodeId file = static_cast<InodeId>(Lookup(dir, "a").second.nodeid);
  auto [opened, fh] = Open(file, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  ASSERT_EQ(Release(file, fh).error, 0);
  ASSERT_EQ(Unlink(dir, "a").error, 0);
  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(1)));
  InodeId other = static_cast<InodeId>(Lookup(kRootInode, "e").second.nodeid);
  EXPECT_EQ(Lookup(other, "b").second.attr.nlink, 1u);
  ASSERT_EQ(Mkdir(dir, "made").first.error, 0);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Lookup(other, "b").second.attr.nlink, 1u);
}

// A hidden name that the server has removed or given back, though its answer
// was an error, counts for no other name of the file: the next look at the file
// asks for it.
TEST_F(DirCacheFSTest, AHiddenNameThatWentUnseenIsNotTakenFromTheLinks) {
  for (std::string_view name : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  for (std::string_view name : {"d/a", "old", "new"}) WriteFile(Path(name));
  // The cache does not know it yet, so the file is opened by the other one.
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("d/a"), DirFd::Cwd(), Path("e/b"), 0),
      IsOk());
  Start();
  HideRemovedFiles();
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  InodeId file = static_cast<InodeId>(Lookup(dir, "a").second.nodeid);
  auto [opened, fh] = Open(file, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  ASSERT_EQ(Release(file, fh).error, 0);
  ASSERT_EQ(Unlink(dir, "a").error, 0);
  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  AtBackingCall removal("unlinkat", [](int /*count*/) {
    OtherChanges() = {NameChange::kDoneButFailed};
  });
  observers_->Add(&removal);
  ASSERT_EQ(Mkdir(dir, "made").first.error, 0);
  observers_->Remove(&removal);
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(IsEmpty()));
  InodeId other = static_cast<InodeId>(Lookup(kRootInode, "e").second.nodeid);
  EXPECT_EQ(Lookup(other, "b").second.attr.nlink, 1u);

  InodeId old = static_cast<InodeId>(Lookup(kRootInode, "old").second.nodeid);
  ASSERT_EQ(Open(old, O_RDONLY).first.error, 0);
  // The name is taken, the rename over it fails, and nobody can say whether the
  // name came back.
  NameChanges() = {NameChange::kDone, NameChange::kRefused,
                   NameChange::kDoneButFailed};
  AtBackingCall renames("renameat2", [](int /*count*/) {
    if (NameChanges().size() == 1) StatxFailure() = EIO;
  });
  observers_->Add(&renames);
  EXPECT_NE(Rename(kRootInode, "new", kRootInode, "old").error, 0);
  observers_->Remove(&renames);
  EXPECT_THAT(HiddenIn(Path(".")), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Getattr(old).second.nlink, 1u);
}

// A hidden name in doubt whose directory the server has no more is gone, and
// the file's attributes can be read. That a call answers ESTALE does not say so
// yet: a server does that too before it has loaded the export.
// No proof: tried in hidden_step_stat_file, with IsGoneOnServer as it is, where
// crux finds no end. So that and is_gone_on_server_* (tools/parser_proof) are
// two proofs, each with a stand-in for the other, and this is a run of both.
TEST_F(DirCacheFSTest, AHiddenNameInDoubtGoesWithItsDirectoryAlone) {
  for (std::string_view name : {"kept", "d", "above", "above/d"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  WriteFile(Path("d/a"));
  WriteFile(Path("above/d/a"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("d/a"), DirFd::Cwd(), Path("kept/1"), 0),
      IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("above/d/a"), DirFd::Cwd(),
                            Path("kept/2"), 0),
              IsOk());
  Start();
  HideRemovedFiles();
  InodeId above =
      static_cast<InodeId>(Lookup(kRootInode, "above").second.nodeid);
  struct Case {
    InodeId parent;
    std::string_view path;
    // How many directories answer ESTALE, from this one up.
    int stale = 0;
  };
  for (auto [parent, path, stale] :
       {Case{.parent = kRootInode, .path = "d", .stale = 1},
        Case{.parent = above, .path = "above/d", .stale = 2}}) {
    SCOPED_TRACE(path);
    InodeId dir = static_cast<InodeId>(Lookup(parent, "d").second.nodeid);
    InodeId file = static_cast<InodeId>(Lookup(dir, "a").second.nodeid);
    ASSERT_EQ(Open(file, O_RDONLY).first.error, 0);
    ASSERT_EQ(Unlink(dir, "a").error, 0);
    std::vector<HiddenFiles::HiddenName> names = hidden_->Names();
    ASSERT_THAT(names, SizeIs(1));
    const HiddenFiles::HiddenName &hidden = names.front();

    hidden_->Doubt(hidden.ino, hidden.name);
    // The first is of the file.
    auto answer_estale = [stale](int count) {
      if (count > 1 && count <= 1 + stale) StatxFailure() = ESTALE;
    };
    AtBackingCall restart("statx", answer_estale);
    observers_->Add(&restart);
    EXPECT_EQ(Getattr(file).first.error, -ESTALE);
    observers_->Remove(&restart);
    EXPECT_THAT(hidden_->Names(), SizeIs(1));
    EXPECT_EQ(Getattr(file).second.nlink, 1u);
    EXPECT_THAT(hidden_->Names(), SizeIs(1));

    hidden_->Doubt(hidden.ino, hidden.name);
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(),
                        Path(absl::StrCat(path, "/", hidden.name.name)), 0),
        IsOk());
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(path), AT_REMOVEDIR),
                IsOk());
    if (parent == above) {
      ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("above"), AT_REMOVEDIR),
                  IsOk());
    }
    AtBackingCall gone("statx", answer_estale);
    observers_->Add(&gone);
    EXPECT_EQ(Getattr(file).second.nlink, 1u);
    observers_->Remove(&gone);
    EXPECT_THAT(hidden_->Names(), IsEmpty());
  }
}

// The removal of a hidden name whose directory the server has no more is done.
// Where nothing shows that the directory is gone, the name is kept.
// No proof: tried hidden_step_remove (tools/parser_proof), which has a stand-in
// for OpenNode and the calls. This runs the real ones.
TEST_F(DirCacheFSTest, ARemovalOfAHiddenNameIsDoneIfItsDirectoryIsGone) {
  enum class Gone : uint8_t { kNo, kBeforeTheOpen, kAfterTheOpen };
  struct Case {
    std::string dir;
    Gone gone;
    bool has_known_name = true;
    int error = 0;
  };
  std::vector<Case> cases = {
      {.dir = "before", .gone = Gone::kBeforeTheOpen},
      {.dir = "after", .gone = Gone::kAfterTheOpen},
      {.dir = "unnamed",
       .gone = Gone::kBeforeTheOpen,
       .has_known_name = false,
       .error = ESTALE},
      {.dir = "there", .gone = Gone::kNo, .error = ESTALE},
  };
  for (const Case &c : cases) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(c.dir), 0755), IsOk());
    WriteFile(Path(absl::StrCat(c.dir, "/a")));
  }
  Start();
  HideRemovedFiles();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.dir);
    InodeId dir = static_cast<InodeId>(Lookup(kRootInode, c.dir).second.nodeid);
    InodeId file = static_cast<InodeId>(Lookup(dir, "a").second.nodeid);
    ASSERT_EQ(Open(file, O_RDONLY).first.error, 0);
    ASSERT_EQ(Unlink(dir, "a").error, 0);
    std::vector<HiddenFiles::HiddenName> names = hidden_->Names();
    ASSERT_THAT(names, SizeIs(1));
    const HiddenFiles::HiddenName &hidden = names.front();
    auto remove_directory = [&] {
      EXPECT_THAT(
          BackingUnlinkat(DirFd::Cwd(),
                          Path(absl::StrCat(c.dir, "/", hidden.name.name)), 0),
          IsOk());
      EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(c.dir), AT_REMOVEDIR),
                  IsOk());
    };
    if (c.gone == Gone::kBeforeTheOpen) {
      remove_directory();
      // The kernel may still have it in memory.
      OpenByHandleFailures() = {ESTALE};
    }
    if (!c.has_known_name) {
      ASSERT_THAT(
          db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL "
                   "WHERE name = CAST('unnamed' AS BLOB)"),
          IsOk());
    }
    AtBackingCall unlink("unlinkat", [&](int /*count*/) {
      if (c.gone == Gone::kAfterTheOpen) remove_directory();
      OtherChanges() = {NameChange::kStale};
    });
    observers_->Add(&unlink);
    absl::Status removed =
        RemoveHiddenAt(ctx_, request_, BeginGuardsOnly(ctx_, {}), *hidden_,
                       hidden.ino, hidden.name);
    observers_->Remove(&unlink);
    EXPECT_EQ(removed.ok() ? 0 : StatusToErrno(removed), c.error) << removed;
    EXPECT_EQ(unlink.count(), c.gone == Gone::kBeforeTheOpen ? 0 : 1);
    EXPECT_THAT(hidden_->Names(), SizeIs(c.error == 0 ? 0 : 1));
    hidden_->Remove(hidden.ino, hidden.name);
  }
}

// A directory without a row is gone. One whose row has no handle cannot be
// asked about, so a name in it stays, in doubt.
// No proof: tried is_gone_on_server_* (tools/parser_proof), which has a
// stand-in for the rows. This reads real ones.
TEST_F(DirCacheFSTest, ADirectoryWithoutAHandleIsNotTakenForGone) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  HideRemovedFiles();
  InodeId dir = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  InodeId file = static_cast<InodeId>(Lookup(dir, "a").second.nodeid);
  ASSERT_EQ(Open(file, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(dir, "a").error, 0);
  std::vector<HiddenFiles::HiddenName> names = hidden_->Names();
  ASSERT_THAT(names, SizeIs(1));
  hidden_->Doubt(names.front().ino, names.front().name);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET handle_type = NULL, "
                                    "handle = NULL WHERE id = ",
                                    dir)),
              IsOk());
  EXPECT_FALSE(IsGoneOnServer(ctx_, request_, dir));
  EXPECT_NE(Getattr(file).first.error, 0);
  EXPECT_THAT(hidden_->Names(), SizeIs(1));
  // Chosen: an id that no row here has.
  constexpr InodeId kNoRow{1 << 20};
  EXPECT_TRUE(IsGoneOnServer(ctx_, request_, kNoRow));
}

// An rmdir takes a directory whose names are all hidden, as natively: a file
// that a program has moves to the directory above, one that nobody needs goes.
// A rename of another directory over it does the same.
TEST_F(DirCacheFSTest, ADirectoryOfHiddenNamesCanBeRemoved) {
  AssertMayWaitForDisk();
  struct Case {
    std::string dir;
    bool by_rename = false;
    bool other_file = false;
    std::deque<NameChange> changes = {};
    int error = 0;
  };
  Case cases[] = {
      {.dir = "removed"},
      {.dir = "answered_late", .changes = {NameChange::kDoneButFailed}},
      {.dir = "replaced", .by_rename = true},
      // A server may say so of a directory that is not empty.
      {.dir = "exists", .by_rename = true, .changes = {NameChange::kExists}},
      {.dir = "refused",
       .changes = {NameChange::kRefused},
       .error = -ENOTEMPTY},
      {.dir = "not_empty", .other_file = true, .error = -ENOTEMPTY}};
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("others"), 0755), IsOk());
  for (const Case &c : cases) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(c.dir), 0755), IsOk());
    ASSERT_THAT(
        BackingMkdirat(DirFd::Cwd(), Path(absl::StrCat(c.dir, "/d")), 0755),
        IsOk());
    ASSERT_THAT(
        BackingMkdirat(DirFd::Cwd(), Path(absl::StrCat(c.dir, "/new")), 0755),
        IsOk());
    WriteFile(Path(absl::StrCat(c.dir, "/d/open")), "text");
    WriteFile(Path(absl::StrCat(c.dir, "/d/linked")));
    ASSERT_THAT(
        BackingLinkat(DirFd::Cwd(), Path(absl::StrCat(c.dir, "/d/linked")),
                      DirFd::Cwd(), Path(absl::StrCat("others/", c.dir)), 0),
        IsOk());
  }
  Start();
  HideRemovedFiles();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.dir);
    InodeId above =
        static_cast<InodeId>(Lookup(kRootInode, c.dir).second.nodeid);
    InodeId dir = static_cast<InodeId>(Lookup(above, "d").second.nodeid);
    InodeId open = static_cast<InodeId>(Lookup(dir, "open").second.nodeid);
    InodeId linked = static_cast<InodeId>(Lookup(dir, "linked").second.nodeid);
    auto [opened, fh] = Open(open, O_RDONLY);
    ASSERT_EQ(opened.error, 0);
    auto [opened_linked, linked_fh] = Open(linked, O_RDONLY);
    ASSERT_EQ(opened_linked.error, 0);
    ASSERT_EQ(Release(linked, linked_fh).error, 0);
    ASSERT_EQ(Unlink(dir, "open").error, 0);
    ASSERT_EQ(Unlink(dir, "linked").error, 0);
    Forget(linked, LookupsHeld(fs_->bookkeeping(), linked));
    ASSERT_THAT(HiddenIn(Path(absl::StrCat(c.dir, "/d"))),
                IsOkAndHolds(SizeIs(2)));
    if (c.other_file) WriteFile(Path(absl::StrCat(c.dir, "/d/other")));

    NameChanges() = c.changes;
    // The rename itself comes first.
    int error = c.by_rename ? Rename(above, "new", above, "d").error
                            : Send(FUSE_RMDIR, static_cast<uint64_t>(above),
                                   NameBody("d"))
                                  .error;
    EXPECT_EQ(error, c.error);
    EXPECT_THAT(NameChanges(), IsEmpty());
    EXPECT_THAT(HiddenIn(Path(c.dir)),
                IsOkAndHolds(SizeIs(error == 0 ? 1 : 0)));
    // It has no name that a program sees, and is there.
    EXPECT_EQ(Getattr(open).second.nlink, 0u);
    EXPECT_THAT(List(above, /*plus=*/false),
                IsOkAndHolds(
                    Not(Contains(::testing::ResultOf(MayBeHiddenName, true)))));
    ASSERT_EQ(Release(open, fh).error, 0);
    Forget(open, LookupsHeld(fs_->bookkeeping(), open));
    EXPECT_THAT(HiddenIn(Path(c.dir)), IsOkAndHolds(IsEmpty()));
  }
  // The notes of those that are gone went with them. Left are those of the two
  // others, and of the five directories above that a file was to move to.
  EXPECT_THAT(hidden_->Directories(), IsOkAndHolds(SizeIs(7)));
}

// What was read of a directory before its removal is not recorded after it:
// another may have its number by then. Nor is it if the removal could not read
// whose number it was.
// No proof: tried remove_dir_on_nfs and the renames (tools/parser_proof), which
// prove that the number is named, and upsert_inode_removed
// (tools/sqlite_proof), that it is asked about, each with a stand-in for the
// other. This runs both.
TEST_F(DirCacheFSTest, NothingIsRecordedOfADirectoryFromBeforeItsRemoval) {
  struct Case {
    std::string dir;
    bool by_rename = false;
    bool unread = false;
  };
  // Dcfs cannot read the row of `id` when it looks at what the name holds.
  struct UnreadUntilTheSyscall : ProtocolEvents {
    explicit UnreadUntilTheSyscall(InodeId inode) : id(inode) {}
    void NameResolved(Context &ctx, InodeId /*parent*/,
                      std::string_view /*name*/, bool /*found*/) override {
      SetOwner(ctx, -1);
    }
    void MutationSyscallStarting(Context &ctx) override { SetOwner(ctx, 0); }
    void SetOwner(Context &ctx, int uid) const {
      EXPECT_THAT(ctx.db.Exec(absl::StrCat("UPDATE inodes SET uid = ", uid,
                                           " WHERE id = ", id)),
                  IsOk());
    }
    InodeId id;
  };
  Case cases[] = {
      {.dir = "removed"},
      {.dir = "replaced", .by_rename = true},
      {.dir = "removed_unread", .unread = true},
      {.dir = "replaced_unread", .by_rename = true, .unread = true}};
  for (const Case &c : cases) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(c.dir), 0755), IsOk());
    ASSERT_THAT(
        BackingMkdirat(DirFd::Cwd(), Path(absl::StrCat("new_", c.dir)), 0755),
        IsOk());
  }
  Start();
  HideRemovedFiles();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.dir);
    std::string new_dir = absl::StrCat("new_", c.dir);
    ASSERT_NE(Lookup(kRootInode, new_dir).second.nodeid, 0u);
    InodeId dir = static_cast<InodeId>(Lookup(kRootInode, c.dir).second.nodeid);
    ASSERT_OK_AND_ASSIGN(AttrAndHandle read, GetAttrAndHandle(ctx_, dir));
    ASSERT_OK_AND_ASSIGN(
        struct statx stx,
        BackingStatx(DirFd::Cwd(), Path(c.dir), AT_SYMLINK_NOFOLLOW,
                     STATX_BASIC_STATS | STATX_BTIME));
    UnreadUntilTheSyscall unread(dir);
    if (c.unread) observers_->Add(&unread);
    CacheFill snapshot = BeginFill(ctx_);
    int error = c.by_rename
                    ? Rename(kRootInode, new_dir, kRootInode, c.dir).error
                    : Rmdir(kRootInode, c.dir).error;
    if (c.unread) observers_->Remove(&unread);
    ASSERT_EQ(error, 0);
    absl::Status recorded =
        UpsertInode(ctx_, snapshot, read.handle, stx, /*backing_gen=*/0,
                    StatOnDisk::kNotKnownToDiffer)
            .status();
    EXPECT_EQ(StatusToErrno(recorded), ESTALE) << recorded;
  }
}

// No program sees the modification time of a directory move by what dcfs does
// there for itself: a hidden name that goes, or one that is made for a rename
// which the server then refuses. That of a program's own change stays.
TEST_F(DirCacheFSTest, ADirectoryKeepsItsTimeWhereNoProgramChangedIt) {
  constexpr timespec kLongAgo = {.tv_sec = 1'000'000'000, .tv_nsec = 7};
  for (std::string_view name : {"forgotten", "refused", "taken", "link",
                                "mkdir", "made", "untouched", "changed"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
    WriteFile(Path(absl::StrCat(name, "/file")), "old");
    WriteFile(Path(absl::StrCat(name, "/new")), "newer");
    timespec times[] = {kLongAgo, kLongAgo};
    ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path(name), times, 0), IsOk());
  }
  Start();
  HideRemovedFiles();
  auto modified = [&](std::string_view name) -> absl::StatusOr<absl::Time> {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(DirFd::Cwd(), Path(name), 0, STATX_MTIME));
    return absl::TimeFromTimespec(
        {.tv_sec = stx.stx_mtime.tv_sec, .tv_nsec = stx.stx_mtime.tv_nsec});
  };
  auto told = [&](InodeId dir) {
    auto attr = Getattr(dir).second;
    return absl::TimeFromTimespec(
        {.tv_sec = static_cast<time_t>(attr.mtime), .tv_nsec = attr.mtimensec});
  };
  auto id = [&](InodeId dir, std::string_view name) {
    return static_cast<InodeId>(Lookup(dir, name).second.nodeid);
  };

  // The unlink moves it, and the FORGET does not.
  InodeId dir = id(kRootInode, "forgotten");
  InodeId file = id(dir, "file");
  ASSERT_EQ(Unlink(dir, "file").error, 0);
  absl::Time unlinked = told(dir);
  EXPECT_GT(unlinked, absl::TimeFromTimespec(kLongAgo));
  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  EXPECT_THAT(HiddenIn(Path("forgotten")), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(told(dir), unlinked);
  EXPECT_THAT(modified("forgotten"), IsOkAndHolds(unlinked));

  for (std::string_view name : {"refused", "taken"}) {
    SCOPED_TRACE(name);
    dir = id(kRootInode, name);
    file = id(dir, "file");
    if (name == "taken") ASSERT_EQ(Open(file, O_RDONLY).first.error, 0);
    NameChanges() = {NameChange::kDone, NameChange::kRefused};
    ASSERT_EQ(Rename(dir, "new", dir, "file").error, -EIO);
    EXPECT_EQ(told(dir), absl::TimeFromTimespec(kLongAgo));
    EXPECT_THAT(modified(name), IsOkAndHolds(absl::TimeFromTimespec(kLongAgo)));
  }

  // Nor do changes that the server refuses, though a hidden name that waited
  // goes before them.
  for (std::string_view name : {"link", "mkdir"}) {
    SCOPED_TRACE(name);
    dir = id(kRootInode, name);
    file = id(dir, "file");
    ASSERT_EQ(Link(file, kRootInode, name).error, -EEXIST);
    ASSERT_EQ(Link(file, kRootInode, absl::StrCat(name, "ed")).error, 0);
    auto [opened, fh] = Open(file, O_RDONLY);
    ASSERT_EQ(opened.error, 0);
    ASSERT_EQ(Release(file, fh).error, 0);
    ASSERT_EQ(Unlink(dir, "file").error, 0);
    Forget(file, LookupsHeld(fs_->bookkeeping(), file));
    ASSERT_THAT(HiddenIn(Path(name)), IsOkAndHolds(SizeIs(1)));
    absl::Time before = told(dir);
    if (name == "link") {
      NameChanges() = {NameChange::kRefused};
      EXPECT_EQ(Link(id(dir, "new"), dir, "made").error, -EIO);
    } else {
      OtherChanges() = {NameChange::kDone, NameChange::kRefused};
      EXPECT_EQ(Mkdir(dir, "made").first.error, -EIO);
    }
    EXPECT_THAT(HiddenIn(Path(name)), IsOkAndHolds(IsEmpty()));
    EXPECT_EQ(told(dir), before);
    EXPECT_THAT(modified(name), IsOkAndHolds(before));
  }

  // One that the server made, though it said no, has the last word.
  dir = id(kRootInode, "made");
  file = id(dir, "file");
  ASSERT_EQ(Unlink(dir, "file").error, 0);
  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  ASSERT_TRUE(hidden_->KeptTime(BackingIno("made")).has_value());
  hidden_->DropTimeOf(BackingIno("made"));
  hidden_->KeepTime(BackingIno("made"), dir, absl::TimeFromTimespec(kLongAgo));
  OtherChanges() = {NameChange::kDoneButFailed};
  EXPECT_EQ(Mkdir(dir, "made").first.error, -ESTALE);
  EXPECT_GT(told(dir), absl::TimeFromTimespec(kLongAgo));

  // Nothing is given back where the server refused all of it.
  dir = id(kRootInode, "untouched");
  ASSERT_NE(id(dir, "file"), 0);
  NameChanges() = {NameChange::kRefused};
  OtherChanges() = {NameChange::kRefused};
  BackingCalls calls;
  observers_->Add(&calls);
  EXPECT_EQ(Unlink(dir, "file").error, -EIO);
  observers_->Remove(&calls);
  EXPECT_THAT(calls.calls, Not(Contains("utimensat, statx")));
  EXPECT_FALSE(hidden_->KeptTime(BackingIno("untouched")).has_value());

  // A program's change after the FORGET, of names or of the time, has the last
  // word.
  dir = id(kRootInode, "changed");
  file = id(dir, "file");
  ASSERT_EQ(Unlink(dir, "file").error, 0);
  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  ASSERT_EQ(Mkdir(dir, "made").first.error, 0);
  ASSERT_OK_AND_ASSIGN(absl::Time made, modified("changed"));
  EXPECT_EQ(told(dir), made);
  file = id(dir, "new");
  ASSERT_EQ(Unlink(dir, "new").error, 0);
  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  struct fuse_setattr_in in = {};
  in.valid = FATTR_MTIME;
  in.mtime = static_cast<uint64_t>(kLongAgo.tv_sec);
  in.mtimensec = static_cast<uint32_t>(kLongAgo.tv_nsec);
  std::string body;
  AppendBytes(body, in);
  ASSERT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(dir), body).error, 0);
  EXPECT_EQ(told(dir), absl::TimeFromTimespec(kLongAgo));
  EXPECT_THAT(modified("changed"),
              IsOkAndHolds(absl::TimeFromTimespec(kLongAgo)));
}

// Where its hidden names cannot be read, the directory is not known to have
// those alone, and stays.
TEST_F(DirCacheFSTest, ADirectoryWhoseHiddenNamesCannotBeReadStays) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/open"));
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId open, Id("open", dir));
  auto [opened, fh] = Open(open, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  ASSERT_EQ(Unlink(dir, "open").error, 0);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> hidden, HiddenIn(Path("d")));
  ASSERT_THAT(hidden, SizeIs(1));

  NamesUnreadable() = UnreadableNames::kAll;
  EXPECT_EQ(Rmdir(kRootInode, "d").error, -ENOTEMPTY);
  NamesUnreadable() = UnreadableNames::kNone;
  for (size_t bytes : kShortBy) {
    ShortGetdents() = bytes;
    EXPECT_EQ(Rmdir(kRootInode, "d").error, -ENOTEMPTY);
  }
  ShortGetdents() = 0;
  OpenatFailsOf() = hidden.front();
  EXPECT_EQ(Rmdir(kRootInode, "d").error, -ENOTEMPTY);
  OpenatFailsOf() = {};
  EXPECT_THAT(HiddenIn(Path("d")), IsOkAndHolds(hidden));

  EXPECT_EQ(Rmdir(kRootInode, "d").error, 0);
  EXPECT_EQ(Release(open, fh).error, 0);
}

// Removing many files gives the time back once, when it is asked for: not after
// each hidden name that goes, as the next change of a program's has the last
// word.
TEST_F(DirCacheFSTest, TheTimesOfADirectoryAreGivenBackOnce) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (std::string_view name : {"a", "b", "c", "left"}) {
    WriteFile(Path(absl::StrCat("d/", name)));
  }
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, dir), IsOk());
  BackingCalls calls;
  observers_->Add(&calls);
  for (std::string_view name : {"a", "b", "c"}) {
    ASSERT_OK_AND_ASSIGN(InodeId file, Id(name, dir));
    ASSERT_EQ(Unlink(dir, name).error, 0);
    Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  }
  EXPECT_EQ(absl::c_count(calls.calls, "utimensat, statx"), 0);
  Getattr(dir);
  Getattr(dir);
  EXPECT_EQ(absl::c_count(calls.calls, "utimensat, statx"), 1);
  observers_->Remove(&calls);
}

// There a file is opened by the name that the cache has, so that what is open
// is known to the backing by it; and by its handle if the name does not lead to
// it. Either way the program reads its own file.
TEST_F(DirCacheFSTest, AFileIsOpenedByNameWhereARemovalRenamesIt) {
  for (std::string_view dir : {"d", "gone", "spare"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  absl::flat_hash_map<std::string, InodeId> ids;
  std::vector<std::string> names = {"top",       "d/below",     "d/replaced",
                                    "d/missing", "gone/parent", "d/forgotten"};
  for (const std::string &name : names) {
    WriteFile(Path(name), name);
    // Its other name, which the cache does not have: nobody lists `spare`.
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(absl::StrCat("spare/", ids.size())), 0),
                IsOk());
    ids[name] = 0;
  }
  Start();
  for (const std::string &name : names) {
    size_t slash = name.find('/');
    InodeId dir = kRootInode;
    if (slash != std::string::npos) {
      ASSERT_OK_AND_ASSIGN(dir, Id(name.substr(0, slash)));
    }
    ASSERT_OK_AND_ASSIGN(ids[name], Id(name.substr(slash + 1), dir));
  }
  WriteFile(Path("d/other"), "other");
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("d/other"), DirFd::Cwd(),
                               Path("d/replaced"), 0),
              IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/missing"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone/parent"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(ctx_.db.Exec("DELETE FROM dentries WHERE name = "
                           "CAST('forgotten' AS BLOB)"),
              IsOk());

  // The file that `name`'s open serves, and whether by its name.
  auto opened = [&](const std::string &name) -> std::pair<std::string, bool> {
    BackingCalls calls;
    observers_->Add(&calls);
    auto [open, fh] = Open(ids[name], O_RDONLY);
    observers_->Remove(&calls);
    EXPECT_EQ(open.error, 0) << name;
    struct fuse_read_in in = {};
    in.fh = fh;
    in.size = PATH_MAX;
    std::string body;
    AppendBytes(body, in);
    std::string read(
        Send(FUSE_READ, static_cast<uint64_t>(ids[name]), body).payload);
    EXPECT_EQ(Release(ids[name], fh).error, 0);
    return {read, absl::c_linear_search(calls.calls, "ReopenFd")};
  };
  EXPECT_THAT(opened("top"), testing::Pair("top", false)) << "on a disk";
  HideRemovedFiles();
  for (const std::string &name : names) {
    EXPECT_THAT(opened(name),
                testing::Pair(name, name == "top" || name == "d/below"))
        << name;
  }

  // Nor does it matter why the name cannot be asked.
  RootOpenFailure() = EIO;
  EXPECT_THAT(opened("top"), testing::Pair("top", false));
  RootOpenFailure() = 0;
  NameToHandleFailure() = EIO;
  EXPECT_THAT(opened("top"), testing::Pair("top", false));
  ASSERT_THAT(ctx_.db.Exec("UPDATE inodes SET uid = -1 WHERE id IN (SELECT "
                           "inode FROM dentries WHERE name = CAST('d' AS "
                           "BLOB))"),
              IsOk());
  EXPECT_THAT(opened("d/below"), testing::Pair("d/below", false));
  ASSERT_THAT(ctx_.db.Exec("ALTER TABLE dentries RENAME TO taken"), IsOk());
  EXPECT_THAT(opened("top"), testing::Pair("top", false));
  ASSERT_THAT(ctx_.db.Exec("ALTER TABLE taken RENAME TO dentries"), IsOk());
}

// Between a program's LOOKUP there and its OPEN another takes the name away. A
// file that has a name still, if a hidden one, is opened by that. One that has
// none is stale: the kernel then looks the name up again, once
// (fs/namei.c:do_filp_open, Linux v6.18), and finds what is there now, as if
// the other had come first.
TEST_F(DirCacheFSTest, AnOpenAfterItsNameWentIsByAnotherNameOrStale) {
  std::vector<std::string> names = {"unlinked", "replaced", "renamed",
                                    "linked"};
  for (const std::string &name : names) WriteFile(Path(name), name);
  WriteFile(Path("new"), "new");
  Start();
  HideRemovedFiles();
  absl::flat_hash_map<std::string, InodeId> ids;
  for (const std::string &name : names) {
    ids[name] = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
  }
  ASSERT_EQ(Link(ids["linked"], kRootInode, "second").error, 0);
  ASSERT_EQ(Unlink(kRootInode, "unlinked").error, 0);
  ASSERT_EQ(Unlink(kRootInode, "linked").error, 0);
  // Its hidden name is refused.
  NameChanges() = {NameChange::kRefused};
  ASSERT_EQ(Rename(kRootInode, "new", kRootInode, "replaced").error, 0);
  ASSERT_EQ(Rename(kRootInode, "renamed", kRootInode, "elsewhere").error, 0);

  for (std::string_view name : {"renamed", "linked"}) {
    BackingCalls calls;
    observers_->Add(&calls);
    auto [opened, fh] = Open(ids[name], O_RDONLY);
    observers_->Remove(&calls);
    EXPECT_EQ(opened.error, 0) << name;
    EXPECT_THAT(calls.calls, Contains("ReopenFd")) << name;
    EXPECT_EQ(Release(ids[name], fh).error, 0);
  }
  EXPECT_EQ(Open(ids["unlinked"], O_RDONLY).first.error, 0);
  EXPECT_EQ(Open(ids["replaced"], O_RDONLY).first.error, -ESTALE);
  EXPECT_EQ(Lookup(kRootInode, "unlinked").second.nodeid, 0u);
  InodeId there =
      static_cast<InodeId>(Lookup(kRootInode, "replaced").second.nodeid);
  EXPECT_NE(there, ids["replaced"]);
  EXPECT_EQ(Open(there, O_RDONLY).first.error, 0);
}

// A listing may read a file by its own name before it finds a hidden one that
// this run did not know: what it read counts that link. (Of eight files one is
// listed so, whatever the order.)
TEST_F(DirCacheFSTest, AListingRecordsNoCountFromBeforeItFoundAHiddenName) {
  constexpr HiddenNameKey kKey = {};
  constexpr int kFiles = 8;
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       BackingOpenat(DirFd::Cwd(), source_, O_RDONLY));
  std::vector<std::string> names;
  for (int i = 0; i < kFiles; ++i) {
    std::string name = absl::StrCat("f", i);
    WriteFile(Path(name));
    HiddenNameFile of;
    of.ino = BackingIno(name);
    ASSERT_OK_AND_ASSIGN(of.handle, FileHandle::FromDirEntry(root, name));
    ASSERT_OK_AND_ASSIGN(of.directory, FileHandle::FromFd(root));
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(MakeHiddenName(kKey, of, /*random=*/1)), 0),
                IsOk());
    names.push_back(std::move(name));
  }
  Start();
  HideRemovedFiles();
  EXPECT_THAT(List(kRootInode, /*plus=*/true), IsOk());
  for (const std::string &name : names) {
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(name));
    EXPECT_EQ(Getattr(id).second.nlink, 1u) << name;
  }
}

// What a program is told of the names that dcfs gave removed files there:
// nothing, neither of the name nor of the link. One that is no more than like
// them, as a copy's in another directory is, is a file's as any other.
TEST_F(DirCacheFSTest, NoProgramIsToldOfAHiddenName) {
  constexpr HiddenNameKey kKey = {};
  struct Hidden {
    std::string name;
    uint64_t ino = 0;
  };
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  // The hidden name of `file` in the root.
  auto hidden = [&](std::string_view file) -> absl::StatusOr<Hidden> {
    HiddenNameFile of;
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(DirFd::Cwd(), Path(file), 0, STATX_INO));
    of.ino = stx.stx_ino;
    ASSIGN_OR_RETURN(FileDescriptor root,
                     BackingOpenat(DirFd::Cwd(), source_, O_RDONLY));
    ASSIGN_OR_RETURN(of.handle, FileHandle::FromDirEntry(root, file));
    ASSIGN_OR_RETURN(of.directory, FileHandle::FromFd(root));
    return Hidden{.name = MakeHiddenName(kKey, of, /*random=*/1),
                  .ino = of.ino};
  };
  auto link = [&](std::string_view from, const std::string &to) {
    return BackingLinkat(DirFd::Cwd(), Path(from), DirFd::Cwd(), Path(to), 0);
  };
  WriteFile(Path("kept"));
  WriteFile(Path("gone"));
  ASSERT_OK_AND_ASSIGN(Hidden kept, hidden("kept"));
  ASSERT_OK_AND_ASSIGN(Hidden gone, hidden("gone"));
  std::string copy = absl::StrCat("d/", kept.name);
  ASSERT_THAT(link("kept", kept.name), IsOk());
  ASSERT_THAT(link("kept", copy), IsOk());
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("gone"), DirFd::Cwd(),
                               Path(gone.name), 0),
              IsOk());
  Start();
  HideRemovedFiles();
  hidden_->Add(kept.ino, {.directory = kRootInode, .name = kept.name});

  EXPECT_THAT(List(kRootInode, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "d", "kept")));
  // The run knows now of the one that an earlier run had left.
  EXPECT_EQ(hidden_->LinksOf(gone.ino), 1u);
  for (const std::string &name : {kept.name, gone.name}) {
    ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector{name}), IsOk());
    EXPECT_EQ(Lookup(kRootInode, name).second.nodeid, 0u) << name;
  }
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  EXPECT_THAT(List(d, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", kept.name)));

  // "kept" and its copy, by the listing's read, by a later one, and by that of
  // a file that is open for writing.
  ASSERT_OK_AND_ASSIGN(InodeId id, Id("kept"));
  EXPECT_EQ(Getattr(id).second.nlink, 2u);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
  EXPECT_EQ(Getattr(id).second.nlink, 2u);
  auto [opened, fh] = Open(id, O_WRONLY);
  ASSERT_EQ(opened.error, 0);
  EXPECT_EQ(Getattr(id).second.nlink, 2u);
  EXPECT_EQ(Release(id, fh).error, 0);
  EXPECT_THAT(BackingNlink(ctx_, request_, id), IsOkAndHolds(testing::Eq(2u)));
}

// A file that a program has open there is replaced, and the server refuses it a
// hidden name: the backing keeps it under another until the close, so its row
// is left, with that link. Once it is gone the kernel's handle of it says so,
// as natively.
TEST_F(DirCacheFSTest, AFileRenamedForItsOpenIsStaleOnceItIsGone) {
  WriteFile(Path("f"));
  WriteFile(Path("new"));
  Start();
  HideRemovedFiles();
  InodeId f = static_cast<InodeId>(Lookup(kRootInode, "f").second.nodeid);
  auto [opened, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(),
                            Path(".nfs000000000000000c00000001"), 0),
              IsOk());
  NameChanges() = {NameChange::kRefused, NameChange::kRefused};
  ASSERT_EQ(Rename(kRootInode, "new", kRootInode, "f").error, 0);
  EXPECT_EQ(Getattr(f).second.nlink, 1u);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(".nfs000000000000000c00000001"), 0),
      IsOk());
  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
}

// A written file is held until its FORGET there as elsewhere, but not over the
// removal of a name of it: then dcfs lets go, before the syscall, whatever that
// answers. A file that lives on reads right without a descriptor, and is to be
// read again after its FORGET.
TEST_F(DirCacheFSTest, AWrittenFileIsLetGoOfBeforeItsRemovalWouldRenameIt) {
  struct HeldAtTheSyscall : ProtocolEvents {
    explicit HeldAtTheSyscall(const DirCacheFS &served) : fs(served) {}
    void MutationSyscallStarting(Context & /*ctx*/) override {
      held = fs.bookkeeping().HeldFdCount();
    }
    const DirCacheFS &fs;
    size_t held = 0;
  };
  constexpr std::string_view kNames[] = {"gone", "one_of_two", "refused",
                                         "stays", "source"};
  constexpr uid_t kStranger = 1000;
  for (std::string_view name : kNames) WriteFile(Path(name));
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("one_of_two"), DirFd::Cwd(),
                            Path("other"), 0),
              IsOk());
  Start();
  HideRemovedFiles();
  absl::flat_hash_map<std::string_view, InodeId> ids;
  for (std::string_view name : kNames) {
    ids[name] = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
    auto [opened, fh] = Open(ids[name], O_WRONLY);
    ASSERT_EQ(opened.error, 0);
    ASSERT_EQ(Release(ids[name], fh).error, 0);
  }
  auto held = [&] { return fs_->bookkeeping().HeldFdCount(); };
  auto known = [&](std::string_view name) {
    InodeId id = ids[name];
    ForgetHeld(id);
    absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
    EXPECT_THAT(row, IsOk()) << name;
    return row.ok() && row->valid;
  };
  ASSERT_EQ(held(), 5u);
  HeldAtTheSyscall at_syscall(*fs_);
  observers_->Add(&at_syscall);
  EXPECT_EQ(Unlink(kRootInode, "gone").error, 0);
  EXPECT_EQ(at_syscall.held, 4u);
  EXPECT_EQ(held(), 4u);
  EXPECT_EQ(Unlink(kRootInode, "one_of_two").error, 0);
  EXPECT_EQ(Getattr(ids["one_of_two"]).second.nlink, 1u);
  EXPECT_FALSE(known("one_of_two"));
  EXPECT_EQ(Send(FUSE_UNLINK, static_cast<uint64_t>(kRootInode),
                 std::string("refused\0", sizeof("refused")), kStranger)
                .error,
            -EACCES);
  EXPECT_EQ(Getattr(ids["refused"]).first.error, 0);
  EXPECT_FALSE(known("refused"));
  EXPECT_EQ(held(), 2u);
  EXPECT_EQ(Rename(kRootInode, "source", kRootInode, "stays").error, 0);
  observers_->Remove(&at_syscall);
  EXPECT_EQ(at_syscall.held, 1u);
  EXPECT_EQ(held(), 1u);
  EXPECT_TRUE(known("source"));
  EXPECT_EQ(held(), 0u);
}

// Nor is one held again before its FORGET, whether or not a program has it open
// as its name goes: the kernel may map a file after its last close, with no
// request, and what it has of the file may be on the name that the removal gave
// it, and so may the next descriptor.
TEST_F(DirCacheFSTest, AFileThatLostANameIsNotHeldUntilItsForget) {
  constexpr std::string_view kNames[] = {"written", "open", "read", "unopened"};
  auto other = [](std::string_view name) { return absl::StrCat(name, "2"); };
  for (std::string_view name : kNames) {
    WriteFile(Path(name));
    ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                              Path(other(name)), 0),
                IsOk());
  }
  Start();
  HideRemovedFiles();
  auto held = [&] { return fs_->bookkeeping().HeldFdCount(); };
  auto write = [&](InodeId id) {
    auto [opened, fh] = Open(id, O_WRONLY);
    EXPECT_EQ(opened.error, 0);
    EXPECT_EQ(Release(id, fh).error, 0);
  };
  std::vector<std::pair<InodeId, uint64_t>> forgets;
  for (std::string_view name : kNames) {
    SCOPED_TRACE(name);
    InodeId id = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
    if (name == "written") {
      write(id);
      EXPECT_EQ(held(), 1u);
    }
    std::optional<uint64_t> fh;
    if (name == "open" || name == "read") {
      auto [opened, handle] = Open(id, name == "open" ? O_WRONLY : O_RDONLY);
      ASSERT_EQ(opened.error, 0);
      fh = handle;
    }
    EXPECT_EQ(Unlink(kRootInode, name).error, 0);
    if (fh.has_value()) EXPECT_EQ(Release(id, *fh).error, 0);
    EXPECT_EQ(held(), 0u);
    write(id);
    EXPECT_EQ(held(), 0u);
    uint64_t counted = LookupsHeld(fs_->bookkeeping(), id);
    ASSERT_GT(counted, 0u);
    forgets.emplace_back(id, counted);
  }
  // One alone, the others in a batch: then each may be held again.
  Forget(forgets.back().first, forgets.back().second);
  forgets.pop_back();
  BatchForget(forgets);
  size_t expected = 0;
  for (std::string_view name : kNames) {
    SCOPED_TRACE(name);
    write(static_cast<InodeId>(Lookup(kRootInode, other(name)).second.nodeid));
    EXPECT_EQ(held(), ++expected);
  }
}

// Where a held file is removed as any other it keeps its descriptor: one of two
// names going changes nothing of what the kernel may map, and its FORGET then
// asks no disk.
TEST_F(DirCacheFSTest, AFileThatLostANameStaysHeldElsewhere) {
  WriteFile(Path("a"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("a"), DirFd::Cwd(), Path("b"), 0),
      IsOk());
  Start();
  InodeId file = static_cast<InodeId>(Lookup(kRootInode, "a").second.nodeid);
  auto write = [&] {
    auto [opened, fh] = Open(file, O_WRONLY);
    ASSERT_EQ(opened.error, 0);
    ASSERT_EQ(Release(file, fh).error, 0);
    EXPECT_EQ(fs_->bookkeeping().HeldFdCount(), 1u);
  };
  write();
  EXPECT_EQ(Unlink(kRootInode, "a").error, 0);
  EXPECT_EQ(fs_->bookkeeping().HeldFdCount(), 1u);
  write();
  ForgetHeld(file);
  EXPECT_THAT(GetAttr(ctx_, file),
              IsOkAndHolds(testing::Field(&CachedAttr::valid, true)));
}

// Nor does one whose directory of the client's name is a boundary.
TEST_F(DirCacheFSTest, AListingThatRefusesTheClientsNameEndsNoSuspicion) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/.nfs01"), 0755), IsOk());
  Start();
  FakeSubvolume("d/.nfs01");
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  hidden_->Suspect(AnswerMark(ctx_.answers, d), d, {});
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  EXPECT_EQ(Cached(d, ".nfs01").first, LookupResult::Kind::kRefused);
  EXPECT_TRUE(hidden_->IsSuspect(d));
}

// A listing that may have the client's names asks the server first. Where that
// fails, so does the listing: the names may be old ones.
TEST_F(DirCacheFSTest, AListingThatCannotAskTheServerFails) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  auto statxs_before_the_names = [&] {
    BackingCalls calls;
    observers_->Add(&calls);
    EXPECT_THAT(ListAndProbe(ctx_, d), IsOk());
    observers_->Remove(&calls);
    EXPECT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
    return std::count(calls.calls.begin(),
                      absl::c_find(calls.calls, "getdents64"), "statx");
  };
  ptrdiff_t unasked = statxs_before_the_names();
  hidden_->Suspect(AnswerMark(ctx_.answers, d), d, {});
  ptrdiff_t asked = statxs_before_the_names();
  ASSERT_EQ(asked, unasked + 1);

  hidden_->Suspect(AnswerMark(ctx_.answers, d), d, {});
  AtBackingCall refused("statx", [&](int count) {
    if (count == asked) StatxFailure() = EIO;
  });
  observers_->Add(&refused);
  EXPECT_EQ(ErrnoOf(PopulateDirectory(ctx_, request_, d).status()), EIO);
  observers_->Remove(&refused);
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_TRUE(hidden_->IsSuspect(d));
}

// Nor does one that met the client's name, though it probes none. If the client
// removes it before anything has found it, as a start may see
// (FindNamesOfClient), the directory is not suspect for ever: the next listing
// asks for the name, and then for all of them. No proof, and none tried: it
// takes the kernel's listing of the name.
TEST_F(DirCacheFSTest, AListingThatMeetsTheClientsNameEndsNoSuspicion) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/.nfs01"));
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  hidden_->Suspect(AnswerMark(ctx_.answers, d), d, {});
  EXPECT_THAT(PopulateDirectory(ctx_, request_, d),
              IsOkAndHolds(testing::Field(&Populated::waits, false)));
  EXPECT_EQ(Cached(d, ".nfs01").first, LookupResult::Kind::kUnknown);
  EXPECT_TRUE(hidden_->IsSuspect(d));

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/.nfs01"), 0), IsOk());
  EXPECT_THAT(List(d, /*plus=*/false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
  EXPECT_FALSE(hidden_->IsSuspect(d));
}

// An open on NFS that asks for the names that the cache lost finds the file's,
// wherever a signal comes: a file that is opened by none is lost to the program
// if it is removed.
TEST_F(DirCacheFSTest, AnInterruptedOpenFindsTheLostNameAllTheSame) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  std::vector<std::string> names;
  for (size_t i = 0; i < 2 * kProbesOfOneRequest; ++i) {
    names.push_back(absl::StrCat("f", i));
    WriteFile(Path(absl::StrCat("d/", names.back())));
  }
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // The file's name is asked for last.
  ASSERT_THAT(MarkUnknown(ctx_, d, names), IsOk());
  InodeId file = static_cast<InodeId>(Lookup(d, names.back()).second.nodeid);
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  do {
    SCOPED_TRACE(++interrupts.at);
    interrupts.checkpoints = 0;
    ASSERT_THAT(MarkUnknown(ctx_, d, names), IsOk());
    ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
    auto [opened, fh] = Open(file, O_RDONLY);
    EXPECT_EQ(opened.error, 0);
    EXPECT_THAT(PresentName(ctx_, file), IsOkAndHolds(Ne(std::nullopt)));
    EXPECT_EQ(Release(file, fh).error, 0);
  } while (interrupts.checkpoints >= interrupts.at);

  // But for a program that the signal ends the open fails, wherever that comes,
  // and records nothing that it did not read. The program may live on after all
  // (its tracer drops the signal): asked again, the open finds the name.
  interrupts.deadly = true;
  interrupts.at = 1;
  while (true) {
    SCOPED_TRACE(interrupts.at);
    interrupts.checkpoints = 0;
    ASSERT_THAT(MarkUnknown(ctx_, d, names), IsOk());
    ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
    auto [opened, fh] = Open(file, O_RDONLY);
    if (interrupts.checkpoints < interrupts.at) {
      EXPECT_EQ(opened.error, 0);
      EXPECT_EQ(Release(file, fh).error, 0);
      break;
    }
    ++interrupts.at;
    EXPECT_EQ(opened.error, -EINTR);
    EXPECT_THAT(PresentName(ctx_, file),
                IsOkAndHolds(::testing::Eq(std::nullopt)));
    // Nor in a listing that says it is complete: a name that it left out would
    // count as absent.
    for (const std::string &name : names) {
      EXPECT_NE(Cached(d, name).first, LookupResult::Kind::kNegative) << name;
    }
    ctx_.interrupts = &NoInterrupts();
    auto [again, again_fh] = Open(file, O_RDONLY);
    EXPECT_EQ(again.error, 0);
    EXPECT_THAT(PresentName(ctx_, file), IsOkAndHolds(Ne(std::nullopt)));
    EXPECT_EQ(Release(file, again_fh).error, 0);
    ctx_.interrupts = &interrupts;
  }
  EXPECT_GT(interrupts.at, static_cast<int>(names.size()));
  ctx_.interrupts = &NoInterrupts();
}

// The server's answer whether a program may open a file is needed, interrupted
// or not.
TEST_F(DirCacheFSTest, TheServersCheckIsMadeThoughInterrupted) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), 0600, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ctx_.filesystem.checks_the_requester = true;
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  struct fuse_open_in in = {};
  std::string body;
  AppendBytes(body, in);
  constexpr uid_t kStranger = 4000;
  EXPECT_EQ(
      Send(FUSE_OPEN, static_cast<uint64_t>(f), body, kStranger, kStranger)
          .error,
      -EACCES);
  ctx_.interrupts = &NoInterrupts();
}

// A step that makes files suspect or late, or ends that.
struct SuspicionChange {
  enum class Step {
    // A removal for which the client keeps the file by a name of its own.
    kRemoval,
    // A lookup finds such a name.
    kNameFound,
    // A listing finds none any more.
    kListingWithNone,
    // The directory of such a name is removed.
    kDirectoryRemoved,
    // A lookup finds what a killed run's last request may still change.
    kLateObjectFound,
    // A link of a file where that request may take it away.
    kLinkToLateDirectory,
  };
  std::string name;
  Step step;
};

class SuspicionChangeTest
    : public DirCacheFSTest,
      public testing::WithParamInterface<SuspicionChange> {
 protected:
  using Step = SuspicionChange::Step;

  // What the commits of the step find: whether the file was suspect by then,
  // and whether an answer begun before the step is refused.
  struct Commits {
    const Context *absl_nonnull ctx;
    InodeId file;
    uint64_t before;
    std::vector<std::pair<bool, bool>> suspect_and_refused;
  };

  static bool Ends() {
    return GetParam().step == Step::kListingWithNone ||
           GetParam().step == Step::kDirectoryRemoved;
  }

  void Note(InodeId id, bool changed, bool told) {
    ASSERT_OK_AND_ASSIGN(AttrAndHandle row, GetAttrAndHandle(ctx_, id));
    LateObject late[] = {{.object = row.handle,
                          .ino = row.attr.backing_ino,
                          .changed = changed}};
    ASSERT_THAT(hidden_->AddLate(db_, late), IsOk());
    if (!told) return;
    hidden_->NoteHandle(AnswerMark(ctx_.answers, id), id, row.handle);
  }

  // "d" and the file are suspect.
  void SuspectBoth() {
    InodeId files[] = {file_};
    hidden_->Suspect(AnswerMark(ctx_.answers, {{d_, file_}}), d_, files);
  }

  void SetUpFor(Step step) {
    switch (step) {
      case Step::kRemoval:
        ClientMade(1);
        return;
      case Step::kNameFound:
        ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("e/other"), DirFd::Cwd(),
                                  Path("d/.nfs01"), 0),
                    IsOk());
        ASSERT_THAT(MarkUnknown(ctx_, d_, std::vector<std::string>{".nfs01"}),
                    IsOk());
        hidden_->Suspect(AnswerMark(ctx_.answers, d_), d_, {});
        return;
      case Step::kListingWithNone:
        SuspectBoth();
        ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
        return;
      case Step::kDirectoryRemoved:
        ASSERT_EQ(Unlink(d_, "file").error, 0);
        SuspectBoth();
        return;
      case Step::kLateObjectFound:
        ASSERT_NO_FATAL_FAILURE(Note(file_, /*changed=*/true, /*told=*/false));
        ASSERT_THAT(ForgetName(ctx_, e_, "other"), IsOk());
        return;
      case Step::kLinkToLateDirectory:
        Note(d_, /*changed=*/true, /*told=*/true);
        return;
    }
  }

  void Do(Step step) {
    switch (step) {
      case Step::kRemoval:
        EXPECT_EQ(Unlink(d_, "file").error, 0);
        return;
      case Step::kNameFound:
        EXPECT_EQ(Lookup(d_, ".nfs01").second.nodeid,
                  static_cast<uint64_t>(file_));
        return;
      case Step::kListingWithNone:
        EXPECT_THAT(List(d_, /*plus=*/false), IsOk());
        return;
      case Step::kDirectoryRemoved:
        EXPECT_EQ(
            Send(FUSE_RMDIR, static_cast<uint64_t>(kRootInode), NameBody("d"))
                .error,
            0);
        return;
      case Step::kLateObjectFound:
        EXPECT_EQ(Lookup(e_, "other").second.nodeid,
                  static_cast<uint64_t>(file_));
        return;
      case Step::kLinkToLateDirectory:
        EXPECT_EQ(Link(file_, d_, "link").error, 0);
        return;
    }
  }

  InodeId d_ = 0;
  InodeId e_ = 0;
  InodeId file_ = 0;
};

// An answer from the cache asks whether a file was marked, or has moved, since
// it was built. So one begun before a file was suspect is refused from the
// first commit on that finds the file so, and one begun while it was, by the
// last that does. Nor is what was read while it was recorded later: its links
// may have had the client's name among them.
// No proof, and none was tried: what is looked at is where a real database
// commits. formal/cached_answer.tla has the rule itself.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SuspicionChangeTest, RefusesAnAnswerFromBefore) {
  for (std::string_view dir : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  WriteFile(Path("d/file"), "text");
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path("d/file"), DirFd::Cwd(),
                            Path("e/other"), 0),
              IsOk());
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(d_, Id("d"));
  ASSERT_OK_AND_ASSIGN(e_, Id("e"));
  ASSERT_OK_AND_ASSIGN(file_, Id("other", e_));
  ASSERT_THAT(List(d_, /*plus=*/false), IsOk());
  ASSERT_NO_FATAL_FAILURE(SetUpFor(GetParam().step));
  ASSERT_EQ(hidden_->IsSuspect(file_), Ends());

  Commits commits{.ctx = &ctx_,
                  .file = file_,
                  .before = ctx_.answers.seq,
                  .suspect_and_refused = {}};
  CacheFill fill = BeginFill(ctx_);
  sqlite3_commit_hook(
      db_.Get(),
      [](void *absl_nonnull at) {
        auto &seen = *static_cast<Commits *>(at);
        seen.suspect_and_refused.emplace_back(
            IsSuspect(*seen.ctx, seen.file),
            !seen.ctx->answers.UnchangedSince(seen.file, seen.before));
        return 0;
      },
      &commits);
  Do(GetParam().step);
  sqlite3_commit_hook(db_.Get(), nullptr, nullptr);

  EXPECT_EQ(hidden_->IsSuspect(file_), !Ends());
  EXPECT_TRUE(ctx_.answers.inflight.empty());
  EXPECT_FALSE(ctx_.answers.UnchangedSince(file_, commits.before));
  if (Ends()) {
    EXPECT_FALSE(CanFill(ctx_, fill, file_));
    EXPECT_FALSE(CanFill(ctx_, fill, d_));
  }
  // No commit goes with what the end of a directory ends.
  if (GetParam().step == Step::kDirectoryRemoved) return;
  std::pair<bool, bool> wanted = {true, true};
  if (Ends()) absl::c_reverse(commits.suspect_and_refused);
  auto found = absl::c_find_if(commits.suspect_and_refused,
                               [](const auto &each) { return each.first; });
  ASSERT_NE(found, commits.suspect_and_refused.end());
  EXPECT_EQ(*found, wanted);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SuspicionChangeTest,
    testing::Values(
        SuspicionChange{.name = "ARemoval",
                        .step = SuspicionChange::Step::kRemoval},
        SuspicionChange{.name = "AClientsNameFound",
                        .step = SuspicionChange::Step::kNameFound},
        SuspicionChange{.name = "AListingWithNone",
                        .step = SuspicionChange::Step::kListingWithNone},
        SuspicionChange{.name = "ItsDirectoryRemoved",
                        .step = SuspicionChange::Step::kDirectoryRemoved},
        SuspicionChange{.name = "ALateObjectFound",
                        .step = SuspicionChange::Step::kLateObjectFound},
        SuspicionChange{.name = "ALinkToALateDirectory",
                        .step = SuspicionChange::Step::kLinkToLateDirectory}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
