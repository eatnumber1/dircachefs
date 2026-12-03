// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The logic of lane_acceptance (lane_acceptance.h) in a QEMU guest, with a fake
// Runner: the digest and the staleness decision, the record line, the refusal
// as root, the confinement of the scratch, and the aggregation of the checks
// (a failing check makes the result fail). The host check itself, with the
// real launcher, is run by hand
// (docs/plan/notes/lane-acceptance-2026-10-28.md).

#include "tools/agents/lane_acceptance.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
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
#include "tools/agents/testonly/lane_sandbox_guest.h"

namespace dcfs::lane_acceptance {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kCommit = "0123456789abcdef0123456789abcdef01234567";
constexpr uid_t kOtherUser = 4711;
constexpr mode_t kDirectoryMode = 0755;
constexpr mode_t kDataMode = 0644;
constexpr mode_t kStickyWorldWritable = 01777;
constexpr mode_t kWorldWritable = 0777;
// A path of about this many bytes fits in PATH_MAX (4096, with its NUL) and
// leaves no room for a name of kNameMax bytes below it; it is made of
// directories of kSegmentSize bytes.
constexpr size_t kLongPath = 3900;
constexpr size_t kSegmentSize = 100;
constexpr size_t kNameMax = 255;
// More names than the 32 KiB buffer of one getdents64 call holds: a dirent for
// a name of 6 to 9 characters is 32 bytes (linux_dirent64, getdents(2): 19
// bytes of header, the name and its NUL, rounded up to 8), so 1024 fill it.
constexpr int kManyNames = 1100;
constexpr size_t kHexDigits = 64;  // a sha256
// What the exit check's payloads give: exit 7, SIGKILL (128 + 9), and an exit
// status that is neither.
constexpr int kPayloadExit = 7;
constexpr int kKilledStatus = 137;
constexpr int kCommandNotFound = 127;
// The owner of a file of the host that is root's, as the sandbox reads it
// (the overflow ids, 65534: user_namespaces(7)).
constexpr std::string_view kOverflowIds = "65534:65534\n";

absl::Status WriteFile(const std::string &path, std::string_view contents) {
  return testonly::WriteFile(path, contents, kDataMode);
}

class AcceptanceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ =
        absl::StrCat(::testing::TempDir(), "/acceptance.", syscalls::getpid());
    testonly::RemoveAll(dir_);
    ASSERT_THAT(syscalls::mkdir(dir_, kDirectoryMode), IsOk());
  }
  void TearDown() override { testonly::RemoveAll(dir_); }

  std::string Make(std::string_view name, mode_t mode = kDirectoryMode) {
    std::string path = absl::StrCat(dir_, "/", name);
    EXPECT_THAT(syscalls::mkdir(path, mode), IsOk());
    return path;
  }

  std::string dir_;
};

// --- Refusing root
// ------------------------------------------------------------

TEST(Rules, RefusesRoot) {
  EXPECT_THAT(
      CheckInvokingUser(0),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("root")));
  EXPECT_THAT(CheckInvokingUser(1000), IsOk());
}

// --- The scratch is the check's own
// ----------------------------------------------

TEST_F(AcceptanceTest, ScratchIsNewAndPrivate) {
  ASSERT_OK_AND_ASSIGN(std::string scratch,
                       MakeScratch(dir_, syscalls::getuid(), {}));
  EXPECT_THAT(scratch, StartsWith(dir_ + "/dcfs-lane-acceptance."));
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(scratch));
  EXPECT_TRUE(S_ISDIR(st.st_mode));
  EXPECT_EQ(st.st_mode & 07777, 0700u);
  ASSERT_OK_AND_ASSIGN(std::string again,
                       MakeScratch(dir_, syscalls::getuid(), {}));
  EXPECT_NE(scratch, again);
}

TEST_F(AcceptanceTest, ScratchRefusesAParentTheUserDoesNotOwn) {
  // The test is root: a directory it owns is not kOtherUser's.
  EXPECT_THAT(
      MakeScratch(dir_, kOtherUser, {}),
      StatusIs(absl::StatusCode::kPermissionDenied, HasSubstr("owned")));
}

TEST_F(AcceptanceTest, ScratchAcceptsAStickyParentLikeTmp) {
  std::string sticky = Make("sticky", kStickyWorldWritable);
  ASSERT_THAT(syscalls::chmod(sticky, kStickyWorldWritable), IsOk());
  EXPECT_THAT(MakeScratch(sticky, kOtherUser, {}), IsOk());
}

TEST_F(AcceptanceTest, ScratchRefusesAWorldWritableParentWithoutTheStickyBit) {
  std::string open_dir = Make("open", kWorldWritable);
  ASSERT_THAT(syscalls::chmod(open_dir, kWorldWritable), IsOk());
  EXPECT_THAT(MakeScratch(open_dir, kOtherUser, {}),
              StatusIs(absl::StatusCode::kPermissionDenied));
}

TEST_F(AcceptanceTest, ScratchRefusesWhatIsNotAnAbsoluteDirectory) {
  EXPECT_THAT(
      MakeScratch("relative/path", 0, {}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("absolute")));
  EXPECT_THAT(MakeScratch(dir_ + "/missing", 0, {}),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(WriteFile(dir_ + "/file", "x"), IsOk());
  EXPECT_THAT(
      MakeScratch(dir_ + "/file", 0, {}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("directory")));
}

TEST_F(AcceptanceTest, ScratchRefusesWhereTheParentLeadsIntoAForbiddenRoot) {
  std::string workspace = Make("workspace");
  std::string below = absl::StrCat(workspace, "/sub");
  ASSERT_THAT(syscalls::mkdir(below, 0755), IsOk());
  std::vector<std::string> forbidden = {workspace};
  EXPECT_THAT(
      MakeScratch(workspace, 0, forbidden),
      StatusIs(absl::StatusCode::kPermissionDenied, HasSubstr("forbidden")));
  EXPECT_THAT(MakeScratch(below, 0, forbidden),
              StatusIs(absl::StatusCode::kPermissionDenied));
  // A link to it is refused by where it leads.
  std::string link = absl::StrCat(dir_, "/link");
  ASSERT_THAT(syscalls::symlink(below, link), IsOk());
  EXPECT_THAT(MakeScratch(link, 0, forbidden),
              StatusIs(absl::StatusCode::kPermissionDenied));
  // A sibling that only shares the name's prefix is not below it.
  std::string sibling = Make("workspace-other");
  EXPECT_THAT(MakeScratch(sibling, 0, forbidden), IsOk());
}

TEST_F(AcceptanceTest, TheLayoutIsThreeNewDirectoriesBelowTheScratch) {
  ASSERT_OK_AND_ASSIGN(Layout layout, MakeLayout(dir_));
  EXPECT_EQ(layout.lane, dir_ + "/lane");
  EXPECT_EQ(layout.bazel_cache, dir_ + "/bazel-cache");
  // The launcher's default is the host gates' own slots, which the check must
  // not touch (docs/plan/notes/lane-acceptance-2026-10-28.md).
  EXPECT_EQ(layout.gate_slots, dir_ + "/gate-slots");
  for (const std::string &path :
       {layout.lane, layout.bazel_cache, layout.gate_slots}) {
    ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
    EXPECT_TRUE(S_ISDIR(st.st_mode)) << path;
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory(dir_));
  EXPECT_THAT(names, ElementsAre("bazel-cache", "gate-slots", "lane"));
}

TEST_F(AcceptanceTest, TheLayoutRefusesAScratchThatIsMissingOrAlreadyUsed) {
  EXPECT_THAT(MakeLayout(dir_ + "/missing"),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(MakeLayout(dir_), IsOk());
  // A second layout in the same scratch would share the first one's state.
  EXPECT_THAT(MakeLayout(dir_), StatusIs(absl::StatusCode::kAlreadyExists));
}

TEST_F(AcceptanceTest, SnapshotsSeeWhatChangedInADirectory) {
  std::string watched = Make("watched");
  ASSERT_THAT(WriteFile(watched + "/keep", "1"), IsOk());
  ASSERT_THAT(WriteFile(watched + "/change", "1"), IsOk());
  ASSERT_THAT(WriteFile(watched + "/gone", "1"), IsOk());
  ASSERT_OK_AND_ASSIGN(DirectorySnapshot before, SnapshotDirectory(watched));
  EXPECT_THAT(before,
              UnorderedElementsAre(testing::Key("keep"), testing::Key("change"),
                                   testing::Key("gone")));
  EXPECT_THAT(Changes(before, before), IsEmpty());
  ASSERT_THAT(WriteFile(watched + "/new", "1"), IsOk());
  ASSERT_THAT(syscalls::unlink(watched + "/gone"), IsOk());
  DirectorySnapshot after = before;
  after.erase("gone");
  after["new"] = 1;
  after["change"] += 1;
  EXPECT_THAT(Changes(before, after),
              ElementsAre("changed change", "removed gone", "added new"));
  EXPECT_THAT(SnapshotDirectory(dir_ + "/missing"),
              StatusIs(absl::StatusCode::kNotFound));
}

// An entry that is listed but cannot be examined: the directory's path fits in
// PATH_MAX and its entry's name makes the path to the entry longer than that
// (fstatat(2) ERRORS: ENAMETOOLONG). The entry is made through the open
// directory, whose path alone is short enough.
TEST_F(AcceptanceTest, SnapshotOfAnEntryThatCannotBeExaminedIsAnError) {
  std::string deep = dir_;
  while (deep.size() < kLongPath) {
    absl::StrAppend(&deep, "/", std::string(kSegmentSize, 'd'));
    ASSERT_THAT(syscalls::mkdir(deep, kDirectoryMode), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(deep, O_RDONLY | O_DIRECTORY));
  std::string name(kNameMax, 'n');
  ASSERT_THAT(backing::Openat(fd, name, O_WRONLY | O_CREAT, kDataMode), IsOk());
  EXPECT_THAT(ListDirectory(deep), IsOkAndHolds(ElementsAre(name)));
  EXPECT_THAT(SnapshotDirectory(deep), Not(IsOk()));
  // The path to the entry is too long for the teardown's removal, which would
  // then leave the directory behind for the next test.
  EXPECT_THAT(backing::Unlinkat(fd, name, 0), IsOk());
}

TEST_F(AcceptanceTest, ListDirectoryGivesTheSortedNamesWithoutDots) {
  std::string listed = Make("listed");
  Make("listed/b_dir");
  ASSERT_THAT(WriteFile(listed + "/c_file", "1"), IsOk());
  ASSERT_THAT(WriteFile(listed + "/a_file", "1"), IsOk());
  EXPECT_THAT(ListDirectory(listed),
              IsOkAndHolds(ElementsAre("a_file", "b_dir", "c_file")));
  EXPECT_THAT(ListDirectory(Make("empty")), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ListDirectory(dir_ + "/missing"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ListDirectory(listed + "/a_file"), Not(IsOk()));
}

TEST_F(AcceptanceTest, ListDirectoryReadsUntilTheEndOfALongListing) {
  std::string many = Make("many");
  for (int i = 0; i < kManyNames; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(many, "/name_", i), "1"), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory(many));
  EXPECT_THAT(names, SizeIs(kManyNames));
  EXPECT_THAT(names, ::testing::WhenSorted(::testing::ElementsAreArray(names)));
}

// A listing that fails after the directory was opened: getdents64 on a
// descriptor that is not a directory (ENOTDIR; getdents(2) ERRORS).
TEST_F(AcceptanceTest, ListDirectoryOfAnOpenFileIsAnError) {
  ASSERT_THAT(WriteFile(dir_ + "/file", "1"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(dir_ + "/file", O_RDONLY));
  EXPECT_THAT(ListDirectory(file), Not(IsOk()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor directory,
                       syscalls::open(dir_, O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(ListDirectory(directory), IsOkAndHolds(ElementsAre("file")));
}

// --- Inputs, digest and staleness
// ------------------------------------------------

using Inputs = std::vector<std::pair<std::string, std::string>>;

Inputs SomeInputs() {
  return {{"lane_tar", std::string(kHexDigits, 'a')},
          {"launcher", std::string(kHexDigits, 'b')},
          {"bwrap", std::string(kHexDigits, 'c')},
          {"self", std::string(kHexDigits, 'd')}};
}

TEST(Digest, IsStableAndChangesWithAnyInput) {
  std::string digest = InputDigest(SomeInputs());
  EXPECT_EQ(digest.size(), 64u);
  EXPECT_EQ(digest, InputDigest(SomeInputs()));
  for (size_t i = 0; i < SomeInputs().size(); ++i) {
    Inputs changed = SomeInputs();
    changed[i].second[0] = 'e';
    EXPECT_NE(InputDigest(changed), digest) << changed[i].first;
    Inputs renamed = SomeInputs();
    renamed[i].first += "x";
    EXPECT_NE(InputDigest(renamed), digest) << renamed[i].first;
  }
  Inputs fewer = SomeInputs();
  fewer.pop_back();
  EXPECT_NE(InputDigest(fewer), digest);
  // Not the concatenation of two values that would read the same.
  EXPECT_NE(InputDigest(Inputs{{"a", "bc"}}), InputDigest(Inputs{{"ab", "c"}}));
}

Record SomeRecord() {
  return Record{
      .commit = std::string(kCommit),
      .tree = Tree::kClean,
      .digest = InputDigest(SomeInputs()),
      .date = "2026-10-28T12:34:56Z",
      .result = Result::kPass,
      .checks = {{"shell", "pass"}, {"cgroup", "skipped"}, {"kvm", "EACCES"}}};
}

TEST(RecordLine, ParsesBackWhatWasWritten) {
  ASSERT_OK_AND_ASSIGN(std::string line, FormatRecord(SomeRecord()));
  EXPECT_THAT(line, StartsWith("lane_acceptance/2 commit="));
  EXPECT_THAT(line, HasSubstr("result=PASS"));
  EXPECT_THAT(line, HasSubstr("checks=shell:pass,cgroup:skipped,kvm:EACCES"));
  EXPECT_EQ(line.find('\n'), std::string::npos);
  ASSERT_OK_AND_ASSIGN(Record parsed, ParseRecord(line));
  Record expected = SomeRecord();
  EXPECT_EQ(parsed.commit, expected.commit);
  EXPECT_EQ(parsed.digest, expected.digest);
  EXPECT_EQ(parsed.date, expected.date);
  EXPECT_EQ(parsed.result, Result::kPass);
  EXPECT_EQ(parsed.tree, Tree::kClean);
  EXPECT_FALSE(parsed.allow_dirty);
  EXPECT_EQ(parsed.checks, expected.checks);

  expected.result = Result::kFail;
  ASSERT_OK_AND_ASSIGN(std::string failed, FormatRecord(expected));
  EXPECT_THAT(failed, HasSubstr("result=FAIL"));
  ASSERT_OK_AND_ASSIGN(Record again, ParseRecord(failed));
  EXPECT_EQ(again.result, Result::kFail);
}

TEST(RecordLine, RefusesWhatItCouldNotReadBack) {
  Record bad_commit = SomeRecord();
  bad_commit.commit = "HEAD";
  EXPECT_THAT(FormatRecord(bad_commit),
              StatusIs(absl::StatusCode::kInvalidArgument));
  Record bad_digest = SomeRecord();
  bad_digest.digest = "xyz";
  EXPECT_THAT(FormatRecord(bad_digest),
              StatusIs(absl::StatusCode::kInvalidArgument));
  Record bad_name = SomeRecord();
  bad_name.checks[0].first = "two words";
  EXPECT_THAT(FormatRecord(bad_name),
              StatusIs(absl::StatusCode::kInvalidArgument));
  Record bad_value = SomeRecord();
  bad_value.checks[0].second = "a,b";
  EXPECT_THAT(FormatRecord(bad_value),
              StatusIs(absl::StatusCode::kInvalidArgument));
  Record bad_date = SomeRecord();
  bad_date.date = "yesterday";
  EXPECT_THAT(FormatRecord(bad_date),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(RecordLine, ParseRefusesGarbage) {
  EXPECT_THAT(ParseRecord(""), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseRecord("hello"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(std::string line, FormatRecord(SomeRecord()));
  EXPECT_THAT(ParseRecord(absl::StrCat("lane_acceptance/3", line.substr(17))),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseRecord(line.substr(0, line.find(" digest="))),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(Staleness, IsDecidedByTheDigestOfTheLastRecord) {
  ASSERT_OK_AND_ASSIGN(std::string first, FormatRecord(SomeRecord()));
  Record newer = SomeRecord();
  newer.digest = std::string(kHexDigits, '7');
  ASSERT_OK_AND_ASSIGN(std::string second, FormatRecord(newer));
  std::string file =
      absl::StrCat("noise\n", first, "\n", second, "\nnot a record\n");
  std::optional<Record> last = LastRecord(file);
  if (!last.has_value()) FAIL() << "no record found in " << file;
  EXPECT_EQ(last->digest, newer.digest);
  EXPECT_FALSE(IsStale(last, newer.digest));
  EXPECT_TRUE(IsStale(last, InputDigest(SomeInputs())));
  // Nothing recorded: run it.
  EXPECT_FALSE(LastRecord("").has_value());
  EXPECT_FALSE(LastRecord("junk\nmore junk\n").has_value());
  EXPECT_TRUE(IsStale(std::nullopt, newer.digest));
}

// --- The tree the commit is read from
// ---------------------------------------------

constexpr std::string_view kAllowDirtyField = " allow_dirty=1";
constexpr std::string_view kCleanField = "tree=clean";
constexpr std::string_view kV1Line =
    "lane_acceptance/1 commit=0123456789abcdef0123456789abcdef01234567 "
    "digest=7777777777777777777777777777777777777777777777777777777777777777 "
    "date=2026-10-27T01:02:03Z result=PASS checks=shell:pass,kvm:opened";

std::string LineOf(Tree tree, bool allow_dirty, Result result) {
  Record record = SomeRecord();
  record.tree = tree;
  record.allow_dirty = allow_dirty;
  record.result = result;
  absl::StatusOr<std::string> line = FormatRecord(record);
  return line.ok() ? *line : absl::StrCat("error: ", line.status());
}

TEST(TreeRecord, ACleanTreeIsWrittenNextToTheCommit) {
  std::string line = LineOf(Tree::kClean, false, Result::kPass);
  EXPECT_THAT(line, HasSubstr(absl::StrCat("commit=", kCommit, " tree=clean ",
                                           "digest=")));
  EXPECT_THAT(line, Not(HasSubstr("allow_dirty")));
}

TEST(TreeRecord, ADirtyTreeAndTheFlagAreWrittenAndParsedBack) {
  std::string line = LineOf(Tree::kDirty, true, Result::kPass);
  EXPECT_THAT(line, HasSubstr(" tree=dirty allow_dirty=1 digest="));
  EXPECT_THAT(line, HasSubstr("result=PASS"));
  ASSERT_OK_AND_ASSIGN(Record parsed, ParseRecord(line));
  EXPECT_EQ(parsed.tree, Tree::kDirty);
  EXPECT_TRUE(parsed.allow_dirty);
  EXPECT_EQ(parsed.result, Result::kPass);

  std::string refused = LineOf(Tree::kDirty, false, Result::kFailDirty);
  EXPECT_THAT(refused, HasSubstr(" tree=dirty digest="));
  EXPECT_THAT(refused, HasSubstr("result=FAIL-DIRTY"));
  ASSERT_OK_AND_ASSIGN(Record again, ParseRecord(refused));
  EXPECT_EQ(again.tree, Tree::kDirty);
  EXPECT_FALSE(again.allow_dirty);
  EXPECT_EQ(again.result, Result::kFailDirty);
}

TEST(TreeRecord, RefusesWhatItWouldNotReadBackAsTrue) {
  // PASS on a dirty tree needs the flag; FAIL-DIRTY needs a dirty tree
  // without it; the tree must be said.
  for (const Record &bad : {Record{.commit = std::string(kCommit),
                                   .tree = Tree::kDirty,
                                   .digest = InputDigest(SomeInputs()),
                                   .date = "2026-10-28T12:34:56Z",
                                   .result = Result::kPass},
                            Record{.commit = std::string(kCommit),
                                   .tree = Tree::kClean,
                                   .digest = InputDigest(SomeInputs()),
                                   .date = "2026-10-28T12:34:56Z",
                                   .result = Result::kFailDirty},
                            Record{.commit = std::string(kCommit),
                                   .tree = Tree::kUnknown,
                                   .digest = InputDigest(SomeInputs()),
                                   .date = "2026-10-28T12:34:56Z",
                                   .result = Result::kPass}}) {
    EXPECT_THAT(FormatRecord(bad),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
  // A Record that never says its tree is not a clean one.
  Record unset = SomeRecord();
  unset.tree = Record{}.tree;
  EXPECT_EQ(unset.tree, Tree::kUnknown);
  EXPECT_THAT(FormatRecord(unset),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // A line that says what the writer would not.
  std::string line = LineOf(Tree::kDirty, true, Result::kPass);
  std::string without_flag = line;
  without_flag.erase(without_flag.find(kAllowDirtyField),
                     kAllowDirtyField.size());
  EXPECT_THAT(ParseRecord(without_flag),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string bad_tree = LineOf(Tree::kClean, false, Result::kPass);
  bad_tree.replace(bad_tree.find(kCleanField), kCleanField.size(),
                   "tree=maybe");
  EXPECT_THAT(ParseRecord(bad_tree),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(TreeRecord, TheOlderFormatStillParsesWithTheTreeUnknown) {
  ASSERT_OK_AND_ASSIGN(Record old, ParseRecord(kV1Line));
  EXPECT_EQ(old.commit, kCommit);
  EXPECT_EQ(old.tree, Tree::kUnknown);
  EXPECT_FALSE(old.allow_dirty);
  EXPECT_EQ(old.result, Result::kPass);
  EXPECT_THAT(
      old.checks,
      ElementsAre(std::pair<std::string, std::string>("shell", "pass"),
                  std::pair<std::string, std::string>("kvm", "opened")));
  // A /1 line has no tree field to carry.
  std::string with_tree(kV1Line);
  with_tree.insert(with_tree.find(" digest="), " tree=clean");
  EXPECT_THAT(ParseRecord(with_tree),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(TreeRecord, StalenessReadsBothFormatsAndDistrustsFailDirty) {
  std::string digest(kHexDigits, '7');
  // The older line is current for its digest, found among newer ones.
  std::optional<Record> old = LastRecord(std::string(kV1Line) + "\n");
  if (!old.has_value()) FAIL() << "the /1 line was not read";
  EXPECT_FALSE(IsStale(old, digest));
  EXPECT_TRUE(IsStale(old, std::string(kHexDigits, '8')));
  // A newer line is the last one.
  Record newer = SomeRecord();
  newer.digest = std::string(kHexDigits, '8');
  ASSERT_OK_AND_ASSIGN(std::string newer_line, FormatRecord(newer));
  std::optional<Record> last =
      LastRecord(absl::StrCat(kV1Line, "\n", newer_line, "\n"));
  if (!last.has_value()) FAIL() << "no record";
  EXPECT_EQ(last->digest, newer.digest);
  EXPECT_FALSE(IsStale(last, newer.digest));
  // A run refused for a dirty tree checked nothing a commit names.
  Record refused = SomeRecord();
  refused.tree = Tree::kDirty;
  refused.result = Result::kFailDirty;
  EXPECT_TRUE(IsStale(refused, refused.digest));
}

TEST(TreeDecision, ACleanTreePassesAndADirtyOneNeedsTheFlag) {
  WorkspaceState clean{.commit = std::string(kCommit), .clean = true};
  WorkspaceState dirty{.commit = std::string(kCommit), .clean = false};
  EXPECT_EQ(Decide(true, clean, false), Result::kPass);
  EXPECT_EQ(Decide(true, clean, true), Result::kPass);
  EXPECT_EQ(Decide(true, dirty, false), Result::kFailDirty);
  EXPECT_EQ(Decide(true, dirty, true), Result::kPass);
  // A failed check is FAIL on any tree.
  EXPECT_EQ(Decide(false, clean, false), Result::kFail);
  EXPECT_EQ(Decide(false, dirty, false), Result::kFail);
  EXPECT_EQ(Decide(false, dirty, true), Result::kFail);
}

// A Workspace that answers from a table, as the test says.
class FakeWorkspace : public Workspace {
 public:
  explicit FakeWorkspace(absl::StatusOr<WorkspaceState> answer)
      : answer_(std::move(answer)) {}
  absl::StatusOr<WorkspaceState> State() override { return answer_; }

 private:
  absl::StatusOr<WorkspaceState> answer_;
};

std::vector<CheckResult> AllPassing() {
  return {{.name = "shell", .outcome = Outcome::kPass},
          {.name = "kvm", .outcome = Outcome::kRecorded, .answer = "opened"}};
}

TEST(TreeRecord, ACleanTreeGivesTreeCleanAndPass) {
  FakeWorkspace workspace(
      WorkspaceState{.commit = std::string(kCommit), .clean = true});
  ASSERT_OK_AND_ASSIGN(WorkspaceState state, workspace.State());
  std::vector<CheckResult> results = AllPassing();
  Record record = MakeRecord(state, false, InputDigest(SomeInputs()),
                             "2026-10-28T12:34:56Z", results);
  EXPECT_EQ(record.tree, Tree::kClean);
  EXPECT_EQ(record.result, Result::kPass);
  ASSERT_OK_AND_ASSIGN(std::string line, FormatRecord(record));
  EXPECT_THAT(line, HasSubstr(" tree=clean "));
  EXPECT_THAT(line, HasSubstr("result=PASS"));
  EXPECT_THAT(line, HasSubstr("checks=shell:pass,kvm:opened"));
}

TEST(TreeRecord, ADirtyTreeWithoutTheFlagIsFailDirtyAndTheChecksAreListed) {
  std::vector<CheckResult> results = AllPassing();
  Record record =
      MakeRecord({.commit = std::string(kCommit), .clean = false}, false,
                 InputDigest(SomeInputs()), "2026-10-28T12:34:56Z", results);
  EXPECT_EQ(record.tree, Tree::kDirty);
  EXPECT_FALSE(record.allow_dirty);
  EXPECT_EQ(record.result, Result::kFailDirty);
  ASSERT_OK_AND_ASSIGN(std::string line, FormatRecord(record));
  EXPECT_THAT(line, HasSubstr(" tree=dirty digest="));
  EXPECT_THAT(line, HasSubstr("result=FAIL-DIRTY"));
  EXPECT_THAT(line, HasSubstr("checks=shell:pass,kvm:opened"));
}

TEST(TreeRecord, ADirtyTreeWithTheFlagPassesAndSaysSo) {
  std::vector<CheckResult> results = AllPassing();
  Record record =
      MakeRecord({.commit = std::string(kCommit), .clean = false}, true,
                 InputDigest(SomeInputs()), "2026-10-28T12:34:56Z", results);
  EXPECT_EQ(record.result, Result::kPass);
  ASSERT_OK_AND_ASSIGN(std::string line, FormatRecord(record));
  EXPECT_THAT(line, HasSubstr(" tree=dirty allow_dirty=1 digest="));
  EXPECT_THAT(line, HasSubstr("result=PASS"));
}

TEST(TreeRecord, TheFlagOnACleanTreeIsNotRecordedAsUsed) {
  std::vector<CheckResult> results = AllPassing();
  Record record =
      MakeRecord({.commit = std::string(kCommit), .clean = true}, true,
                 InputDigest(SomeInputs()), "2026-10-28T12:34:56Z", results);
  EXPECT_EQ(record.tree, Tree::kClean);
  EXPECT_FALSE(record.allow_dirty);
  EXPECT_EQ(record.result, Result::kPass);
  ASSERT_OK_AND_ASSIGN(std::string line, FormatRecord(record));
  EXPECT_THAT(line, Not(HasSubstr("allow_dirty")));
  // Nor is a record that says so written or read back.
  EXPECT_THAT(LineOf(Tree::kClean, true, Result::kPass), StartsWith("error: "));
  std::string said = LineOf(Tree::kDirty, true, Result::kPass);
  said.replace(said.find("tree=dirty"), std::string_view("tree=dirty").size(),
               "tree=clean");
  EXPECT_THAT(ParseRecord(said), StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(TreeRecord, AWorkspaceThatCannotBeReadIsAnErrorNotClean) {
  FakeWorkspace workspace(absl::FailedPreconditionError("git status failed"));
  EXPECT_THAT(workspace.State(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// --- The launcher's argv confines the writes to the scratch
// ------------------------

TEST(LauncherFlags, NameOnlyPathsOfTheScratch) {
  LauncherSpec spec = {.launcher = "/runfiles/lane_sandbox_launcher",
                       .bwrap = "/runfiles/bwrap.static",
                       .home = "/home/u",
                       .lane = "/tmp/s/lane",
                       .bazel_cache = "/tmp/s/bazel-cache",
                       .gate_slots = "/tmp/s/gate-slots"};
  std::vector<std::string> argv =
      LauncherArgv(spec, {.name = "x", .command = {"bash", "-c", "echo ok"}});
  ASSERT_FALSE(argv.empty());
  EXPECT_EQ(argv[0], spec.launcher);
  EXPECT_THAT(argv, Contains("--bwrap=/runfiles/bwrap.static"));
  EXPECT_THAT(argv, Contains("--lane=/tmp/s/lane"));
  EXPECT_THAT(argv, Contains("--bazel_cache=/tmp/s/bazel-cache"));
  EXPECT_THAT(argv, Contains("--home=/home/u"));
  // The launcher refuses a lane without a gate slots directory, and its
  // default is the host's own (the user's gates): the check names a scratch
  // one, as it does the bazel cache.
  EXPECT_THAT(argv, Contains("--gate_slots=/tmp/s/gate-slots"));
  // The default bazel cache is the user's own: never left to the default, and
  // nothing else writable is named.
  for (const std::string &arg : argv) {
    // The lane runs on the host's root: there is no image to name.
    EXPECT_THAT(arg, Not(HasSubstr("--rootfs")));
    EXPECT_THAT(arg, Not(HasSubstr("--credential_files")));
    EXPECT_THAT(arg, Not(HasSubstr("--devices")));
    EXPECT_THAT(arg, Not(HasSubstr("--json_status_fd")));
  }
  // The command follows `--`.
  auto dashes = absl::c_find(argv, "--");
  ASSERT_NE(dashes, argv.end());
  EXPECT_THAT(std::vector<std::string>(dashes + 1, argv.end()),
              ElementsAre("bash", "-c", "echo ok"));
}

TEST(LauncherFlags, KvmAndTheStatusStreamAreAskedFor) {
  LauncherSpec spec = {.launcher = "l",
                       .bwrap = "b",
                       .home = "h",
                       .lane = "/s/lane",
                       .bazel_cache = "/s/c",
                       .gate_slots = "/s/g"};
  std::vector<std::string> argv = LauncherArgv(
      spec,
      {.name = "x", .command = {"true"}, .kvm = true, .status_stream = true});
  EXPECT_THAT(argv, Contains("--devices=/dev/kvm"));
  EXPECT_THAT(argv, Contains(absl::StrCat("--json_status_fd=", kStatusFd)));
}

TEST(Processes, DescendantsAreEveryProcessBelowTheRoot) {
  // {pid, parent}: init, a tree of four below kRoot, and another of two.
  constexpr pid_t kInit = 1;
  constexpr pid_t kRoot = 10;
  constexpr pid_t kChild = 11;
  constexpr pid_t kGrandchild = 12;
  constexpr pid_t kSibling = 13;
  constexpr pid_t kOther = 20;
  constexpr pid_t kOtherChild = 21;
  constexpr pid_t kUnknown = 99;
  std::vector<std::pair<pid_t, pid_t>> table = {
      {kInit, 0},           {kRoot, kInit},
      {kChild, kRoot},      {kGrandchild, kChild},
      {kSibling, kRoot},    {kOther, kInit},
      {kOtherChild, kOther}};
  EXPECT_THAT(Descendants(table, kRoot),
              UnorderedElementsAre(kChild, kGrandchild, kSibling));
  EXPECT_THAT(Descendants(table, kOtherChild), IsEmpty());
  EXPECT_THAT(Descendants(table, kUnknown), IsEmpty());
}

// --- The facts and the checks, over a fake runner
// ------------------------------------

// The host's files the facts are read from, in a directory of the test.
class ChecksTest : public AcceptanceTest {
 protected:
  void SetUp() override {
    AcceptanceTest::SetUp();
    cgroup_ = dir_ + "/cgroup.controllers";
    ASSERT_THAT(WriteFile(cgroup_, "cpu\n"), IsOk());
    lane_ = Make("lane");
    // What the identity check's `touch` leaves in the lane.
    ASSERT_THAT(WriteFile(lane_ + "/dcfs_acceptance_owned", ""), IsOk());
    bazel_ = dir_ + "/bazel";
    ASSERT_THAT(WriteFile(bazel_, "bazelisk"), IsOk());
    bazel_version_file_ = dir_ + "/bazelversion";
    ASSERT_THAT(WriteFile(bazel_version_file_, "9.2.0\n"), IsOk());
    host_ = {.cgroup = cgroup_,
             .kvm = dir_ + "/kvm",
             .bazel = bazel_,
             .bazel_version_file = bazel_version_file_};
  }

  Facts Gather() {
    return GatherFacts(lane_, syscalls::getuid(), syscalls::getgid(), host_);
  }

  std::string cgroup_, lane_, bazel_, bazel_version_file_;
  HostPaths host_;
};

TEST_F(ChecksTest, FactsReadTheHost) {
  Facts facts = Gather();
  EXPECT_EQ(facts.uid, syscalls::getuid());
  EXPECT_EQ(facts.gid, syscalls::getgid());
  EXPECT_EQ(facts.lane, lane_);
  EXPECT_TRUE(facts.host_has_cgroup);
  EXPECT_FALSE(facts.host_has_kvm);
  EXPECT_TRUE(facts.host_has_bazel);
}

TEST_F(ChecksTest, FactsForAHostThatLacksThings) {
  host_.cgroup = dir_ + "/none";
  ASSERT_THAT(WriteFile(dir_ + "/kvm", ""), IsOk());
  host_.kvm = dir_ + "/kvm";
  host_.bazel = dir_ + "/none";
  Facts facts = Gather();
  EXPECT_FALSE(facts.host_has_cgroup);
  EXPECT_TRUE(facts.host_has_kvm);
  EXPECT_FALSE(facts.host_has_bazel);
}

TEST_F(ChecksTest, ABazelVersionFileThatHoldsNothingGivesNoVersion) {
  ASSERT_THAT(WriteFile(bazel_version_file_, " \n"), IsOk());
  EXPECT_FALSE(Gather().bazel_version.has_value());
}

// A runner that answers a request by its name, and records what was asked.
class FakeRunner : public Runner {
 public:
  absl::StatusOr<Response> Run(const Request &request) override {
    requests.push_back(request);
    auto failing = errors.find(request.name);
    if (failing != errors.end()) return failing->second;
    auto answer = responses.find(request.name);
    if (answer != responses.end()) return answer->second;
    return absl::NotFoundError(absl::StrCat("no answer for ", request.name));
  }
  absl::StatusOr<KillReport> KillPath() override {
    ++kill_runs;
    return kill;
  }

  const Request *Asked(std::string_view name) const {
    for (const Request &request : requests) {
      if (request.name == name) return &request;
    }
    return nullptr;
  }

  std::map<std::string, Response> responses;
  std::map<std::string, absl::Status> errors;
  std::vector<Request> requests;
  KillReport kill = {.watched = 4, .survivors = 0, .launcher_killed = true};
  int kill_runs = 0;
};

Response Ok(std::string output) {
  return Response{.exit_status = 0, .output = std::move(output)};
}

// What a sandbox that works says to each request of the checks.
FakeRunner PassingRunner(const Facts &facts) {
  FakeRunner runner;
  auto &r = runner.responses;
  r["shell"] = Ok("ok\n");
  r["git"] = Ok("git version 2.39.5\n");
  r["python"] = Ok("1\n");
  r["tar"] = Ok("tar (GNU tar) 1.34\n");
  std::string ids = absl::StrCat(facts.uid, ":", facts.gid, "\n");
  // bash is the host's, root's: the user namespace does not map root, so its
  // owner reads as the overflow ids (user_namespaces(7), "Unmapped user and
  // group IDs").
  r["identity"] = Ok(absl::StrCat(
      "uid=", facts.uid, "(u) gid=", facts.gid, "(g) groups=", facts.gid,
      "(g)\n", facts.uid, "\n", facts.gid, "\n", ids, kOverflowIds, "         ",
      facts.uid, "         ", facts.uid, "          1\n"));
  r["cgroup"] =
      Ok("bash: /sys/fs/cgroup/dcfs_acc_probe: Read-only file system\nrc=1\n"
         "controllers\n");
  r["exit"] = Response{.exit_status = kPayloadExit, .output = ""};
  r["exit-signal"] = Response{.exit_status = kKilledStatus, .output = ""};
  r["status"] = Response{.exit_status = 0,
                         .output = "",
                         .status_stream =
                             "{\n    \"child-pid\": 1234\n}\n"
                             "{\n    \"exit-code\": 0\n}\n"};
  r["bazel"] = Ok("bazel 9.2.0\n");
  r["kvm"] = Ok("opened\n");
  return runner;
}

const CheckResult *Find(const std::vector<CheckResult> &results,
                        std::string_view name) {
  for (const CheckResult &result : results) {
    if (result.name == name) return &result;
  }
  return nullptr;
}

TEST_F(ChecksTest, EveryCheckRunsAndPassesAgainstASandboxThatWorks) {
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  std::vector<CheckResult> results = RunChecks(runner, facts, /*kvm=*/false);
  std::vector<std::string> names;
  names.reserve(results.size());
  for (const CheckResult &r : results) names.push_back(r.name);
  // The lane runs on the host's root, so there is no image to compare with:
  // what remains is the launcher's own behavior and the host's tools, and the
  // opt-in kvm check is not among them.
  EXPECT_THAT(names, ElementsAre("shell", "git", "python", "tar", "identity",
                                 "cgroup", "exit", "status", "kill", "bazel"));
  for (const CheckResult &r : results) {
    EXPECT_EQ(r.outcome, Outcome::kPass) << r.name << ": " << r.detail;
  }
  EXPECT_TRUE(AllPassed(results));
  EXPECT_EQ(runner.kill_runs, 1);
  EXPECT_EQ(runner.Asked("kvm"), nullptr);
}

TEST_F(ChecksTest, AskTheSandboxTheRightCommands) {
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  RunChecks(runner, facts, false);
  EXPECT_EQ(runner.Asked("shell")->command,
            (std::vector<std::string>{"bash", "-c", "echo ok"}));
  EXPECT_EQ(runner.Asked("git")->command,
            (std::vector<std::string>{"git", "--version"}));
  EXPECT_EQ(runner.Asked("python")->command,
            (std::vector<std::string>{"python3", "-c", "print(1)"}));
  EXPECT_EQ(runner.Asked("tar")->command,
            (std::vector<std::string>{"tar", "--version"}));
  EXPECT_TRUE(runner.Asked("status")->status_stream);
  EXPECT_FALSE(runner.Asked("shell")->status_stream);
  EXPECT_FALSE(runner.Asked("shell")->kvm);
}

TEST_F(ChecksTest, AFailingCheckMakesTheResultFail) {
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  runner.responses["git"] =
      Response{.exit_status = kCommandNotFound, .output = "git: not found\n"};
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  EXPECT_EQ(Find(results, "git")->outcome, Outcome::kFail);
  EXPECT_THAT(Find(results, "git")->detail, HasSubstr("127"));
  EXPECT_EQ(Find(results, "shell")->outcome, Outcome::kPass);
  EXPECT_FALSE(AllPassed(results));
}

TEST_F(ChecksTest, ARunnerErrorFailsOnlyTheCheckThatAsked) {
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  runner.errors["tar"] = absl::InternalError("fork failed");
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  EXPECT_EQ(Find(results, "tar")->outcome, Outcome::kFail);
  EXPECT_THAT(Find(results, "tar")->detail, HasSubstr("fork failed"));
  EXPECT_EQ(Find(results, "python")->outcome, Outcome::kPass);
  EXPECT_FALSE(AllPassed(results));
}

TEST_F(ChecksTest, EachCheckFailsOnItsOwnWrongAnswer) {
  Facts facts = Gather();
  std::map<std::string, Response> wrong = {
      {"shell", Ok("nope\n")},
      {"python", Ok("2\n")},
      {"tar", Ok("bsdtar 3\n")},
      // The sandbox maps the user to another id (the test is root, 0).
      {"identity",
       Ok("uid=4711(u) gid=4711(u)\n4711\n4711\n4711:4711\n4711:4711\n")},
      {"cgroup", Ok("rc=0\ncontrollers\n")},
      {"exit", Response{.exit_status = 1}},
      {"exit-signal", Response{.exit_status = 0}},
      {"status",
       Response{.exit_status = 0, .status_stream = "{ \"child-pid\": 1 }\n"}},
  };
  for (const auto &[name, response] : wrong) {
    FakeRunner runner = PassingRunner(facts);
    runner.responses[name] = response;
    std::vector<CheckResult> results = RunChecks(runner, facts, false);
    // exit-signal is part of the "exit" check.
    std::string checked = name == "exit-signal" ? "exit" : name;
    ASSERT_NE(Find(results, checked), nullptr) << name;
    EXPECT_EQ(Find(results, checked)->outcome, Outcome::kFail) << name;
    EXPECT_FALSE(AllPassed(results)) << name;
  }
}

TEST_F(ChecksTest, TheStatusStreamNeedsChildPidBeforeExitCodeZero) {
  Facts facts = Gather();
  for (std::string_view stream :
       {"{ \"exit-code\": 0 }\n{ \"child-pid\": 5 }\n",
        "{ \"child-pid\": 5 }\n{ \"exit-code\": 1 }\n", ""}) {
    FakeRunner runner = PassingRunner(facts);
    runner.responses["status"] =
        Response{.exit_status = 0, .status_stream = std::string(stream)};
    EXPECT_EQ(Find(RunChecks(runner, facts, false), "status")->outcome,
              Outcome::kFail)
        << stream;
  }
}

TEST_F(ChecksTest, TheKillPathFailsWhenAProcessSurvives) {
  Facts facts = Gather();
  for (const KillReport &report :
       {KillReport{.watched = 4, .survivors = 1, .launcher_killed = true},
        KillReport{.watched = 4, .survivors = 0, .launcher_killed = false},
        KillReport{.watched = 1, .survivors = 0, .launcher_killed = true},
        // A descendant that could not be watched is not known to be dead.
        KillReport{.watched = 4,
                   .survivors = 0,
                   .launcher_killed = true,
                   .unwatched = 1}}) {
    FakeRunner runner = PassingRunner(facts);
    runner.kill = report;
    EXPECT_EQ(Find(RunChecks(runner, facts, false), "kill")->outcome,
              Outcome::kFail);
  }
}

TEST_F(ChecksTest, CgroupFollowsWhatTheHostHas) {
  host_.cgroup = dir_ + "/none";
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  runner.responses.erase("cgroup");
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  EXPECT_EQ(Find(results, "cgroup")->outcome, Outcome::kSkipped);
  EXPECT_EQ(runner.Asked("cgroup"), nullptr);
  EXPECT_TRUE(AllPassed(results));
}

TEST_F(ChecksTest, KvmRecordsTheAnswerAndNeverDecides) {
  struct Case {
    std::string output;
    int exit_status;
    std::string answer;
  };
  Facts facts = Gather();
  facts.host_has_kvm = true;
  for (const Case &c : std::vector<Case>{
           {.output = "opened\n", .exit_status = 0, .answer = "opened"},
           {.output = "bash: line 1: /dev/kvm: Permission denied\n",
            .exit_status = 1,
            .answer = "EACCES"},
           {.output = "bash: line 1: /dev/kvm: No such file or directory\n",
            .exit_status = 1,
            .answer = "ENOENT"},
           {.output = "something else\n",
            .exit_status = 1,
            .answer = "other"}}) {
    FakeRunner runner = PassingRunner(facts);
    runner.responses["kvm"] =
        Response{.exit_status = c.exit_status, .output = c.output};
    std::vector<CheckResult> results = RunChecks(runner, facts, true);
    ASSERT_NE(Find(results, "kvm"), nullptr);
    EXPECT_EQ(Find(results, "kvm")->outcome, Outcome::kRecorded);
    EXPECT_EQ(RecordValue(*Find(results, "kvm")), c.answer);
    EXPECT_TRUE(runner.Asked("kvm")->kvm);
    EXPECT_TRUE(AllPassed(results)) << c.answer;
  }
}

TEST_F(ChecksTest, AKvmRunnerErrorFailsTheResult) {
  Facts facts = Gather();
  facts.host_has_kvm = true;
  FakeRunner runner = PassingRunner(facts);
  runner.errors["kvm"] = absl::InternalError("launcher did not start");
  std::vector<CheckResult> results = RunChecks(runner, facts, true);
  EXPECT_EQ(Find(results, "kvm")->outcome, Outcome::kFail);
  EXPECT_THAT(Find(results, "kvm")->detail, HasSubstr("did not start"));
  EXPECT_FALSE(AllPassed(results));
}

TEST_F(ChecksTest, IdentityNeedsTheUserIdInsideAndOneIdInTheMap) {
  Facts facts = Gather();
  std::string ids = absl::StrCat(facts.uid, ":", facts.gid, "\n");
  std::string head = absl::StrCat("uid=", facts.uid, "(u)\n", facts.uid, "\n",
                                  facts.gid, "\n", ids, kOverflowIds);
  std::string other = absl::StrCat(facts.uid + 1);
  for (const std::string &map :
       {absl::StrCat(other, " 0 1\n"),      // another id inside
        absl::StrCat(facts.uid, " 0 2\n"),  // two ids
        std::string(), std::string("garbage\n")}) {
    FakeRunner runner = PassingRunner(facts);
    runner.responses["identity"] = Ok(absl::StrCat(head, map));
    EXPECT_EQ(Find(RunChecks(runner, facts, false), "identity")->outcome,
              Outcome::kFail)
        << map;
  }
  // The real run's map: the outside id is 0 and is not asserted.
  std::string map =
      absl::StrCat("      ", facts.uid, "          0          1\n");
  FakeRunner runner = PassingRunner(facts);
  runner.responses["identity"] = Ok(absl::StrCat(head, map));
  EXPECT_EQ(Find(RunChecks(runner, facts, false), "identity")->outcome,
            Outcome::kPass);
  // bash is the host's and root's, which the namespace does not map: a bash
  // that reads as the user's is not the host's root.
  runner.responses["identity"] =
      Ok(absl::StrCat("uid=", facts.uid, "(u)\n", facts.uid, "\n", facts.gid,
                      "\n", ids, ids, map));
  EXPECT_EQ(Find(RunChecks(runner, facts, false), "identity")->outcome,
            Outcome::kFail);
}

TEST_F(ChecksTest, KvmOnAHostWithoutItIsNotPresentWithoutLaunching) {
  Facts facts = Gather();
  ASSERT_FALSE(facts.host_has_kvm);
  FakeRunner runner = PassingRunner(facts);
  std::vector<CheckResult> results = RunChecks(runner, facts, true);
  // Not ENOENT: no sandbox was asked, so nothing was observed in one.
  EXPECT_EQ(RecordValue(*Find(results, "kvm")), "not_present");
  EXPECT_EQ(runner.Asked("kvm"), nullptr);
}

TEST(CheckNames, AreTheHostRootChecksWithKvmLast) {
  EXPECT_THAT(
      std::vector<std::string>(std::begin(kCheckNames), std::end(kCheckNames)),
      ElementsAre("shell", "git", "python", "tar", "identity", "cgroup", "exit",
                  "status", "kill", "bazel", "kvm"));
}

TEST_F(ChecksTest, NothingIsComparedWithAnImage) {
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  // The checks of the lane rootfs: its loader, its /usr, the host's programs
  // hidden and its /etc.
  for (std::string_view name : {"loader", "usr", "host-hidden", "etc"}) {
    EXPECT_EQ(Find(results, name), nullptr) << name;
    EXPECT_EQ(runner.Asked(name), nullptr) << name;
  }
}

TEST_F(ChecksTest, FactsReadTheHostsBazelAndTheVersionOfTheWorkspace) {
  Facts facts = Gather();
  EXPECT_TRUE(facts.host_has_bazel);
  // The line end of the version file is not part of the version.
  EXPECT_THAT(facts.bazel_version, Optional(std::string("9.2.0")));
  host_.bazel = dir_ + "/none";
  host_.bazel_version_file = dir_ + "/none2";
  Facts bare = Gather();
  EXPECT_FALSE(bare.host_has_bazel);
  EXPECT_FALSE(bare.bazel_version.has_value());
}

TEST_F(ChecksTest, BazelRunsInTheLaneAndMustPrintTheWorkspacesVersion) {
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  ASSERT_NE(Find(results, "bazel"), nullptr);
  EXPECT_EQ(Find(results, "bazel")->outcome, Outcome::kPass)
      << Find(results, "bazel")->detail;
  ASSERT_NE(runner.Asked("bazel"), nullptr);
  const std::vector<std::string> &command = runner.Asked("bazel")->command;
  // The lane must honor its .bazelversion, so nothing else names the version:
  // the script writes the lane's MODULE.bazel (bazelisk reads .bazelversion
  // only in a workspace; the first host run wrote the file alone and got the
  // latest release, 9.3.1 for 9.2.0) and the .bazelversion, and runs bazel
  // there. The version is an argument, not part of the script.
  std::string script = command.size() > 2 ? command[2] : "";
  EXPECT_THAT(script, HasSubstr("MODULE.bazel"));
  EXPECT_THAT(script, HasSubstr("\"$1\" > .bazelversion"));
  EXPECT_THAT(script, HasSubstr("exec bazel --version"));
  EXPECT_THAT(script, Not(HasSubstr("USE_BAZEL_VERSION")));
  EXPECT_THAT(script, Not(HasSubstr("BAZELISK")));
  EXPECT_EQ(command.back(), "9.2.0");
  EXPECT_FALSE(runner.Asked("bazel")->kvm);
}

TEST_F(ChecksTest, BazelFailsOnAnotherVersionOrARunThatFailed) {
  Facts facts = Gather();
  for (const Response &response :
       {Ok("bazel 9.1.0\n"), Ok("bazel 9.2.0rc1\n"), Ok(""),
        Ok("bazelisk: downloading\nbazel 9.2.0\n"),
        Response{.exit_status = 1, .output = "bazel 9.2.0\n"},
        Response{.exit_status = kCommandNotFound,
                 .output = "bash: bazel: command not found\n"}}) {
    FakeRunner runner = PassingRunner(facts);
    runner.responses["bazel"] = response;
    std::vector<CheckResult> results = RunChecks(runner, facts, false);
    ASSERT_NE(Find(results, "bazel"), nullptr);
    EXPECT_EQ(Find(results, "bazel")->outcome, Outcome::kFail)
        << response.output;
    EXPECT_FALSE(AllPassed(results));
  }
}

TEST_F(ChecksTest, ARunnerErrorFailsTheBazelCheckOnly) {
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  runner.errors["bazel"] = absl::InternalError("launcher did not start");
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  ASSERT_NE(Find(results, "bazel"), nullptr);
  EXPECT_EQ(Find(results, "bazel")->outcome, Outcome::kFail);
  EXPECT_THAT(Find(results, "bazel")->detail, HasSubstr("did not start"));
  EXPECT_EQ(Find(results, "tar")->outcome, Outcome::kPass);
}

TEST_F(ChecksTest, BazelOnAHostWithoutItIsNotPresentWithoutLaunching) {
  host_.bazel = dir_ + "/none";
  Facts facts = Gather();
  FakeRunner runner = PassingRunner(facts);
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  // Not a failure and not a verdict: no sandbox was asked, so nothing was
  // observed in one (as for the host without /dev/kvm).
  ASSERT_NE(Find(results, "bazel"), nullptr);
  EXPECT_EQ(Find(results, "bazel")->outcome, Outcome::kRecorded);
  EXPECT_EQ(RecordValue(*Find(results, "bazel")), "not_present");
  EXPECT_EQ(runner.Asked("bazel"), nullptr);
  EXPECT_TRUE(AllPassed(results));
}

TEST_F(ChecksTest, BazelWithoutAVersionToCompareFailsWithoutLaunching) {
  host_.bazel_version_file = dir_ + "/none";
  Facts facts = Gather();
  ASSERT_TRUE(facts.host_has_bazel);
  FakeRunner runner = PassingRunner(facts);
  std::vector<CheckResult> results = RunChecks(runner, facts, false);
  // The check that cannot say what to expect gives no answer: a failure, not a
  // pass (docs/rules/process/fail-no-answer.md).
  ASSERT_NE(Find(results, "bazel"), nullptr);
  EXPECT_EQ(Find(results, "bazel")->outcome, Outcome::kFail);
  EXPECT_THAT(Find(results, "bazel")->detail, HasSubstr("version"));
  EXPECT_EQ(runner.Asked("bazel"), nullptr);
}

TEST(RecordValues, AreTheOutcomeOrTheRecordedAnswer) {
  EXPECT_EQ(RecordValue({.name = "a", .outcome = Outcome::kPass}), "pass");
  EXPECT_EQ(RecordValue({.name = "a", .outcome = Outcome::kFail}), "fail");
  EXPECT_EQ(RecordValue({.name = "a", .outcome = Outcome::kSkipped}),
            "skipped");
  EXPECT_EQ(
      RecordValue(
          {.name = "a", .outcome = Outcome::kRecorded, .answer = "EACCES"}),
      "EACCES");
}

TEST(Aggregation, OnlyVerdictsDecide) {
  EXPECT_TRUE(AllPassed({}));
  std::vector<CheckResult> mixed = {
      {.name = "a", .outcome = Outcome::kPass},
      {.name = "b", .outcome = Outcome::kSkipped},
      {.name = "c", .outcome = Outcome::kRecorded, .answer = "EACCES"}};
  EXPECT_TRUE(AllPassed(mixed));
  std::vector<CheckResult> failing = mixed;
  failing.push_back({.name = "d", .outcome = Outcome::kFail});
  EXPECT_FALSE(AllPassed(failing));
}

}  // namespace
}  // namespace dcfs::lane_acceptance
