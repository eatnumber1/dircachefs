// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object removed while something still refers to it (a process whose
// working directory is removed, an O_PATH descriptor on a file that is then
// unlinked) behaves as it does on the backing filesystem, not with ESTALE:
// stat, open and list it, change it (truncate, chmod, chown, utimes, xattrs,
// fsync, through an open descriptor, an O_PATH descriptor's /proc/self/fd
// magic link or a removed working directory), reopen it through
// /proc/self/fd, and link it back. The kernel keeps such an object's nodeid
// until its last reference goes and meanwhile asks dcfs about it. The
// references are measured on the backing filesystem before dcfs mounts it;
// a scenario's answer is one line of text and dcfs's equals the backing's.
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::Not;

// guest/init made the mount point and the directory of the cache database.
constexpr std::string_view kMnt = "/mnt";
// chosen: room for the short texts these tests write and read back.
constexpr size_t kTextBufBytes = 64;

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

std::string ErrText(const absl::Status &status) {
  return absl::StrCat("ERR ", ErrnoToErrorName(StatusToErrno(status)));
}

// " <step>=ok" or " <step>=<errno name>" for a call that returned `status`.
std::string Step(std::string_view name, const absl::Status &status) {
  if (status.ok()) return absl::StrCat(" ", name, "=ok");
  return absl::StrCat(" ", name, "=", ErrnoToErrorName(StatusToErrno(status)));
}

std::string StepGetxattr(const absl::StatusOr<size_t> &n,
                         std::string_view value) {
  if (!n.ok()) return Step("getxattr", n.status());
  return absl::StrCat(" getxattr=", value.substr(0, *n));
}

// The attributes the mutate scenarios compare: what a local filesystem and
// dcfs must agree on (no ctime: it is the moment of the change).
std::string StatText(const absl::StatusOr<struct stat> &stat, bool with_times) {
  if (!stat.ok()) return Step("stat", stat.status());
  std::string out = absl::StrFormat(
      " stat=size:%d,mode:%o,uid:%u,gid:%u,nlink:%u", stat->st_size,
      stat->st_mode, stat->st_uid, stat->st_gid, stat->st_nlink);
  if (with_times) {
    absl::StrAppendFormat(
        &out, ",atime:%d,mtime:%d",
        absl::ToUnixNanos(absl::TimeFromTimespec(stat->st_atim)),
        absl::ToUnixNanos(absl::TimeFromTimespec(stat->st_mtim)));
  }
  return out;
}

// chosen: 1e18 ns (1e9 seconds after the epoch, 2001-09-09 UTC) plus 5 and 7
// ns: distinct, non-round values.
std::array<struct timespec, 2> MutateTimes() {
  constexpr int64_t kFirstNanos = 1'000'000'000'000'000'005;
  constexpr int64_t kSecondNanos = 1'000'000'000'000'000'007;
  return {absl::ToTimespec(absl::FromUnixNanos(kFirstNanos)),
          absl::ToTimespec(absl::FromUnixNanos(kSecondNanos))};
}

std::vector<uint8_t> Bytes(std::string_view text) {
  return {text.begin(), text.end()};
}

absl::Status Rmdir(const std::string &path) {
  return BackingUnlinkat(DirFd::kCwd, path, AT_REMOVEDIR);
}

absl::Status RemoveCwd(const std::string &dir) {
  RETURN_IF_ERROR(syscalls::chdir(dir));
  return Rmdir(dir);
}

std::string ReadBack(const FileDescriptor &fd) {
  char buf[kTextBufBytes];
  absl::StatusOr<size_t> n = BackingPread(fd, buf, sizeof(buf), 0);
  if (!n.ok()) return absl::StrCat(" read=", ErrText(n.status()));
  return absl::StrCat(" read=", std::string_view(buf, *n));
}

absl::StatusOr<std::string> OpathUnlinkStat(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_PATH | O_NOFOLLOW));
  RETURN_IF_ERROR(syscalls::unlink(path));
  absl::StatusOr<struct stat> st = BackingFstat(fd);
  if (!st.ok()) return ErrText(st.status());
  return absl::StrFormat("nlink=%d size=%d", st->st_nlink, st->st_size);
}

absl::StatusOr<std::string> RemovedCwd(const std::string &dir) {
  RETURN_IF_ERROR(RemoveCwd(dir));
  absl::StatusOr<struct stat> st = syscalls::stat(".");
  std::string out = st.ok() ? absl::StrFormat("stat=nlink:%d", st->st_nlink)
                            : absl::StrCat("stat=", ErrText(st.status()));
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(".", O_RDONLY | O_DIRECTORY);
  if (!fd.ok()) {
    return absl::StrCat(out, " open=", ErrText(fd.status()), " getdents=-");
  }
  // chosen: a page of records. The test asks whether the call answers, not
  // what it returns.
  constexpr size_t kDirentBufBytes = 4096;
  char buf[kDirentBufBytes];
  absl::StatusOr<ssize_t> n = BackingGetdents64(*fd, buf, sizeof(buf));
  return absl::StrCat(
      out, " open=ok getdents=", n.ok() ? "ok" : ErrText(n.status()));
}

absl::StatusOr<std::string> RemovedCwdListing(const std::string &dir) {
  RETURN_IF_ERROR(RemoveCwd(dir));
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(".");
  return names.ok() ? absl::StrJoin(*names, ",") : ErrText(names.status());
}

absl::StatusOr<std::string> UnlinkedMutate(const std::string &path) {
  // chosen: a length shorter than the text written below, and a mode other
  // than the 0644 the file is made with.
  constexpr off_t kTruncatedBytes = 3;
  constexpr mode_t kChmodMode = 0600;
  char buf[kTextBufBytes];
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644));
  RETURN_IF_ERROR(BackingWrite(fd, "hello", 5).status());
  RETURN_IF_ERROR(syscalls::unlink(path));
  std::array<struct timespec, 2> times = MutateTimes();
  std::string out = "fd";
  absl::StrAppend(&out,
                  Step("truncate", BackingFtruncate(fd, kTruncatedBytes)));
  absl::StrAppend(&out, Step("chmod", BackingFchmod(fd, kChmodMode)));
  absl::StrAppend(
      &out, Step("chown",
                 BackingFchownat(fd, "", kAliceUid, kAliceGid, AT_EMPTY_PATH)));
  absl::StrAppend(&out, Step("utimens", BackingFutimens(fd, times.data())));
  absl::StrAppend(&out, Step("setxattr", BackingFsetxattr(fd, "user.dcfs",
                                                          Bytes("v1"), 0)));
  absl::StrAppend(
      &out, StepGetxattr(BackingFgetxattr(fd, "user.dcfs", buf, sizeof(buf)),
                         std::string_view(buf, sizeof(buf))));
  absl::StrAppend(&out,
                  Step("removexattr", BackingFremovexattr(fd, "user.dcfs")));
  absl::StrAppend(
      &out, StepGetxattr(BackingFgetxattr(fd, "user.dcfs", buf, sizeof(buf)),
                         std::string_view(buf, sizeof(buf))));
  absl::StrAppend(&out, Step("fsync", BackingFsync(fd)));
  absl::StrAppend(&out, StatText(BackingFstat(fd), /*with_times=*/true));
  absl::StatusOr<FileDescriptor> again =
      syscalls::open(ProcFdPath(fd), O_RDONLY);
  absl::StrAppend(&out, Step("reopen", again.status()));
  if (again.ok()) absl::StrAppend(&out, ReadBack(*again));
  return out;
}

void AppendMutateWrite(const FileDescriptor &fd, std::string &out) {
  absl::StrAppend(&out, Step("write", BackingPwrite(fd, "J", 1, 0).status()));
  absl::StrAppend(&out, ReadBack(fd));
  absl::StrAppend(&out, Step("fsync", BackingFsync(fd)));
}

absl::StatusOr<std::string> OpathUnlinkedMutate(const std::string &path) {
  // chosen: a length shorter than the text written below, and a mode other
  // than the 0644 the file is made with.
  constexpr off_t kTruncatedBytes = 4;
  constexpr mode_t kChmodMode = 0640;
  char buf[kTextBufBytes];
  {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     syscalls::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644));
    RETURN_IF_ERROR(BackingWrite(file, "hello", 5).status());
  }
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_PATH | O_NOFOLLOW));
  RETURN_IF_ERROR(syscalls::unlink(path));
  std::string proc = ProcFdPath(fd);
  std::array<struct timespec, 2> times = MutateTimes();
  std::string out = "opath";
  absl::StrAppend(&out,
                  Step("truncate", BackingTruncate(proc, kTruncatedBytes)));
  absl::StrAppend(
      &out, Step("chmod", BackingFchmodat(DirFd::kCwd, proc, kChmodMode, 0)));
  absl::StrAppend(
      &out, Step("chown",
                 BackingFchownat(DirFd::kCwd, proc, kAliceUid, kAliceGid, 0)));
  absl::StrAppend(&out, Step("utimens", BackingUtimensat(DirFd::kCwd, proc,
                                                         times.data(), 0)));
  absl::StrAppend(&out, Step("setxattr", BackingSetxattr(proc, "user.dcfs",
                                                         Bytes("v2"), 0)));
  absl::StrAppend(
      &out, StepGetxattr(BackingGetxattr(proc, "user.dcfs", buf, sizeof(buf)),
                         std::string_view(buf, sizeof(buf))));
  absl::StrAppend(&out,
                  Step("removexattr", BackingRemovexattr(proc, "user.dcfs")));
  absl::StatusOr<FileDescriptor> again = syscalls::open(proc, O_RDWR);
  absl::StrAppend(&out, Step("reopen", again.status()));
  if (again.ok()) AppendMutateWrite(*again, out);
  // The write after utimensat set mtime to now: no times.
  absl::StrAppend(&out, StatText(BackingFstat(fd), /*with_times=*/false));
  return out;
}

absl::StatusOr<std::string> RemovedCwdMutate(const std::string &dir) {
  // chosen: a new mode for the removed directory.
  constexpr mode_t kChmodMode = 0700;
  char buf[kTextBufBytes];
  RETURN_IF_ERROR(RemoveCwd(dir));
  std::array<struct timespec, 2> times = MutateTimes();
  std::string out = "cwd";
  absl::StrAppend(
      &out, Step("chmod", BackingFchmodat(DirFd::kCwd, ".", kChmodMode, 0)));
  absl::StrAppend(
      &out, Step("chown",
                 BackingFchownat(DirFd::kCwd, ".", kAliceUid, kAliceGid, 0)));
  absl::StrAppend(&out, Step("utimens", BackingUtimensat(DirFd::kCwd, ".",
                                                         times.data(), 0)));
  absl::StrAppend(&out, Step("setxattr", BackingSetxattr(".", "user.dcfs",
                                                         Bytes("v3"), 0)));
  absl::StrAppend(
      &out, StepGetxattr(BackingGetxattr(".", "user.dcfs", buf, sizeof(buf)),
                         std::string_view(buf, sizeof(buf))));
  absl::StrAppend(&out,
                  Step("removexattr", BackingRemovexattr(".", "user.dcfs")));
  absl::StrAppend(&out, StatText(syscalls::stat("."), /*with_times=*/true));
  return out;
}

absl::StatusOr<std::string> RemovedLink(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_PATH | O_NOFOLLOW));
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
  RETURN_IF_ERROR(S_ISDIR(st.st_mode) ? Rmdir(path) : syscalls::unlink(path));
  absl::Status link =
      BackingLinkat(DirFd::kCwd, ProcFdPath(fd), DirFd::kCwd,
                    absl::StrCat(path, ".back"), AT_SYMLINK_FOLLOW);
  return link.ok() ? "link=ok" : absl::StrCat("link=", ErrText(link));
}

// chosen: rw-r--r--, as the other files these tests make.
constexpr mode_t kTmpfileMode = 0644;

absl::StatusOr<std::string> TmpfileLink(const std::string &dir,
                                        const std::string &name) {
  absl::StatusOr<FileDescriptor> made =
      syscalls::open(dir, O_TMPFILE | O_RDWR, kTmpfileMode);
  // A backing that refuses O_TMPFILE (NFS does) answers so, and dcfs answers
  // the same: that is the line compared, not an error of the test.
  if (!made.ok()) return absl::StrCat("tmpfile=", ErrText(made.status()));
  FileDescriptor file = *std::move(made);
  ASSIGN_OR_RETURN(FileDescriptor opath,
                   syscalls::open(ProcFdPath(file), O_PATH));
  RETURN_IF_ERROR(file.Close());
  std::string path = absl::StrCat(dir, "/", name);
  absl::Status link = BackingLinkat(DirFd::kCwd, ProcFdPath(opath), DirFd::kCwd,
                                    path, AT_SYMLINK_FOLLOW);
  if (!link.ok()) return absl::StrCat("link=", ErrText(link));
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return absl::StrCat("link=ok stat=", ErrText(st.status()));
  return absl::StrFormat("link=ok nlink=%d", st->st_nlink);
}

absl::Status DropCaches() {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open("/proc/sys/vm/drop_caches", O_WRONLY));
  return BackingWrite(fd, "2", 1).status();
}

struct References {
  std::string working_directory;
  std::string unlinked_file;
  std::string listing;
  std::string unlinked_mutation;
  std::string opath_mutation;
  std::string working_directory_mutation;
  std::string linked_file;
  std::string linked_directory;
  std::string tmpfile_link;
};

// The suite is one mount: the references are measured on the backing
// filesystem first, then dcfs mounts it and each test does the same through
// the mount.
struct SuiteState {
  std::string src;
  References ref;
  std::string counters;
  std::unique_ptr<DcfsMount> mount;
};

SuiteState &Suite() {
  static absl::NoDestructor<SuiteState> state;
  return *state;
}

// A path on the backing filesystem.
std::string Src(std::string_view name) {
  return absl::StrCat(Suite().src, "/", name);
}

bool BackingIsNfs() {
  absl::StatusOr<struct statfs> fs = syscalls::statfs(Suite().src);
  return fs.ok() && static_cast<uint32_t>(fs->f_type) == NFS_SUPER_MAGIC;
}

// A difference between the NFS mount and dcfs that is known and declared: on
// an NFS backing the case's two answers are exactly these, and the case
// fails when they become equal or another pair, so that the declaration is
// taken out once it holds no more. Natively (ext4) the answers must be equal
// as in every other case.
struct KnownOnNfs {
  std::string_view row;
  std::string_view reason;
  std::string_view mount;
  std::string_view dcfs;
};

// The answer of dcfs is native's (ext4 measured: ENOENT for a file, EPERM
// for a directory, linkat(2)); the NFS mount's is its own.
constexpr std::string_view kNativeAnswer =
    "native's answer: ext4 gives what dcfs gives; the NFS mount's is its own";

// The answer of dcfs is neither native's nor the mount's: a file that is
// held only by an O_PATH descriptor or only statted is unlinked, and dcfs
// then answers ESTALE where ext4 answers nlink=0 and lets every operation
// work, and the NFS mount keeps the file (nlink=1) under a silly-rename name.
// The new removal mends it, and takes the pin out.
constexpr std::string_view kEstaleReason =
    "a defect: native (ext4) answers nlink=0 and the operations work; ESTALE "
    "is neither native's answer nor the mount's";

void ExpectSameAsBackingOrKnownOnNfs(std::string_view backing,
                                     std::string_view served,
                                     const KnownOnNfs &known) {
  if (!BackingIsNfs()) {
    ExpectSameAsBacking(backing, served);
    return;
  }
  EXPECT_EQ(backing, known.mount) << known.row << ": " << known.reason;
  EXPECT_EQ(served, known.dcfs) << known.row << ": " << known.reason;
  EXPECT_NE(backing, served)
      << "the answers are equal now; take the declaration (" << known.row
      << ": " << known.reason << ") out";
}

absl::Status MeasureReferences() {
  References &ref = Suite().ref;
  RETURN_IF_ERROR(Mkdir(Suite().src));
  RETURN_IF_ERROR(WriteFile(Src("silly_read"), "data\n"));

  RETURN_IF_ERROR(Mkdir(Src("ref_cwd")));
  ASSIGN_OR_RETURN(ref.working_directory,
                   InChild([] { return RemovedCwd(Src("ref_cwd")); }));
  RETURN_IF_ERROR(WriteFile(Src("ref_file"), "data\n"));
  ASSIGN_OR_RETURN(ref.unlinked_file,
                   InChild([] { return OpathUnlinkStat(Src("ref_file")); }));
  RETURN_IF_ERROR(Mkdir(Src("ref_ls")));
  ASSIGN_OR_RETURN(ref.listing,
                   InChild([] { return RemovedCwdListing(Src("ref_ls")); }));
  ASSIGN_OR_RETURN(ref.unlinked_mutation,
                   InChild([] { return UnlinkedMutate(Src("ref_umut")); }));
  ASSIGN_OR_RETURN(ref.opath_mutation, InChild([] {
                     return OpathUnlinkedMutate(Src("ref_omut"));
                   }));
  RETURN_IF_ERROR(Mkdir(Src("ref_cmut")));
  ASSIGN_OR_RETURN(ref.working_directory_mutation,
                   InChild([] { return RemovedCwdMutate(Src("ref_cmut")); }));
  // Linking a removed object back: ENOENT for a file, EPERM for a directory
  // (linkat(2): the object has no link count left to raise).
  RETURN_IF_ERROR(WriteFile(Src("ref_lfile"), "data\n"));
  ASSIGN_OR_RETURN(ref.linked_file,
                   InChild([] { return RemovedLink(Src("ref_lfile")); }));
  RETURN_IF_ERROR(Mkdir(Src("ref_ldir")));
  ASSIGN_OR_RETURN(ref.linked_directory,
                   InChild([] { return RemovedLink(Src("ref_ldir")); }));
  RETURN_IF_ERROR(Mkdir(Src("ref_tdir")));
  ASSIGN_OR_RETURN(ref.tmpfile_link,
                   InChild([] { return TmpfileLink(Src("ref_tdir"), "t"); }));
  syscalls::sync();
  return absl::OkStatus();
}

class RemovedTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    Suite().src = absl::StrCat(TestTmp(), "/src");
    Suite().counters = absl::StrCat(TestTmp(), "/removed_counters");
    ASSERT_THAT(CountInto(Suite().counters), IsOk());
    ASSERT_THAT(MeasureReferences(), IsOk());
    ASSERT_OK_AND_ASSIGN(Suite().mount,
                         DcfsMount::Start({.source = Suite().src,
                                           .mountpoint = std::string(kMnt),
                                           .cache_db = "/cache/dcfs.db"}));
  }

  static void TearDownTestSuite() {
    if (Suite().mount != nullptr) EXPECT_THAT(Suite().mount->Unmount(), IsOk());
  }

  // A name that is gone for good once the references are gone.
  static void ExpectGone(std::string_view name) {
    EXPECT_THAT(syscalls::stat(Mnt(name)),
                StatusIs(absl::StatusCode::kNotFound))
        << name << ": still exists through dcfs";
    EXPECT_THAT(syscalls::stat(Src(name)),
                StatusIs(absl::StatusCode::kNotFound))
        << name << ": still exists on the backing filesystem";
  }
};

// removed-cwd
TEST_F(RemovedTest, ARemovedWorkingDirectoryAnswersAsTheBackingDoes) {
  ASSERT_THAT(Mkdir(Mnt("cwd")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return RemovedCwd(Mnt("cwd")); }));
  ExpectSameAsBacking(Suite().ref.working_directory, served);
  ExpectGone("cwd");
}

// removed-file-link
TEST_F(RemovedTest, LinkingARemovedFileBackAnswersAsTheBackingDoes) {
  ASSERT_THAT(WriteFile(Mnt("lfile"), "data\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return RemovedLink(Mnt("lfile")); }));
  ExpectSameAsBackingOrKnownOnNfs(
      Suite().ref.linked_file, served,
      {"none", kNativeAnswer, "link=ok", "link=ERR ENOENT"});
}

// removed-dir-link
TEST_F(RemovedTest, LinkingARemovedDirectoryBackAnswersAsTheBackingDoes) {
  ASSERT_THAT(Mkdir(Mnt("ldir")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return RemovedLink(Mnt("ldir")); }));
  ExpectSameAsBackingOrKnownOnNfs(
      Suite().ref.linked_directory, served,
      {"none", kNativeAnswer, "link=ERR ESTALE", "link=ERR EPERM"});
}

// closed-tmpfile-link
TEST_F(RemovedTest, ALinkedClosedTmpfileAnswersAsTheBackingDoes) {
  ASSERT_THAT(Mkdir(Mnt("tdir")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return TmpfileLink(Mnt("tdir"), "t"); }));
  ExpectSameAsBacking(Suite().ref.tmpfile_link, served);
  if (absl::StartsWith(served, "tmpfile=")) {
    GTEST_SKIP() << "no tmpfile to link on this backing: " << served;
  }
  ASSERT_OK_AND_ASSIGN(struct stat mnt_st, syscalls::stat(Mnt("tdir/t")));
  ASSERT_OK_AND_ASSIGN(struct stat src_st, syscalls::stat(Src("tdir/t")));
  EXPECT_EQ(mnt_st.st_ino, src_st.st_ino);
}

// unlinked-opath-file
TEST_F(RemovedTest, AnUnlinkedOpathFileAnswersAsTheBackingDoes) {
  ASSERT_THAT(WriteFile(Mnt("file"), "data\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return OpathUnlinkStat(Mnt("file")); }));
  ExpectSameAsBackingOrKnownOnNfs(
      Suite().ref.unlinked_file, served,
      {"F3137", kEstaleReason, "nlink=1 size=5", "ERR ESTALE"});
  ExpectGone("file");
}

// removed-cwd-ls
TEST_F(RemovedTest, ListingARemovedWorkingDirectoryAnswersAsTheBackingDoes) {
  ASSERT_THAT(Mkdir(Mnt("ls")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return RemovedCwdListing(Mnt("ls")); }));
  ExpectSameAsBacking(Suite().ref.listing, served);
  ExpectGone("ls");
}

// removed-listed-cwd: the directory was listed through dcfs first (its row
// and listing are cached), so the cached state cannot answer by accident.
TEST_F(RemovedTest, ARemovedListedWorkingDirectoryAnswersAsTheBackingDoes) {
  ASSERT_THAT(Mkdir(Mnt("listed")), IsOk());
  ASSERT_THAT(WriteFile(Mnt("listed/x")), IsOk());
  ASSERT_THAT(ListDirectory(Mnt("listed")), IsOk());
  ASSERT_THAT(syscalls::unlink(Mnt("listed/x")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return RemovedCwd(Mnt("listed")); }));
  ExpectSameAsBacking(Suite().ref.working_directory, served);
  ExpectGone("listed");
}

// unlinked-statted-file: the file was stat'ed first (its attributes are
// cached).
TEST_F(RemovedTest, AnUnlinkedStattedFileAnswersAsTheBackingDoes) {
  ASSERT_THAT(WriteFile(Mnt("statted"), "data\n"), IsOk());
  ASSERT_THAT(syscalls::stat(Mnt("statted")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return OpathUnlinkStat(Mnt("statted")); }));
  ExpectSameAsBackingOrKnownOnNfs(
      Suite().ref.unlinked_file, served,
      {"F3137", kEstaleReason, "nlink=1 size=5", "ERR ESTALE"});
  ExpectGone("statted");
}

// unlinked-open-mutate
TEST_F(RemovedTest, ChangingAnUnlinkedOpenFileAnswersAsTheBackingDoes) {
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return UnlinkedMutate(Mnt("umut")); }));
  ExpectSameAsBacking(Suite().ref.unlinked_mutation, served);
  ExpectGone("umut");
}

// unlinked-open-mutate-statted: with the attributes cached first.
TEST_F(RemovedTest, ChangingAnUnlinkedStattedFileAnswersAsTheBackingDoes) {
  ASSERT_THAT(WriteFile(Mnt("umut2"), "x\n"), IsOk());
  ASSERT_THAT(syscalls::stat(Mnt("umut2")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return UnlinkedMutate(Mnt("umut2")); }));
  ExpectSameAsBacking(Suite().ref.unlinked_mutation, served);
  ExpectGone("umut2");
}

// unlinked-opath-mutate
TEST_F(RemovedTest, ChangingAnUnlinkedOpathFileAnswersAsTheBackingDoes) {
  ASSERT_OK_AND_ASSIGN(std::string served, InChild([] {
                         return OpathUnlinkedMutate(Mnt("omut"));
                       }));
  ExpectSameAsBackingOrKnownOnNfs(
      Suite().ref.opath_mutation, served,
      {"F3137", kEstaleReason,
       "opath truncate=ok chmod=ok chown=ok utimens=ok setxattr=ok "
       "getxattr=v2 removexattr=ok reopen=ok write=ok read=Jell fsync=ok "
       "stat=size:4,mode:100640,uid:1000,gid:1000,nlink:1",
       "opath truncate=ESTALE chmod=ESTALE chown=ESTALE utimens=ESTALE "
       "setxattr=ESTALE getxattr=ESTALE removexattr=ESTALE reopen=ESTALE "
       "stat=ESTALE"});
  ExpectGone("omut");
}

// removed-cwd-mutate
TEST_F(RemovedTest, ChangingARemovedWorkingDirectoryAnswersAsTheBackingDoes) {
  ASSERT_THAT(Mkdir(Mnt("cmut")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return RemovedCwdMutate(Mnt("cmut")); }));
  ExpectSameAsBacking(Suite().ref.working_directory_mutation, served);
  ExpectGone("cmut");
}

// removed-cwd-mutate-listed: with the directory listed first.
TEST_F(RemovedTest, ChangingARemovedListedWorkingDirectoryAnswersLikewise) {
  ASSERT_THAT(Mkdir(Mnt("cmut2")), IsOk());
  ASSERT_THAT(ListDirectory(Mnt("cmut2")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served,
                       InChild([] { return RemovedCwdMutate(Mnt("cmut2")); }));
  ExpectSameAsBacking(Suite().ref.working_directory_mutation, served);
  ExpectGone("cmut2");
}

// still-serving: after the removals, a change through dcfs still reaches the
// backing filesystem.
TEST_F(RemovedTest, ATreeKeepsServingAfterTheRemovals) {
  ASSERT_THAT(Mkdir(Mnt("after")), IsOk());
  EXPECT_THAT(syscalls::stat(Src("after")), IsOk());
}

// lookup-counts: dcfs counts the kernel's lookups to know when the last
// reference to a removed object is gone, and logs a FORGET of more lookups
// than it counted as an error. The lookup of a name the daemon has not seen
// is the last request, and the daemon reads the forgets queued before it first
// when the pending list holds nothing else (fs/fuse/dev.c:1598-1603 (Linux
// v7.3-rc7): forget_pending, then `list_empty(&fiq->pending)`). The test is
// the only client of the mount, so the list is empty; the log is read after
// the lookup's answer, which is served after the forgets.
TEST_F(RemovedTest, TheKernelNeverForgetsMoreLookupsThanDcfsCounted) {
  ASSERT_THAT(Mkdir(Mnt("tree")), IsOk());
  ASSERT_THAT(Mkdir(Mnt("tree/a")), IsOk());
  ASSERT_THAT(Mkdir(Mnt("tree/a/b")), IsOk());
  ASSERT_THAT(WriteFile(Mnt("tree/a/f1")), IsOk());
  ASSERT_THAT(WriteFile(Mnt("tree/a/b/f2")), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, Mnt("tree/a/f1"), DirFd::kCwd,
                            Mnt("tree/a/b/f1link"), 0),
              IsOk());
  ASSERT_THAT(BackingSymlinkat("f1", DirFd::kCwd, Mnt("tree/a/sym")), IsOk());
  ASSERT_THAT(Snapshot(kMnt), IsOk());
  ASSERT_THAT(DropCaches(), IsOk());
  ASSERT_THAT(Snapshot(kMnt), IsOk());
  ASSERT_THAT(DropCaches(), IsOk());
  EXPECT_THAT(syscalls::stat(Mnt("never-seen")),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(std::string log, Suite().mount->Log());
  EXPECT_THAT(log, Not(::testing::HasSubstr("lookups of nodeid")));
}

// F1628, red until dcfs holds nothing of a file it removes: on an NFS backing
// a file the daemon still has open when it unlinks it is not removed but
// renamed to .nfsXXXX (a silly rename), and the REMOVE follows when the last
// descriptor is closed, so the directory is not empty at once and the name is
// not gone from the server. The client counts its silly renames
// (kernel_facts_nfs.h), and one made while dcfs unlinks a file closed
// through dcfs, whose RELEASE the daemon has ended, is dcfs's own descriptor
// (HoldUntilForget: a mapping may still store after the close). The count of
// the mount must not move. Only an NFS backing has the count: on another
// the cases skip.
void ExpectNoSillyRenameBy(
    std::string_view name,
    absl::FunctionRef<absl::Status(const std::string &)> make) {
  if (!BackingIsNfs()) {
    GTEST_SKIP() << "only the NFS client counts silly renames";
  }
  std::string mount_point = TestTmp();
  ASSERT_OK_AND_ASSIGN(pid_t pid, Suite().mount->Running());
  ASSERT_THAT(make(Mnt(name)), IsOk());
  ASSERT_THAT(WaitForReleases({.counters = Suite().counters,
                               .mount = std::string(kMnt),
                               .pid = pid}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, SillyRenames(mount_point));
  ASSERT_THAT(syscalls::unlink(Mnt(name)), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t after, SillyRenames(mount_point));
  EXPECT_EQ(after - before, 0u)
      << name << ": dcfs unlinked a closed file it held a descriptor of";
}

TEST_F(RemovedTest, AWrittenClosedFileIsUnlinkedWithNoSillyRename) {
  ExpectNoSillyRenameBy("silly_written", [](const std::string &path) {
    return WriteFile(path, "data\n");
  });
}

TEST_F(RemovedTest, ACreatedClosedFileIsUnlinkedWithNoSillyRename) {
  ExpectNoSillyRenameBy("silly_created", [](const std::string &path) {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_EXCL, 0644));
    return absl::OkStatus();
  });
}

TEST_F(RemovedTest, AReadClosedFileIsUnlinkedWithNoSillyRename) {
  ExpectNoSillyRenameBy("silly_read", [](const std::string &path) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, path, O_RDONLY, 0));
    char buf[kTextBufBytes];
    return BackingPread(fd, buf, sizeof(buf), 0).status();
  });
}

}  // namespace
}  // namespace dcfs
