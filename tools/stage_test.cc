// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the staging (tools/stage.h) over a fake runfiles tree, as an
// ordinary user: what the launcher does as root is the steps `credentials` and
// `chown` stand for, made here as the user the test is.
#include "tools/stage.h"

#include <bits/types/sigset_t.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/resource.h>
#include <sys/stat.h>

// WIFEXITED, WEXITSTATUS: misc-include-cleaner attributes the POSIX macros to
// this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

// sigemptyset(3), sigaddset(3) and the SIG* names: misc-include-cleaner
// attributes them to this C header, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

// chosen: the usual modes, rw-r--r-- and rwxr-xr-x.
constexpr mode_t kFileMode = 0644;
constexpr mode_t kExecutableMode = 0755;
// chosen: what a copy of a file is given, r--r--r-- or r-xr-xr-x, and the mode
// bits that st_mode carries beyond the file type.
constexpr mode_t kReadOnlyMode = 0444;
constexpr mode_t kReadOnlyExecutableMode = 0555;
constexpr mode_t kModeBits = 07777;
// chosen: a directory its user may read but not write.
constexpr mode_t kFrozenDirectoryMode = 0555;

// The files of the fake tree that are files (data.txt, tool, inner.txt and
// elsewhere/file.txt), and the exit code the probe is asked for.
constexpr int kFiles = 4;
// The symlinks of the fake tree that reach nothing: dangling, selfloop and
// throughfile.
constexpr int kUnreachableLinks = 3;
constexpr int kProbeExit = 5;
// chosen: how much more "some" and "full" the fake pressure shows at each look.
constexpr int64_t kSomeStepUs = 100;
constexpr int64_t kFullStepUs = 40;
// chosen: rwxr-xr-x, the mode of the fake namespace's directories.
constexpr mode_t kStoreDirectoryMode = 0755;
// chosen: any step that shows in the milliseconds a line says.
constexpr int kClockStepMilliseconds = 250;
// The bytes of the four files of the tree above: data, tool, inner and far.
constexpr int kFileBytes = 4 + 4 + 5 + 3;
// "stage." and the six characters mkdtemp adds: what a root's name has beside
// its padding.
constexpr size_t kRootNameBytes = 12;

constexpr std::string_view kProbe = "tools/stage_probe";

absl::Status Write(const std::string &path, std::string_view text,
                   mode_t mode = kFileMode) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, mode));
  RETURN_IF_ERROR(BackingFchmod(fd, mode));
  return BackingWrite(fd, text.data(), text.size()).status();
}

// A directory of the test's own, with a fake runfiles tree in it:
//   <dir>/bazel-out/k8-fastbuild/bin/pkg/t.runfiles/_main/{data.txt, tool,
//   sub/inner.txt, linked -> <dir>/elsewhere, dangling -> nowhere,
//   selfloop -> selfloop, throughfile -> data.txt/inside}
// and, in <dir>/elsewhere, file.txt.
class StageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        std::string made,
        MakeTempDirectory(RequiredVariable("TEST_TMPDIR"), "stage"));
    dir_ = made;
    std::string bin = dir_ + "/bazel-out/k8-fastbuild/bin/pkg";
    runfiles_ = bin + "/t.runfiles";
    workspace_ = runfiles_ + "/_main";
    for (const std::string &path :
         {dir_ + "/bazel-out", dir_ + "/bazel-out/k8-fastbuild",
          dir_ + "/bazel-out/k8-fastbuild/bin", bin, runfiles_, workspace_,
          workspace_ + "/sub", dir_ + "/elsewhere", dir_ + "/parent"}) {
      ASSERT_THAT(MakeDirectory(path), IsOk());
    }
    ASSERT_THAT(Write(workspace_ + "/data.txt", "data"), IsOk());
    ASSERT_THAT(Write(workspace_ + "/tool", "tool", kExecutableMode), IsOk());
    ASSERT_THAT(Write(workspace_ + "/sub/inner.txt", "inner"), IsOk());
    ASSERT_THAT(Write(dir_ + "/elsewhere/file.txt", "far"), IsOk());
    ASSERT_THAT(syscalls::symlink(dir_ + "/elsewhere", workspace_ + "/linked"),
                IsOk());
    ASSERT_THAT(syscalls::symlink("nowhere", workspace_ + "/dangling"), IsOk());
    ASSERT_THAT(syscalls::symlink("selfloop", workspace_ + "/selfloop"),
                IsOk());
    ASSERT_THAT(
        syscalls::symlink("data.txt/inside", workspace_ + "/throughfile"),
        IsOk());
  }
  void TearDown() override { RemoveAll(dir_); }

  std::string parent() const { return dir_ + "/parent"; }

  // The names Stage left below `parent()`: none, or its root.
  std::vector<std::string> Left() {
    absl::StatusOr<std::vector<std::string>> names = ListDirectory(parent());
    EXPECT_THAT(names, IsOk());
    return names.value_or(std::vector<std::string>{});
  }

  std::string dir_;
  std::string runfiles_;
  std::string workspace_;
};

// The real operations, with what a test makes of them: counted, one of them
// failed (`fail_at`, the number of the call that is), a link refused as one
// across file systems is (EXDEV), a second copy that fails, a chown
// that is only recorded, a run that does not start a program, and the stat of
// some paths altered.
class FakeOperations : public StageOperations {
 public:
  // What a Stat of `path` is given: its owner, group, mode and device.
  struct Patch {
    uid_t uid;
    gid_t gid;
    mode_t mode;
    dev_t device;
  };

  int fail_at = 0;            // the call that fails with EIO (0: none)
  bool no_link = false;       // a link fails with EXDEV
  int copy_error = 0;         // the second copy fails with this errno
  bool run_for_real = true;   // else Run answers exit status 0
  bool fail_removal = false;  // every unlink fails with EIO
  bool fail_chmod = false;    // every chmod of a path fails with EIO
  bool fail_run = false;      // Run fails with EAGAIN, as a fork may
  absl::btree_map<std::string, Patch> patches;
  // The directory of this name, when opened, shows another owner (else another
  // device) to StatOpen: one that was moved in from elsewhere.
  std::string foreign_name;
  bool foreign_owner = false;
  // Called with the path of each file examined, after it was: a test's way to
  // change what was just seen, as another process could.
  mutable absl::AnyInvocable<void(std::string_view)> after_stat;

  // Whether the failing call has happened.
  bool failed() const { return failed_; }
  // The name of the step that failed ("link", "stat", ...).
  const std::string &failed_step() const { return failed_step_; }
  // The names StatAt was asked of, in order.
  const std::vector<std::string> &examined() const { return examined_; }
  // Which chmod, counting from 1, was the one that failed (0: none did).
  int failed_chmod() const { return failed_chmod_; }
  const std::vector<std::string> &chowned() const { return chowned_; }
  const std::vector<std::string> &run() const { return run_; }
  // The namespace the launcher asks for: with `namespace_error` set it cannot
  // be had (EPERM, the text names the step); else a directory of this name
  // below `namespace_base` stands for the tmpfs, with the store's directory in
  // it, and the bind mount is not made (the farm only names paths below it).
  // By default none can be: a unit test must not put its own process in a
  // namespace (stage_main_test does, in a guest).
  std::string namespace_error = "no namespace in a unit test";
  std::string namespace_base;
  bool fail_leave = false;  // LeaveNamespace fails with EBUSY
  const std::vector<std::string> &entered() const { return entered_; }
  const std::vector<std::string> &left() const { return left_; }
  std::string Host() const override { return "host fake, boot 1234"; }
  // Whether /proc/pressure/io can be read, and what it says: each reading is
  // 100 us of "some" and 40 us of "full" more than the last.
  bool pressure_readable = false;
  std::optional<IoPressure> Pressure() const override {
    if (!pressure_readable) return std::nullopt;
    pressure_.some_us += kSomeStepUs;
    pressure_.full_us += kFullStepUs;
    return pressure_;
  }
  // The lines the launcher said, in order.
  const std::vector<std::string> &said() const { return said_; }

  absl::StatusOr<struct stat> Stat(std::string_view path,
                                   int flags) const override {
    if (Fails("stat")) return ErrnoToStatus(EIO, "stat");
    ASSIGN_OR_RETURN(struct stat st, StageOperations::Stat(path, flags));
    auto found = patches.find(std::string(path));
    if (found != patches.end()) {
      st.st_uid = found->second.uid;
      st.st_gid = found->second.gid;
      st.st_mode = (st.st_mode & ~kModeBits) | found->second.mode;
      st.st_dev = found->second.device;
    }
    return st;
  }
  absl::StatusOr<std::string> RealPath(std::string_view path) const override {
    if (Fails("realpath")) return ErrnoToStatus(EIO, "realpath");
    return StageOperations::RealPath(path);
  }
  absl::StatusOr<std::string> MakeTemporaryDirectory(
      std::string_view pattern) const override {
    if (Fails("mkdtemp")) return ErrnoToStatus(EIO, "mkdtemp");
    return StageOperations::MakeTemporaryDirectory(pattern);
  }
  absl::Status MakeDirectory(std::string_view path,
                             mode_t mode) const override {
    if (Fails("mkdir")) return ErrnoToStatus(EIO, "mkdir");
    return StageOperations::MakeDirectory(path, mode);
  }
  absl::StatusOr<std::vector<std::string>> List(
      std::string_view path) const override {
    if (Fails("list")) return ErrnoToStatus(EIO, "list");
    return StageOperations::List(path);
  }
  absl::StatusOr<std::string> ReadLink(std::string_view path) const override {
    if (Fails("readlink")) return ErrnoToStatus(EIO, "readlink");
    return StageOperations::ReadLink(path);
  }
  absl::Status SymLink(std::string_view target,
                       std::string_view path) const override {
    if (Fails("symlink")) return ErrnoToStatus(EIO, "symlink");
    return StageOperations::SymLink(target, path);
  }
  absl::Status Link(std::string_view from, std::string_view to) const override {
    if (Fails("link")) return ErrnoToStatus(EIO, "link");
    if (no_link) return ErrnoToStatus(EXDEV, "link");
    return StageOperations::Link(from, to);
  }
  absl::StatusOr<FileDescriptor> Open(std::string_view path, int flags,
                                      mode_t mode) const override {
    if (Fails("open")) return ErrnoToStatus(EIO, "open");
    return StageOperations::Open(path, flags, mode);
  }
  absl::Status Copy(const FileDescriptor &from,
                    const FileDescriptor &to) const override {
    if (Fails("copy")) return ErrnoToStatus(EIO, "copy");
    if (++copies_ == 2 && copy_error != 0) {
      return ErrnoToStatus(copy_error, "copy");
    }
    return StageOperations::Copy(from, to);
  }
  absl::Status SetMode(const FileDescriptor &file, mode_t mode) const override {
    if (Fails("fchmod")) return ErrnoToStatus(EIO, "fchmod");
    return StageOperations::SetMode(file, mode);
  }
  absl::Status SetModeOf(std::string_view path, mode_t mode) const override {
    bool injected = Fails("chmod");
    ++chmods_;
    if (injected) failed_chmod_ = chmods_;
    if (injected || fail_chmod) return ErrnoToStatus(EIO, "chmod");
    return StageOperations::SetModeOf(path, mode);
  }
  absl::Status Chown(std::string_view path, uid_t, gid_t) const override {
    if (Fails("chown")) return ErrnoToStatus(EIO, "chown");
    chowned_.emplace_back(path);
    return absl::OkStatus();
  }
  absl::StatusOr<FileDescriptor> OpenDirectory(
      DirFd parent, std::string_view name) const override {
    if (Fails("opendir")) return ErrnoToStatus(EIO, "opendir");
    ASSIGN_OR_RETURN(FileDescriptor dir,
                     StageOperations::OpenDirectory(parent, name));
    if (name == foreign_name) {
      ASSIGN_OR_RETURN(struct stat st, StageOperations::StatOpen(dir));
      foreign_inode_ = st.st_ino;
    }
    return dir;
  }
  absl::StatusOr<struct stat> StatOpen(
      const FileDescriptor &dir) const override {
    if (Fails("fstat")) return ErrnoToStatus(EIO, "fstat");
    ASSIGN_OR_RETURN(struct stat st, StageOperations::StatOpen(dir));
    if (st.st_ino == foreign_inode_) {
      if (foreign_owner) {
        st.st_uid += 1;
      } else {
        st.st_dev += 1;
      }
    }
    return st;
  }
  absl::StatusOr<struct stat> StatAt(DirFd parent,
                                     std::string_view name) const override {
    if (Fails("statat")) return ErrnoToStatus(EIO, "statat");
    ASSIGN_OR_RETURN(struct stat st, StageOperations::StatAt(parent, name));
    examined_.emplace_back(name);
    if (after_stat) after_stat(name);
    return st;
  }
  absl::StatusOr<std::vector<std::string>> ListOpen(
      const FileDescriptor &dir) const override {
    if (Fails("listopen")) return ErrnoToStatus(EIO, "listopen");
    return StageOperations::ListOpen(dir);
  }
  absl::Status SetDirectoryMode(const FileDescriptor &dir,
                                mode_t mode) const override {
    bool injected = Fails("chmod");
    ++chmods_;
    if (injected) failed_chmod_ = chmods_;
    if (injected || fail_chmod) return ErrnoToStatus(EIO, "chmod");
    return StageOperations::SetDirectoryMode(dir, mode);
  }
  absl::Status RemoveAt(DirFd parent, std::string_view name,
                        int flags) const override {
    if (Fails("unlink") || fail_removal) return ErrnoToStatus(EIO, "unlink");
    return StageOperations::RemoveAt(parent, name, flags);
  }
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> Environment()
      const override {
    if (Fails("environment")) return ErrnoToStatus(EIO, "environment");
    return StageOperations::Environment();
  }
  absl::StatusOr<NamespaceRoot> EnterNamespace(
      std::string_view execroot) const override {
    entered_.emplace_back(execroot);
    if (!namespace_error.empty()) {
      return ErrnoToStatus(EPERM, namespace_error);
    }
    ASSIGN_OR_RETURN(std::string root, MakeTemporaryDirectory(absl::StrCat(
                                           namespace_base, "/ns.XXXXXX")));
    NamespaceRoot made;
    made.root = root;
    made.store = absl::StrCat(root, "/execroot/_main");
    absl::Status dirs =
        MakeDirectory(absl::StrCat(root, "/execroot"), kStoreDirectoryMode);
    if (dirs.ok()) dirs = MakeDirectory(made.store, kStoreDirectoryMode);
    if (!dirs.ok()) {
      RemoveTree(root, StageOperations()).IgnoreError();
      return dirs;
    }
    return made;
  }
  absl::Status LeaveNamespace(const NamespaceRoot &root) const override {
    left_.push_back(root.root);
    if (fail_leave) return ErrnoToStatus(EBUSY, "umount2");
    return RemoveTree(root.root, *this);
  }
  // A clock that is 250 ms later at each look, so that what a line says of
  // the time is the same on every run.
  absl::Time Now() const override {
    absl::Time now = clock_;
    clock_ += absl::Milliseconds(kClockStepMilliseconds);
    return now;
  }
  void Say(std::string_view line) const override { said_.emplace_back(line); }
  absl::StatusOr<ProgramRun> Run(std::string_view path,
                                 std::span<const std::string> argv,
                                 const ProgramSetting &setting) const override {
    if (Fails("run")) return ErrnoToStatus(EIO, "run");
    if (fail_run) return ErrnoToStatus(EAGAIN, "run");
    run_.emplace_back(setting.directory.empty() ? path : setting.directory);
    if (run_for_real) return StageOperations::Run(path, argv, setting);
    return ProgramRun{};
  }

 private:
  // Counts the call; whether it is the one to fail.
  bool Fails(std::string_view step) const {
    if (++calls_ != fail_at) return false;
    failed_ = true;
    failed_step_ = step;
    return true;
  }

  mutable int calls_ = 0;
  mutable bool failed_ = false;
  mutable std::string failed_step_;
  mutable int copies_ = 0;
  mutable ino_t foreign_inode_ = 0;
  mutable std::vector<std::string> examined_;
  mutable int chmods_ = 0;
  mutable int failed_chmod_ = 0;
  mutable std::vector<std::string> chowned_;
  mutable std::vector<std::string> run_;
  mutable std::vector<std::string> said_;
  mutable IoPressure pressure_ = {.some_us = 0, .full_us = 0};
  mutable std::vector<std::string> entered_;
  mutable std::vector<std::string> left_;
  mutable absl::Time clock_ = absl::UnixEpoch();
};

TEST_F(StageTest, EachFileIsAnAbsoluteLinkToAHardLinkOfTheFile) {
  ASSERT_OK_AND_ASSIGN(Staged staged,
                       Stage(runfiles_, parent(), StageOperations()));
  std::string farm_file = staged.runfiles + "/_main/data.txt";
  ASSERT_OK_AND_ASSIGN(struct stat link, BackingFstatat(DirFd::Cwd(), farm_file,
                                                        AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISLNK(link.st_mode));
  absl::FixedArray<char> target(PATH_MAX);
  ASSERT_OK_AND_ASSIGN(
      size_t size,
      BackingReadlinkat(DirFd::Cwd(), farm_file, target.data(), target.size()));
  std::string where(target.data(), size);
  EXPECT_THAT(where, StartsWith(staged.root + "/execroot/_main/"));
  EXPECT_THAT(staged.runfiles,
              StartsWith(staged.root + "/sandbox/processwrapper-sandbox/"));
  // The link's target is the original's own inode.
  ASSERT_OK_AND_ASSIGN(struct stat original,
                       BackingFstatat(DirFd::Cwd(), workspace_ + "/data.txt"));
  ASSERT_OK_AND_ASSIGN(struct stat through,
                       BackingFstatat(DirFd::Cwd(), farm_file));
  EXPECT_EQ(through.st_ino, original.st_ino);
  EXPECT_EQ(through.st_dev, original.st_dev);
  EXPECT_EQ(staged.counts.copied, 0);
  EXPECT_EQ(staged.counts.linked, kFiles);
}

// CI's sandbox is made by the user that runs the test (measured, F1612), so a
// test may write in the directories of its runfiles tree, the one it runs in
// included; the store's directories and files are not the test's.
TEST_F(StageTest, EachDirectoryOfTheFarmIsTheOwnersAndNothingElseIs) {
  FakeOperations operations;
  ASSERT_OK_AND_ASSIGN(
      Staged staged,
      Stage(runfiles_, parent(), operations,
            ChildCredentials{.uid = kCiUser.uid, .gid = kCiUser.gid}));
  EXPECT_THAT(
      operations.chowned(),
      ::testing::UnorderedElementsAre(
          staged.runfiles, staged.runfiles + "/_main",
          staged.runfiles + "/_main/sub", staged.runfiles + "/_main/linked"));
  FakeOperations unowned;
  ASSERT_THAT(Stage(runfiles_, parent(), unowned, std::nullopt), IsOk());
  EXPECT_THAT(unowned.chowned(), IsEmpty());
}

TEST_F(StageTest, ASymlinkToADirectoryIsADirectoryOfTheFarm) {
  ASSERT_OK_AND_ASSIGN(Staged staged,
                       Stage(runfiles_, parent(), StageOperations()));
  ASSERT_OK_AND_ASSIGN(
      struct stat dir,
      BackingFstatat(DirFd::Cwd(), staged.runfiles + "/_main/linked",
                     AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISDIR(dir.st_mode));
  ASSERT_OK_AND_ASSIGN(
      std::string text,
      ReadFileToString(staged.runfiles + "/_main/linked/file.txt"));
  EXPECT_EQ(text, "far");
}

// A link to nothing, to itself (ELOOP) and through a file (ENOTDIR) is a link
// whose target cannot be reached; each stays as it was.
TEST_F(StageTest, ASymlinkThatReachesNothingStaysAsItWas) {
  ASSERT_OK_AND_ASSIGN(Staged staged,
                       Stage(runfiles_, parent(), StageOperations()));
  for (const auto &[name, where] :
       {std::pair<std::string_view, std::string_view>{"dangling", "nowhere"},
        {"selfloop", "selfloop"},
        {"throughfile", "data.txt/inside"}}) {
    absl::FixedArray<char> target(PATH_MAX);
    ASSERT_OK_AND_ASSIGN(
        size_t size,
        BackingReadlinkat(DirFd::Cwd(),
                          absl::StrCat(staged.runfiles, "/_main/", name),
                          target.data(), target.size()));
    EXPECT_EQ(std::string(target.data(), size), where) << name;
  }
  EXPECT_EQ(staged.counts.symlinks, kUnreachableLinks);
}

TEST_F(StageTest, ASymlinkBackToAnAncestorIsRefusedAndLeavesNothing) {
  ASSERT_THAT(syscalls::symlink("..", workspace_ + "/sub/loop"), IsOk());
  absl::StatusOr<Staged> staged = Stage(runfiles_, parent(), StageOperations());
  ASSERT_FALSE(staged.ok());
  EXPECT_THAT(staged.status().ToString(),
              HasSubstr("is its own ancestor (a symlink loop); fix: remove the "
                        "loop from the test's data; see tools/README.md"));
  EXPECT_THAT(Left(), IsEmpty());
}

TEST_F(StageTest, AFileThatIsNeitherFileNorDirectoryIsRefused) {
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), workspace_ + "/fifo",
                             S_IFIFO | kFileMode, 0),
              IsOk());
  absl::StatusOr<Staged> staged = Stage(runfiles_, parent(), StageOperations());
  ASSERT_FALSE(staged.ok());
  EXPECT_THAT(
      staged.status().ToString(),
      HasSubstr("is neither a file nor a directory; fix: leave it out"));
  EXPECT_THAT(Left(), IsEmpty());
}

TEST_F(StageTest, ARootIsAsLongAsCisWhenTheParentLeavesRoom) {
  ASSERT_OK_AND_ASSIGN(Staged staged,
                       Stage(runfiles_, parent(), StageOperations()));
  if (parent().size() + 1 + kRootNameBytes <= kCiRootBytes) {
    EXPECT_EQ(staged.root.size(), kCiRootBytes);
  }
  // The test's own directory may be too long for that: a short one is not.
  ASSERT_OK_AND_ASSIGN(std::string shorter,
                       syscalls::mkdtemp("/tmp/stageXXXXXX"));
  ASSERT_OK_AND_ASSIGN(Staged short_staged,
                       Stage(runfiles_, shorter, StageOperations()));
  EXPECT_EQ(short_staged.root.size(), kCiRootBytes);
  EXPECT_THAT(short_staged.root, StartsWith(shorter + "/stage._"));
  RemoveAll(shorter);
}

TEST_F(StageTest, ALongParentGetsARootWithNoPadding) {
  std::string deep = dir_ + "/" + std::string(kCiRootBytes, 'd');
  ASSERT_THAT(MakeDirectory(deep), IsOk());
  ASSERT_OK_AND_ASSIGN(Staged staged,
                       Stage(runfiles_, deep, StageOperations()));
  EXPECT_EQ(staged.root.size(), deep.size() + 1 + kRootNameBytes);
}

TEST_F(StageTest, TwoStagesNeverShareARoot) {
  ASSERT_OK_AND_ASSIGN(Staged first,
                       Stage(runfiles_, parent(), StageOperations()));
  ASSERT_OK_AND_ASSIGN(Staged second,
                       Stage(runfiles_, parent(), StageOperations()));
  EXPECT_NE(first.root, second.root);
}

TEST_F(StageTest, AFileThatCannotBeLinkedIsCopiedReadOnly) {
  FakeOperations operations;
  operations.no_link = true;
  ASSERT_OK_AND_ASSIGN(Staged staged, Stage(runfiles_, parent(), operations));
  EXPECT_EQ(staged.counts.copied, kFiles);
  EXPECT_EQ(staged.counts.linked, 0);
  ASSERT_OK_AND_ASSIGN(
      struct stat data,
      BackingFstatat(DirFd::Cwd(), staged.runfiles + "/_main/data.txt"));
  ASSERT_OK_AND_ASSIGN(
      struct stat tool,
      BackingFstatat(DirFd::Cwd(), staged.runfiles + "/_main/tool"));
  EXPECT_EQ(data.st_mode & kModeBits, kReadOnlyMode);
  EXPECT_EQ(tool.st_mode & kModeBits, kReadOnlyExecutableMode);
  ASSERT_OK_AND_ASSIGN(struct stat original,
                       BackingFstatat(DirFd::Cwd(), workspace_ + "/data.txt"));
  EXPECT_NE(data.st_ino, original.st_ino);
  ASSERT_OK_AND_ASSIGN(std::string text,
                       ReadFileToString(staged.runfiles + "/_main/data.txt"));
  EXPECT_EQ(text, "data");
  // The original is as it was: the copy's mode is not its.
  EXPECT_EQ(original.st_mode & kModeBits, kFileMode);
}

TEST_F(StageTest, ACopyThatFailsMidwayLeavesNothingBehind) {
  FakeOperations operations;
  operations.no_link = true;
  operations.copy_error = ENOSPC;
  absl::StatusOr<Staged> staged = Stage(runfiles_, parent(), operations);
  ASSERT_FALSE(staged.ok());
  EXPECT_EQ(StatusToErrno(staged.status()), ENOSPC);
  EXPECT_THAT(Left(), IsEmpty());
}

// A tree that cannot be built and cannot be removed either says both: the
// step that failed, and that the tree stays.
TEST_F(StageTest, AStagingThatFailsAndCannotBeRemovedSaysTheTreeStays) {
  FakeOperations operations;
  operations.no_link = true;
  operations.copy_error = ENOSPC;
  operations.fail_removal = true;
  absl::StatusOr<Staged> staged = Stage(runfiles_, parent(), operations);
  ASSERT_FALSE(staged.ok());
  EXPECT_EQ(StatusToErrno(staged.status()), ENOSPC);
  EXPECT_THAT(staged.status().ToString(), HasSubstr("the staged tree stays"));
  EXPECT_THAT(Left(), ::testing::SizeIs(1));
}

// The same for the root's own mode, the first step after the root is made.
TEST_F(StageTest, ARootWhoseModeCannotBeSetAndCannotBeRemovedSaysSo) {
  FakeOperations operations;
  operations.fail_chmod = true;
  operations.fail_removal = true;
  absl::StatusOr<Staged> staged = Stage(runfiles_, parent(), operations);
  ASSERT_FALSE(staged.ok());
  EXPECT_THAT(staged.status().ToString(), HasSubstr("chmod"));
  EXPECT_THAT(staged.status().ToString(), HasSubstr("the staged tree stays"));
}

// A mode that cannot be set on a directory of ours matters only if the
// removal then fails: the tree is gone, and nothing is said of it.
TEST_F(StageTest, AModeThatCannotBeSetDoesNotKeepATreeThatIsRemoved) {
  FakeOperations operations;
  operations.fail_chmod = true;
  absl::StatusOr<Staged> staged = Stage(runfiles_, parent(), operations);
  ASSERT_FALSE(staged.ok());
  EXPECT_THAT(staged.status().ToString(), Not(HasSubstr("stays")));
  EXPECT_THAT(Left(), IsEmpty());
  ASSERT_THAT(MakeDirectory(dir_ + "/plain"), IsOk());
  EXPECT_THAT(RemoveTree(dir_ + "/plain", operations), IsOk());
  EXPECT_FALSE(
      BackingFstatat(DirFd::Cwd(), dir_ + "/plain", AT_SYMLINK_NOFOLLOW).ok());
}

TEST_F(StageTest, ATreeWithReadOnlyDirectoriesIsRemoved) {
  std::string top = dir_ + "/frozen";
  ASSERT_THAT(MakeDirectory(top), IsOk());
  ASSERT_THAT(MakeDirectory(top + "/inner"), IsOk());
  ASSERT_THAT(Write(top + "/inner/file", "x", kReadOnlyMode), IsOk());
  ASSERT_THAT(syscalls::chmod(top + "/inner", kFrozenDirectoryMode), IsOk());
  ASSERT_THAT(syscalls::chmod(top, kFrozenDirectoryMode), IsOk());
  EXPECT_THAT(RemoveTree(top, StageOperations()), IsOk());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), top, AT_SYMLINK_NOFOLLOW).ok());
}

// A directory that another process replaces by a symlink after it was seen to
// be a directory is not followed: what the symlink points to is untouched, and
// the symlink is what is removed.
TEST_F(StageTest, ADirectoryReplacedByASymlinkWhileRemovingIsNotFollowed) {
  constexpr mode_t kVictimMode = kReadOnlyMode;
  std::string tree = dir_ + "/doomed";
  std::string victim = dir_ + "/victim";
  ASSERT_THAT(MakeDirectory(tree), IsOk());
  ASSERT_THAT(MakeDirectory(tree + "/swapped"), IsOk());
  ASSERT_THAT(MakeDirectory(victim), IsOk());
  ASSERT_THAT(Write(victim + "/file", "keep", kVictimMode), IsOk());
  ASSERT_THAT(syscalls::chmod(victim, kFrozenDirectoryMode), IsOk());
  FakeOperations operations;
  operations.after_stat = [&](std::string_view name) {
    // Once: after the swap, the entry is a symlink and no longer a directory.
    absl::StatusOr<struct stat> now =
        BackingFstatat(DirFd::Cwd(), tree + "/swapped", AT_SYMLINK_NOFOLLOW);
    if (name != "swapped" || !now.ok() || !S_ISDIR(now->st_mode)) return;
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), tree + "/swapped", AT_REMOVEDIR),
                IsOk());
    EXPECT_THAT(syscalls::symlink(victim, tree + "/swapped"), IsOk());
  };
  EXPECT_THAT(RemoveTree(tree, operations), IsOk());
  EXPECT_THAT(operations.examined(), ::testing::Contains("swapped"));
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), tree, AT_SYMLINK_NOFOLLOW).ok());
  ASSERT_OK_AND_ASSIGN(struct stat dir, BackingFstatat(DirFd::Cwd(), victim));
  EXPECT_EQ(dir.st_mode & kModeBits, kFrozenDirectoryMode);
  ASSERT_OK_AND_ASSIGN(struct stat file,
                       BackingFstatat(DirFd::Cwd(), victim + "/file"));
  EXPECT_EQ(file.st_mode & kModeBits, kVictimMode);
  ASSERT_THAT(syscalls::chmod(victim, kExecutableMode), IsOk());
}

// A directory that is not the tree's own (it was moved in from another
// device, or is another user's) is not entered, not changed and not emptied:
// it is reported, and what is around it goes.
TEST_F(StageTest, ADirectoryThatIsNotTheTreesOwnIsLeftAloneAndReported) {
  for (bool owner : {false, true}) {
    std::string tree = dir_ + "/doomed";
    std::string foreign = tree + "/foreign";
    ASSERT_THAT(MakeDirectory(tree), IsOk());
    ASSERT_THAT(MakeDirectory(foreign), IsOk());
    ASSERT_THAT(Write(tree + "/own", "x"), IsOk());
    ASSERT_THAT(Write(foreign + "/kept", "keep", kReadOnlyMode), IsOk());
    ASSERT_THAT(syscalls::chmod(foreign, kFrozenDirectoryMode), IsOk());
    FakeOperations operations;
    operations.foreign_name = "foreign";
    operations.foreign_owner = owner;
    absl::Status removed = RemoveTree(tree, operations);
    EXPECT_FALSE(removed.ok()) << owner;
    EXPECT_THAT(removed.ToString(), HasSubstr("foreign")) << owner;
    EXPECT_THAT(removed.ToString(), HasSubstr("is not the staged tree's"))
        << owner;
    ASSERT_OK_AND_ASSIGN(struct stat dir,
                         BackingFstatat(DirFd::Cwd(), foreign));
    EXPECT_EQ(dir.st_mode & kModeBits, kFrozenDirectoryMode) << owner;
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), foreign + "/kept"), IsOk())
        << owner;
    EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), tree + "/own").ok()) << owner;
    ASSERT_THAT(syscalls::chmod(foreign, kExecutableMode), IsOk());
    RemoveAll(tree);
  }
}

// The staged user's own directories are the tree's too.
TEST_F(StageTest, ADirectoryOfTheStagedUserIsTheTreesOwn) {
  std::string tree = dir_ + "/doomed";
  ASSERT_THAT(MakeDirectory(tree), IsOk());
  ASSERT_THAT(MakeDirectory(tree + "/theirs"), IsOk());
  FakeOperations operations;
  operations.foreign_name = "theirs";
  operations.foreign_owner = true;
  EXPECT_THAT(RemoveTree(tree, operations,
                         ChildCredentials{.uid = syscalls::getuid() + 1,
                                          .gid = syscalls::getegid()}),
              IsOk());
}

// And one replaced by a file is removed as a file.
TEST_F(StageTest, ADirectoryReplacedByAFileWhileRemovingIsRemovedAsAFile) {
  std::string tree = dir_ + "/doomed";
  ASSERT_THAT(MakeDirectory(tree), IsOk());
  ASSERT_THAT(MakeDirectory(tree + "/swapped"), IsOk());
  FakeOperations operations;
  operations.after_stat = [&](std::string_view name) {
    absl::StatusOr<struct stat> now =
        BackingFstatat(DirFd::Cwd(), tree + "/swapped", AT_SYMLINK_NOFOLLOW);
    if (name != "swapped" || !now.ok() || !S_ISDIR(now->st_mode)) return;
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), tree + "/swapped", AT_REMOVEDIR),
                IsOk());
    EXPECT_THAT(Write(tree + "/swapped", "file"), IsOk());
  };
  EXPECT_THAT(RemoveTree(tree, operations), IsOk());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), tree, AT_SYMLINK_NOFOLLOW).ok());
}

// Directories nested by name, one below the other, each held open only to
// make the next: `depth` of them, with names of `width` bytes.
absl::Status Nest(const std::string &top, int depth, size_t width) {
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), top, O_RDONLY | O_DIRECTORY));
  for (int level = 0; level < depth; ++level) {
    std::string name(width, 'd');
    RETURN_IF_ERROR(BackingMkdirat(DirFd(at), name, kExecutableMode));
    ASSIGN_OR_RETURN(at,
                     BackingOpenat(DirFd(at), name, O_RDONLY | O_DIRECTORY));
  }
  return absl::OkStatus();
}

// A tree nested deeper than a path may be long is removed, as the removal
// holds no path: names of 255 bytes, twenty of them, are over PATH_MAX.
TEST_F(StageTest, ATreeDeeperThanAPathMayBeIsRemoved) {
  constexpr int kLevels = 20;
  constexpr size_t kNameBytes = 255;
  std::string top = dir_ + "/deep";
  ASSERT_THAT(MakeDirectory(top), IsOk());
  ASSERT_THAT(Nest(top, kLevels, kNameBytes), IsOk());
  ASSERT_GT(kLevels * (kNameBytes + 1), static_cast<size_t>(PATH_MAX));
  EXPECT_THAT(RemoveTree(top, StageOperations()), IsOk());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), top, AT_SYMLINK_NOFOLLOW).ok());
}

// What a test could nest without end is not followed without end: a tree
// deeper than kMaxRemovalDepth stays, with the reason.
TEST_F(StageTest, ATreeNestedWithoutEndIsNotFollowedWithoutEnd) {
  std::string top = dir_ + "/endless";
  ASSERT_THAT(MakeDirectory(top), IsOk());
  ASSERT_THAT(Nest(top, kMaxRemovalDepth + 1, 1), IsOk());
  absl::Status removed = RemoveTree(top, StageOperations());
  EXPECT_FALSE(removed.ok());
  EXPECT_THAT(removed.ToString(), HasSubstr("nested more than"));
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), top, AT_SYMLINK_NOFOLLOW), IsOk());
}

TEST_F(StageTest, RemovingWhatIsNotThereFails) {
  EXPECT_FALSE(RemoveTree(dir_ + "/not-there", StageOperations()).ok());
}

// The environment a Bazel test has, for the fake tree.
absl::flat_hash_map<std::string, std::string> TestEnvironment(
    const std::string &dir, const std::string &runfiles) {
  return {{"TEST_SRCDIR", runfiles},
          {"RUNFILES_DIR", runfiles},
          {"TEST_WORKSPACE", "_main"},
          {"TEST_TMPDIR", dir + "/parent/tmp"}};
}

// The probe's report: line `name`=value.
absl::StatusOr<std::string> Reported(const std::string &path,
                                     std::string_view name) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
  std::string key = absl::StrCat(name, "=");
  size_t at = text.find(key);
  if (at == std::string::npos) return absl::NotFoundError(key);
  size_t end = text.find('\n', at);
  return text.substr(at + key.size(), end - at - key.size());
}

class LaunchTest : public StageTest {
 protected:
  void SetUp() override {
    StageTest::SetUp();
    // The program to run: the launcher's test program, among the test's data.
    probe_ = RequiredVariable("TEST_SRCDIR") + "/_main/" + std::string(kProbe);
    ASSERT_THAT(MakeDirectory(dir_ + "/parent/tmp"), IsOk());
  }
  // Writes the real tree's own copy of the probe: Launch is given runfiles it
  // can stage the probe from.
  absl::Status AddProbe() {
    return syscalls::symlink(probe_, workspace_ + "/probe");
  }
  std::string probe_;
};

TEST_F(LaunchTest, WithoutStagingTheTestJustRuns) {
  ASSERT_THAT(AddProbe(), IsOk());
  std::string report = dir_ + "/report";
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({.argv = {probe_, report, absl::StrCat(kProbeExit)}},
             StageOperations()));
  int status = launched.wait_status;
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), kProbeExit);
  ASSERT_OK_AND_ASSIGN(std::string staged, Reported(report, "staged"));
  // The test may itself run staged (under the launcher): the test it runs
  // unstaged has only what it inherits, and sets nothing.
  EXPECT_EQ(staged, TestVariable(kStagedVariable).value_or(""));
}

TEST_F(LaunchTest, AStagedTestRunsInTheFarmWithItsVariablesRepointed) {
  ASSERT_THAT(AddProbe(), IsOk());
  std::string report = dir_ + "/report";
  LaunchRequest request = {
      .argv = {workspace_ + "/probe", report, absl::StrCat(kProbeExit)},
      .environment = TestEnvironment(dir_, runfiles_),
      .stage = true};
  ASSERT_OK_AND_ASSIGN(Launched launched, Launch(request, StageOperations()));
  int status = launched.wait_status;
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), kProbeExit);
  ASSERT_OK_AND_ASSIGN(std::string srcdir, Reported(report, "srcdir"));
  EXPECT_THAT(srcdir, StartsWith(parent()));
  EXPECT_THAT(srcdir, HasSubstr("/sandbox/processwrapper-sandbox/"));
  ASSERT_OK_AND_ASSIGN(std::string cwd, Reported(report, "cwd"));
  EXPECT_EQ(cwd, srcdir + "/_main");
  ASSERT_OK_AND_ASSIGN(std::string argv0, Reported(report, "argv0"));
  EXPECT_EQ(argv0, srcdir + "/_main/probe");
  ASSERT_OK_AND_ASSIGN(std::string staged, Reported(report, "staged"));
  EXPECT_EQ(staged, "1");
  // The tree is gone again; what the test wrote stays.
  EXPECT_THAT(Left(), ElementsAre("tmp"));
}

TEST_F(LaunchTest, ARelativeTestIsRunInTheFarmToo) {
  ASSERT_THAT(AddProbe(), IsOk());
  std::string report = dir_ + "/report";
  LaunchRequest request = {.argv = {"./probe", report},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_OK_AND_ASSIGN(Launched launched, Launch(request, StageOperations()));
  int status = launched.wait_status;
  EXPECT_EQ(status, 0);
  ASSERT_OK_AND_ASSIGN(std::string cwd, Reported(report, "cwd"));
  EXPECT_THAT(cwd, HasSubstr("/sandbox/processwrapper-sandbox/"));
}

// What the launcher says on its way, so that a run that stops has a last line:
// that it begins to stage, and what it staged as it starts the test. A test
// that is not staged is run in silence (`bazel run` goes through the launcher
// too).
TEST_F(LaunchTest, AStagedTestSaysWhereItIsWithTheTimeSinceItBegan) {
  FakeOperations operations;
  operations.run_for_real = false;
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_THAT(Launch(request, operations), IsOk());
  // Each line is that many milliseconds later than the one before (the fake
  // clock), and the last is said after the tree is removed.
  ASSERT_THAT(operations.said(), SizeIs(4));
  EXPECT_EQ(operations.said()[0],
            absl::StrCat("stage: +", kClockStepMilliseconds, " ms: staging ",
                         runfiles_, " on host fake, boot 1234"));
  EXPECT_THAT(operations.said()[1],
              StartsWith(absl::StrCat(
                  "stage: +", 2 * kClockStepMilliseconds, " ms: staged ",
                  kFiles, " files (", kFiles, " linked, 0 copied, 0 bound), ",
                  kUnreachableLinks, " symlinks, ", kFileBytes,
                  " bytes; starting ", parent(), "/stage.")));
  EXPECT_THAT(operations.said()[1], EndsWith("/probe"));
  EXPECT_EQ(operations.said()[2],
            absl::StrCat("stage: +", 3 * kClockStepMilliseconds,
                         " ms: the test ended, wait status 0"));
  EXPECT_EQ(operations.said()[3],
            absl::StrCat("stage: +", 4 * kClockStepMilliseconds,
                         " ms: removed the staged tree"));
}

TEST_F(LaunchTest, AStagingThatFailsHasSaidItBegan) {
  FakeOperations operations;
  operations.fail_at = 1;
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_FALSE(Launch(request, operations).ok());
  EXPECT_THAT(operations.said(), ElementsAre(StartsWith("stage: +")));
  EXPECT_THAT(operations.said()[0], HasSubstr(" ms: staging "));
}

TEST_F(LaunchTest, ATreeThatCannotBeRemovedIsSaidToStay) {
  FakeOperations operations;
  operations.run_for_real = false;
  operations.fail_removal = true;
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_THAT(Launch(request, operations), IsOk());
  ASSERT_THAT(operations.said(), SizeIs(4));
  EXPECT_THAT(operations.said()[3],
              ContainsRegex("ms: the staged tree stays: .*unlink"));
}

// A test the launcher could not start leaves no "ended" line, and the tree is
// still removed and said so.
TEST_F(LaunchTest, ATestThatCannotBeStartedSaysSoAndTheTreeIsRemoved) {
  FakeOperations operations;
  operations.fail_run = true;
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_FALSE(Launch(request, operations).ok());
  ASSERT_THAT(operations.said(), SizeIs(4));
  EXPECT_THAT(operations.said()[2], EndsWith(" ms: the test did not run"));
  EXPECT_THAT(operations.said()[3], EndsWith(" ms: removed the staged tree"));
}

// Where the executor's disk is the matter, each line says how long the
// processes of the container stalled on I/O since the line before (the
// pressure stall information of /proc/pressure/io, where it can be read).
TEST_F(LaunchTest, EachLineSaysTheIoPressureSinceTheLineBeforeWhereItIsRead) {
  FakeOperations operations;
  operations.run_for_real = false;
  operations.pressure_readable = true;
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_THAT(Launch(request, operations), IsOk());
  ASSERT_THAT(operations.said(), SizeIs(4));
  for (const std::string &line : operations.said()) {
    EXPECT_THAT(line,
                EndsWith(absl::StrCat(" [io stall: some ", kSomeStepUs,
                                      " us, full ", kFullStepUs, " us]")));
  }
}

TEST_F(LaunchTest, WithNoPressureToReadTheLinesSayNothingOfIt) {
  FakeOperations operations;
  operations.run_for_real = false;
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_THAT(Launch(request, operations), IsOk());
  for (const std::string &line : operations.said()) {
    EXPECT_THAT(line, Not(HasSubstr("[io")));
  }
}

// The machine is named by the node name and the boot id, or by "?" for what
// cannot be read.
TEST(HostTest, TheRealHostNamesTheNodeAndTheBoot) {
  std::string host = StageOperations().Host();
  EXPECT_THAT(host, StartsWith("host "));
  EXPECT_THAT(host, HasSubstr(", boot "));
  EXPECT_THAT(host, Not(HasSubstr("\n")));
}

TEST(PressureTest, TheTotalsOfSomeAndFullAreRead) {
  EXPECT_THAT(ParsePressure(
                  "some avg10=0.44 avg60=0.45 avg300=0.25 total=2365919420\n"
                  "full avg10=0.35 avg60=0.39 avg300=0.21 total=2118010788\n"),
              ::testing::Optional(
                  AllOf(::testing::Field(&IoPressure::some_us, 2365919420),
                        ::testing::Field(&IoPressure::full_us, 2118010788))));
}

TEST(PressureTest, WhatIsNotThePressureFileIsNotRead) {
  EXPECT_FALSE(ParsePressure("").has_value());
  EXPECT_FALSE(
      ParsePressure("some avg10=0.0 total=x\nfull total=1\n").has_value());
  EXPECT_FALSE(ParsePressure("some avg10=0.0 total=1\n").has_value());
}

// The real file is there or it is not, and a launcher that cannot read it
// says nothing of it.
TEST(PressureTest, TheRealFileIsReadOrAbsent) {
  std::optional<IoPressure> read = StageOperations().Pressure();
  EXPECT_TRUE(!read.has_value() || (read->some_us >= 0 && read->full_us >= 0));
}

TEST_F(LaunchTest, ATestThatIsNotStagedIsRunInSilence) {
  FakeOperations operations;
  operations.run_for_real = false;
  ASSERT_THAT(Launch({.argv = {"probe"}}, operations), IsOk());
  EXPECT_THAT(operations.said(), IsEmpty());
}

TEST(SayTest, ALineGoesToStandardErrorWithItsNewline) {
  testing::internal::CaptureStderr();
  StageOperations().Say("stage: hello");
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "stage: hello\n");
}

TEST(SayTest, TheClockTellsATimeAfterTheEpoch) {
  EXPECT_GT(StageOperations().Now(), absl::UnixEpoch());
}

// In a namespace the files are not linked or copied: the farm's symlinks name
// the real files of the execroot, which the namespace binds below the store
// (CI's execroot/_main), whatever the symlinks of the runfiles are.
TEST_F(LaunchTest, InANamespaceEachFileIsALinkToItsRealFileBelowTheBoundStore) {
  FakeOperations operations;
  operations.namespace_error.clear();
  operations.namespace_base = parent();
  ASSERT_OK_AND_ASSIGN(NamespaceRoot root, operations.EnterNamespace(dir_));
  ASSERT_OK_AND_ASSIGN(Staged staged, StageBound(runfiles_, dir_, root,
                                                 operations, std::nullopt));
  EXPECT_EQ(staged.counts.bound, kFiles);
  EXPECT_EQ(staged.counts.linked, 0);
  EXPECT_EQ(staged.counts.copied, 0);
  EXPECT_EQ(staged.counts.symlinks, kUnreachableLinks);
  EXPECT_EQ(staged.counts.bytes, kFileBytes);
  auto target = [&](const std::string &farm_file) -> std::string {
    absl::StatusOr<std::string> where = operations.ReadLink(farm_file);
    EXPECT_THAT(where, IsOk()) << farm_file;
    return where.value_or("");
  };
  // The runfiles are below the execroot (dir_), so the store holds them at
  // the same place; a file that a symlink of the tree reaches elsewhere in
  // the execroot is where it really is.
  EXPECT_EQ(target(staged.runfiles + "/_main/data.txt"),
            root.store +
                "/bazel-out/k8-fastbuild/bin/pkg/t.runfiles/_main/"
                "data.txt");
  EXPECT_EQ(target(staged.runfiles + "/_main/linked/file.txt"),
            root.store + "/elsewhere/file.txt");
  EXPECT_EQ(target(staged.runfiles + "/_main/dangling"), "nowhere");
  // A file outside the execroot stays where it is.
  ASSERT_THAT(syscalls::symlink("/proc/version", workspace_ + "/outside"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(NamespaceRoot second, operations.EnterNamespace(dir_));
  ASSERT_OK_AND_ASSIGN(Staged again, StageBound(runfiles_, dir_, second,
                                                operations, std::nullopt));
  EXPECT_EQ(target(again.runfiles + "/_main/outside"), "/proc/version");
}

TEST_F(LaunchTest, ARootLaunchRunsInANamespaceAndLeavesIt) {
  FakeOperations operations;
  operations.namespace_error.clear();
  operations.run_for_real = false;
  operations.namespace_base = parent();
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true,
                           .credentials = kCiUser};
  ASSERT_OK_AND_ASSIGN(Launched launched, Launch(request, operations));
  EXPECT_THAT(launched.cleanup, IsOk());
  // Asked for the execroot the runfiles are in, once, and left once.
  EXPECT_THAT(operations.entered(), ElementsAre(dir_));
  ASSERT_THAT(operations.left(), SizeIs(1));
  EXPECT_THAT(operations.left()[0], StartsWith(parent() + "/ns."));
  ASSERT_THAT(operations.said(), SizeIs(4));
  EXPECT_THAT(operations.said()[1],
              HasSubstr(absl::StrCat(" files (0 linked, 0 copied, ", kFiles,
                                     " bound), ")));
  EXPECT_THAT(operations.said()[1], Not(HasSubstr("no namespace")));
  EXPECT_THAT(operations.said()[3], EndsWith(" ms: removed the staged tree"));
  // Nothing was staged on the disk beside the test's temporary directory.
  EXPECT_THAT(Left(), ElementsAre("tmp"));
}

// A launcher that cannot have a namespace stages on the disk as it did, and
// its line says which step failed and why.
TEST_F(LaunchTest, WhenNoNamespaceCanBeHadTheTreeIsStagedOnTheDiskAndSaysWhy) {
  FakeOperations operations;
  operations.run_for_real = false;
  operations.namespace_error = "unshare";
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true,
                           .credentials = kCiUser};
  ASSERT_THAT(Launch(request, operations), IsOk());
  ASSERT_THAT(operations.said(), SizeIs(4));
  EXPECT_THAT(operations.said()[1],
              HasSubstr(absl::StrCat(" files (", kFiles,
                                     " linked, 0 copied, 0 "
                                     "bound), ")));
  EXPECT_THAT(operations.said()[1],
              HasSubstr(" bytes on disk, no namespace: "));
  EXPECT_THAT(operations.said()[1], HasSubstr("unshare"));
  EXPECT_THAT(operations.left(), IsEmpty());
  EXPECT_THAT(Left(), ElementsAre("tmp"));
}

// A launcher that is not root has no namespace to ask for.
TEST_F(LaunchTest, ALaunchThatIsNotRootAsksForNoNamespace) {
  FakeOperations operations;
  operations.run_for_real = false;
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true};
  ASSERT_THAT(Launch(request, operations), IsOk());
  EXPECT_THAT(operations.entered(), IsEmpty());
  EXPECT_THAT(operations.said()[1], Not(HasSubstr("no namespace")));
}

// Runfiles that are not below a bazel-out directory have no execroot to bind.
TEST_F(LaunchTest, RunfilesOutsideBazelOutAreStagedOnTheDiskAndSayWhy) {
  FakeOperations operations;
  operations.namespace_error.clear();
  operations.run_for_real = false;
  operations.namespace_base = parent();
  std::string loose = dir_ + "/loose.runfiles";
  ASSERT_THAT(MakeDirectory(loose), IsOk());
  ASSERT_THAT(MakeDirectory(loose + "/_main"), IsOk());
  ASSERT_THAT(Write(loose + "/_main/f", "f"), IsOk());
  LaunchRequest request = {.argv = {"f"},
                           .environment = TestEnvironment(dir_, loose),
                           .stage = true,
                           .credentials = kCiUser};
  ASSERT_THAT(Launch(request, operations), IsOk());
  EXPECT_THAT(operations.entered(), IsEmpty());
  EXPECT_THAT(operations.said()[1], HasSubstr("no namespace: "));
  EXPECT_THAT(operations.said()[1], HasSubstr("bazel-out"));
}

// A namespace that cannot be left says the tree stays.
TEST_F(LaunchTest, ANamespaceThatCannotBeLeftIsSaidToStay) {
  FakeOperations operations;
  operations.fail_leave = true;
  operations.namespace_error.clear();
  operations.run_for_real = false;
  operations.namespace_base = parent();
  LaunchRequest request = {.argv = {workspace_ + "/probe"},
                           .environment = TestEnvironment(dir_, runfiles_),
                           .stage = true,
                           .credentials = kCiUser};
  ASSERT_OK_AND_ASSIGN(Launched launched, Launch(request, operations));
  EXPECT_FALSE(launched.cleanup.ok());
  EXPECT_THAT(operations.said()[3], HasSubstr("ms: the staged tree stays: "));
}

TEST_F(LaunchTest, AMissingTestDirectoryOrWorkspaceIsRefusedWithAFix) {
  ASSERT_THAT(AddProbe(), IsOk());
  auto environment = TestEnvironment(dir_, runfiles_);
  environment.erase("TEST_WORKSPACE");
  absl::StatusOr<Launched> status =
      Launch({.argv = {"probe"}, .environment = environment, .stage = true},
             StageOperations());
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(status.status().ToString(),
              HasSubstr("TEST_SRCDIR or TEST_WORKSPACE is not set; fix: run "
                        "the launcher as a Bazel test does"));
  EXPECT_THAT(status.status().ToString(),
              HasSubstr("; see tools/README.md, section \"stage\""));
}

TEST_F(LaunchTest, ATestWithoutARunfilesDirectoryIsRefusedWithAFix) {
  auto environment = TestEnvironment(dir_, runfiles_);
  environment.erase("TEST_SRCDIR");
  absl::StatusOr<Launched> status =
      Launch({.argv = {"probe"}, .environment = environment, .stage = true},
             StageOperations());
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(status.status().ToString(),
              HasSubstr("TEST_SRCDIR or TEST_WORKSPACE is not set; fix: "));
}

TEST_F(LaunchTest, ATestWithoutATemporaryDirectoryIsRefused) {
  auto environment = TestEnvironment(dir_, runfiles_);
  environment.erase("TEST_TMPDIR");
  absl::StatusOr<Launched> status =
      Launch({.argv = {"probe"}, .environment = environment, .stage = true},
             StageOperations());
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(status.status().ToString(),
              HasSubstr("TEST_TMPDIR is not set; fix: "));
}

TEST_F(LaunchTest, ARunfilesManifestIsRefusedWithAFix) {
  auto environment = TestEnvironment(dir_, runfiles_);
  environment["RUNFILES_MANIFEST_FILE"] = dir_ + "/MANIFEST";
  absl::StatusOr<Launched> status =
      Launch({.argv = {"probe"}, .environment = environment, .stage = true},
             StageOperations());
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(status.status().ToString(),
              HasSubstr("has a runfiles manifest, not a runfiles tree; fix: "));
}

TEST_F(LaunchTest, NoTestIsRefused) {
  absl::StatusOr<Launched> status = Launch({}, StageOperations());
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(status.status().ToString(), HasSubstr("no test to run; fix: "));
}

// The user's directories are made the user's when it cannot write them, and
// left alone when it can: here by an `chown` that records what it is asked.
TEST_F(LaunchTest, OnlyWhatTheUserCannotWriteIsMadeTheUsers) {
  ASSERT_THAT(AddProbe(), IsOk());
  // The test's own user, so that no group or world bit decides: the directory
  // is its own and read-only for it (mode 0555), the other not.
  uid_t uid = syscalls::getuid();
  gid_t gid = syscalls::getegid();
  ASSERT_THAT(MakeDirectory(dir_ + "/outputs"), IsOk());
  ASSERT_THAT(syscalls::chmod(dir_ + "/outputs", kFrozenDirectoryMode), IsOk());
  ASSERT_THAT(MakeDirectory(dir_ + "/coverage"), IsOk());
  ASSERT_THAT(Write(dir_ + "/shard", ""), IsOk());
  ASSERT_THAT(Write(dir_ + "/frozen-file", "", kReadOnlyMode), IsOk());
  auto environment = TestEnvironment(dir_, runfiles_);
  environment["TEST_UNDECLARED_OUTPUTS_DIR"] = dir_ + "/outputs";
  environment["COVERAGE_DIR"] = dir_ + "/coverage";
  environment["TEST_SHARD_STATUS_FILE"] = dir_ + "/shard";
  environment["XML_OUTPUT_FILE"] = dir_ + "/frozen-file";
  FakeOperations operations;
  operations.run_for_real = false;
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({.argv = {workspace_ + "/probe", dir_ + "/report"},
              .environment = environment,
              .stage = true,
              .credentials = ChildCredentials{.uid = uid, .gid = gid}},
             operations));
  int status = launched.wait_status;
  // credentials: the launcher cannot drop to the same user as non-root here
  // (setgroups), so the status is the child's refusal to start.
  EXPECT_TRUE(WIFEXITED(status));
  // The staged tree's farm directories are the user's too (the entries below
  // the tree's root); the rest is exactly what the user could not write.
  std::vector<std::string> outside;
  size_t inside = 0;
  for (const std::string &path : operations.chowned()) {
    if (path.starts_with(parent() + "/stage.")) {
      ++inside;
    } else {
      outside.push_back(path);
    }
  }
  EXPECT_GT(inside, 0u);
  EXPECT_THAT(outside, ::testing::UnorderedElementsAre(dir_ + "/outputs",
                                                       dir_ + "/frozen-file"));
}

// The real file operations on files of the fake tree: what the staging does
// when a link is not possible, and what the launcher does to the user's
// directories.
TEST_F(StageTest, TheRealCopyAndChownAndReadLinkMakeWhatTheyAreAskedAndFail) {
  StageOperations real;
  ASSERT_OK_AND_ASSIGN(FileDescriptor from,
                       real.Open(workspace_ + "/data.txt", O_RDONLY, 0));
  std::string path = dir_ + "/copied";
  ASSERT_OK_AND_ASSIGN(FileDescriptor to,
                       real.Open(path, O_WRONLY | O_CREAT | O_EXCL, kFileMode));
  ASSERT_THAT(real.Copy(from, to), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(path));
  EXPECT_EQ(text, "data");
  ASSERT_OK_AND_ASSIGN(struct stat before,
                       real.Stat(path, AT_SYMLINK_NOFOLLOW));
  EXPECT_THAT(real.Chown(path, before.st_uid, before.st_gid), IsOk());
  // A descriptor that is no directory's has no entries to list.
  EXPECT_FALSE(real.ListOpen(from).ok());
  // A file that is no symlink has no target, and a descriptor that is no
  // file's cannot be copied from.
  EXPECT_FALSE(real.ReadLink(path).ok());
  EXPECT_FALSE(real.Copy(FileDescriptor(), to).ok());
  // And a file that is not open for writing cannot be copied to.
  ASSERT_OK_AND_ASSIGN(FileDescriptor again,
                       real.Open(workspace_ + "/data.txt", O_RDONLY, 0));
  EXPECT_FALSE(real.Copy(from, again).ok());
}

// What RunLauncher does when its first files cannot be had: the descriptor for
// its signals is the first, the one it reads its arguments through the second,
// and a file that is not there or cannot be read (a directory) is refused
// too. The signals it blocks are unblocked again here: a launcher is a process
// that only launches.
class RunLauncherTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(before_, syscalls::getrlimit(RLIMIT_NOFILE));
    // chosen: a limit well above the descriptors the test has open.
    constexpr rlim_t kLimit = 64;
    struct rlimit limit = before_;
    limit.rlim_cur = kLimit;
    ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, limit), IsOk());
    // The table full, as far as the limit lets it be.
    auto open_null = [] {
      return BackingOpenat(DirFd::Cwd(), "/dev/null", O_RDONLY);
    };
    for (absl::StatusOr<FileDescriptor> opened = open_null(); opened.ok();
         opened = open_null()) {
      filling_.push_back(*std::move(opened));
    }
  }
  void TearDown() override {
    filling_.clear();
    ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, before_), IsOk());
    sigset_t blocked;
    sigemptyset(&blocked);
    for (int signal : {SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2}) {
      sigaddset(&blocked, signal);
    }
    EXPECT_THAT(syscalls::pthread_sigmask(SIG_UNBLOCK, blocked), IsOk());
  }

  // Frees `count` descriptors of the filled table.
  void Free(int count) {
    for (int i = 0; i < count; ++i) filling_.pop_back();
  }

  struct rlimit before_ = {};
  std::vector<FileDescriptor> filling_;
};

TEST_F(RunLauncherTest, NoDescriptorForTheSignalsIsAnError) {
  absl::StatusOr<int> status =
      RunLauncher("/nonexistent/arguments", StageOperations());
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(status.status().ToString(), HasSubstr("signalfd"));
}

TEST_F(RunLauncherTest, ArgumentsThatCannotBeReadAreAnError) {
  Free(2);
  EXPECT_FALSE(RunLauncher("/nonexistent/arguments", StageOperations()).ok());
  EXPECT_FALSE(RunLauncher("/", StageOperations()).ok());
}

TEST_F(RunLauncherTest, AnEnvironmentThatCannotBeReadIsAnError) {
  // chosen: the signals' descriptor and room for the files read after it.
  constexpr int kRoom = 3;
  Free(kRoom);
  FakeOperations operations;
  operations.fail_at = 1;
  EXPECT_FALSE(RunLauncher("/proc/self/cmdline", operations).ok());
  EXPECT_TRUE(operations.failed());
}

TEST_F(RunLauncherTest, NoDescriptorForTheArgumentsIsAnError) {
  Free(1);
  EXPECT_FALSE(RunLauncher("/proc/self/cmdline", StageOperations()).ok());
}

// Each argument ends with a NUL, and an empty one is an argument.
TEST_F(StageTest, ArgumentsAreSplitAtEveryNulAndAnEmptyOneStays) {
  struct Case {
    std::string_view text;
    std::vector<std::string> arguments;
  };
  for (const Case &c :
       {Case{.text = "", .arguments = {}},
        Case{.text = std::string_view("a\0b\0", 4), .arguments = {"a", "b"}},
        Case{.text = std::string_view("a\0\0b\0", 5),
             .arguments = {"a", "", "b"}},
        Case{.text = std::string_view("a\0b", 3), .arguments = {"a", "b"}}}) {
    ASSERT_THAT(Write(dir_ + "/arguments", c.text), IsOk());
    EXPECT_THAT(ReadArguments(dir_ + "/arguments"),
                ::absl_testing::IsOkAndHolds(c.arguments));
  }
  EXPECT_FALSE(ReadArguments(dir_ + "/not-there").ok());
}

// A removal that did not happen is said on standard error, and none is not.
TEST(ReportCleanupTest, OnlyAFailedRemovalIsSaid) {
  testing::internal::CaptureStderr();
  ReportCleanup(absl::OkStatus());
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
  testing::internal::CaptureStderr();
  ReportCleanup(ErrnoToStatus(EIO, "unlink"));
  EXPECT_THAT(testing::internal::GetCapturedStderr(),
              StartsWith("stage: the staged tree stays: "));
}

TEST(CredentialsTest, OnlyRootRunsATestAsCisUser) {
  constexpr uid_t kSomeone = 1000;
  EXPECT_FALSE(CredentialsOf(kSomeone).has_value());
  std::optional<ChildCredentials> root = CredentialsOf(0);
  if (!root.has_value()) FAIL() << "root has no credentials";
  EXPECT_EQ(root->uid, kCiUser.uid);
  EXPECT_EQ(root->gid, kCiUser.gid);
}

TEST_F(StageTest, ARunfilesDirectoryOutsideBazelOutIsStagedWhereItWouldBe) {
  std::string plain = dir_ + "/plain.runfiles";
  ASSERT_THAT(MakeDirectory(plain), IsOk());
  ASSERT_THAT(Write(plain + "/file", "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(Staged staged,
                       Stage(plain, parent(), StageOperations()));
  EXPECT_THAT(staged.runfiles,
              testing::EndsWith("/execroot/_main/bazel-out/k8-fastbuild/bin/"
                                "plain.runfiles"));
}

// Every step of a staging, a removal and a launch fails in turn, once, each run
// over a fresh parent. The failed step is an error of the run, whichever it
// is, but for a link, which the staging goes round by copying (and counts as
// copied); an error leaves no staged tree behind, unless it is the removal's;
// and the sweep ends when the step that is to fail is no step any more.
class SweepTest : public StageTest {
 protected:
  void SetUp() override {
    StageTest::SetUp();
    ASSERT_THAT(MakeDirectory(parent() + "/tmp"), IsOk());
  }

  // chosen: far above the number of steps of any scenario here; a bound that
  // makes a sweep that does not end a failure and not a hang.
  static constexpr int kSweepLimit = 100000;

  // What a scenario gives back: its status, whether that is the removal of
  // the tree failing, and how many files it copied.
  struct Outcome {
    absl::Status status;
    bool cleanup_failed = false;
    int copied = -1;  // -1: not counted by the scenario
    // How many of the scenario's first chmods are of a tree it is building
    // (the root's mode): one that fails is the run's error. A later one is a
    // removal's, which goes on without it.
    int building_modes = 0;
  };

  template <typename Scenario>
  void Sweep(Scenario scenario) {
    for (int n = 1; n < kSweepLimit; ++n) {
      FakeOperations operations;
      operations.fail_at = n;
      Outcome outcome = scenario(operations);
      if (operations.failed() && operations.failed_step() == "link") {
        EXPECT_THAT(outcome.status, IsOk());
        if (outcome.copied >= 0) EXPECT_GT(outcome.copied, 0);
      } else if (operations.failed_step() == "chmod" &&
                 operations.failed_chmod() > outcome.building_modes) {
        // A mode that a removal could not set: the removal goes on without
        // it, so the run's status is ok and the tree is gone (the sweep's
        // own "tmp" is all that is left below the parent).
        EXPECT_THAT(outcome.status, IsOk());
        EXPECT_THAT(Left(), ElementsAre("tmp"));
      } else if (operations.failed()) {
        EXPECT_FALSE(outcome.status.ok()) << operations.failed_step();
        EXPECT_EQ(StatusToErrno(outcome.status), EIO)
            << operations.failed_step();
      }
      if (!outcome.status.ok() && !outcome.cleanup_failed) {
        EXPECT_THAT(Left(), ElementsAre("tmp")) << operations.failed_step();
      }
      RemoveAll(parent());
      ASSERT_THAT(MakeDirectory(parent()), IsOk());
      ASSERT_THAT(MakeDirectory(parent() + "/tmp"), IsOk());
      if (!operations.failed()) return;
    }
    FAIL() << "the sweep did not end";
  }

  Outcome Staging(const FakeOperations &operations) {
    absl::StatusOr<Staged> staged = Stage(runfiles_, parent(), operations);
    if (!staged.ok()) {
      return {.status = staged.status(), .building_modes = 1};
    }
    return {.status = absl::OkStatus(),
            .copied = staged->counts.copied,
            .building_modes = 1};
  }

  // The scenario of a staging in a namespace (see its test).
  struct BoundStaging {
    const SweepTest &test;
    Outcome operator()(FakeOperations &operations) const {
      FakeOperations whole;
      whole.namespace_error.clear();
      whole.namespace_base = test.parent();
      absl::StatusOr<NamespaceRoot> root = whole.EnterNamespace(test.dir_);
      EXPECT_THAT(root, IsOk());
      if (!root.ok()) return {.status = root.status()};
      absl::StatusOr<Staged> staged = StageBound(
          test.runfiles_, test.dir_, *root, operations, std::nullopt);
      RemoveTree(root->root, StageOperations()).IgnoreError();
      return {.status = staged.status()};
    }
  };

  static Outcome Launching(const absl::StatusOr<Launched> &launched) {
    if (!launched.ok()) {
      return {.status = launched.status(), .building_modes = 1};
    }
    return {.status = launched->cleanup,
            .cleanup_failed = !launched->cleanup.ok(),
            .building_modes = 1};
  }
};

TEST_F(SweepTest, AFailedStepOfAStagingByLinksIsAnErrorOrGoneRound) {
  Sweep([&](FakeOperations &operations) { return Staging(operations); });
}

// The farm of a namespace: the root is made first with no step failing, and
// the sweep fails each step of the farm's own, which a root launcher takes for
// the launch's error.
TEST_F(SweepTest, AFailedStepOfAStagingInANamespaceIsAnError) {
  Sweep(BoundStaging{*this});
}

TEST_F(SweepTest, AFailedStepOfAStagingByCopiesIsAnError) {
  Sweep([&](FakeOperations &operations) {
    operations.no_link = true;
    return Staging(operations);
  });
}

TEST_F(SweepTest, AFailedStepOfARemovalIsAnError) {
  Sweep([&](FakeOperations &operations) {
    std::string top = dir_ + "/frozen";
    EXPECT_THAT(MakeDirectory(top), IsOk());
    EXPECT_THAT(MakeDirectory(top + "/inner"), IsOk());
    EXPECT_THAT(Write(top + "/inner/file", "x"), IsOk());
    Outcome outcome = {.status = RemoveTree(top, operations),
                       .cleanup_failed = true};
    // A removal that says it went well has left nothing.
    if (outcome.status.ok() &&
        BackingFstatat(DirFd::Cwd(), top, AT_SYMLINK_NOFOLLOW).ok()) {
      outcome.status = absl::InternalError("the tree stays");
    }
    RemoveAll(top);
    return outcome;
  });
}

// A launch of a staged test that is only asked for, with every variable that
// names a place the test writes, and the user's rights over each altered so
// that each is the user's to be made.
class LaunchSweepTest : public SweepTest {
 protected:
  void SetUp() override {
    SweepTest::SetUp();
    for (std::string_view name :
         {"outputs", "annotations", "coverage", "xml"}) {
      ASSERT_THAT(MakeDirectory(absl::StrCat(dir_, "/", name)), IsOk());
    }
    for (std::string_view name : {"test.xml", "shard", "premature", "warnings",
                                  "infrastructure", "logsplitter"}) {
      ASSERT_THAT(Write(absl::StrCat(dir_, "/xml/", name), ""), IsOk());
    }
  }

  // The paths of the fake tree that a variable of Environment names, and the
  // directory of the files among them.
  std::vector<std::string> Places() const {
    std::vector<std::string> places = {dir_ + "/parent/tmp", dir_ + "/outputs",
                                       dir_ + "/annotations",
                                       dir_ + "/coverage", dir_ + "/xml"};
    for (std::string_view name : {"test.xml", "shard", "premature", "warnings",
                                  "infrastructure", "logsplitter"}) {
      places.push_back(absl::StrCat(dir_, "/xml/", name));
    }
    return places;
  }

  absl::flat_hash_map<std::string, std::string> Environment() const {
    auto environment = TestEnvironment(dir_, runfiles_);
    environment["TEST_UNDECLARED_OUTPUTS_DIR"] = dir_ + "/outputs";
    environment["TEST_UNDECLARED_OUTPUTS_ANNOTATIONS_DIR"] =
        dir_ + "/annotations";
    environment["COVERAGE_DIR"] = dir_ + "/coverage";
    environment["XML_OUTPUT_FILE"] = dir_ + "/xml/test.xml";
    environment["TEST_SHARD_STATUS_FILE"] = dir_ + "/xml/shard";
    environment["TEST_PREMATURE_EXIT_FILE"] = dir_ + "/xml/premature";
    environment["TEST_WARNINGS_OUTPUT_FILE"] = dir_ + "/xml/warnings";
    environment["TEST_INFRASTRUCTURE_FAILURE_FILE"] =
        dir_ + "/xml/infrastructure";
    environment["TEST_LOGSPLITTER_OUTPUT_FILE"] = dir_ + "/xml/logsplitter";
    return environment;
  }

  // The user, which no path of the fake tree belongs to: every directory and
  // file in `patches` is another user's, with no group or world write.
  static FakeOperations::Patch Foreign() {
    return {.uid = syscalls::getuid() + 1,
            .gid = syscalls::getegid() + 1,
            .mode = kReadOnlyMode,
            .device = 0};
  }

  Outcome Launching(FakeOperations &operations) {
    operations.run_for_real = false;
    for (const std::string &path : Places()) {
      FakeOperations::Patch patch = Foreign();
      absl::StatusOr<struct stat> st = StageOperations().Stat(path, 0);
      EXPECT_THAT(st, IsOk());
      patch.device = st.ok() ? st->st_dev : 0;
      operations.patches[path] = patch;
    }
    // A stat above counts as a step; the sweep counts them with the rest.
    return SweepTest::Launching(
        Launch({.argv = {workspace_ + "/probe"},
                .environment = Environment(),
                .stage = true,
                .credentials = ChildCredentials{.uid = syscalls::getuid(),
                                                .gid = syscalls::getegid()}},
               operations));
  }
};

TEST_F(LaunchSweepTest, AFailedStepOfALaunchIsAnErrorOrTheRemovalsReport) {
  Sweep([&](FakeOperations &operations) { return Launching(operations); });
}

TEST_F(LaunchSweepTest, EveryPlaceTheTestWritesIsMadeTheUsers) {
  FakeOperations operations;
  EXPECT_THAT(Launching(operations).status, IsOk());
  EXPECT_THAT(operations.chowned(), ::testing::IsSupersetOf(Places()));
}

// A directory beside which to build that is not there is passed over, to the
// first, which is where the copies go.
TEST_F(LaunchSweepTest, ADirectoryThatIsNotThereIsNotWhereTheTreeIsBuilt) {
  FakeOperations operations;
  operations.run_for_real = false;
  ASSERT_OK_AND_ASSIGN(struct stat tree, StageOperations().Stat(runfiles_, 0));
  operations.patches[dir_ + "/parent"] = {
      .uid = 0, .gid = 0, .mode = kFileMode, .device = tree.st_dev + 1};
  auto environment = Environment();
  environment["XML_OUTPUT_FILE"] = dir_ + "/not-there/test.xml";
  ASSERT_THAT(
      Launch({.argv = {"probe"}, .environment = environment, .stage = true},
             operations),
      IsOk());
  EXPECT_THAT(operations.run().back(), StartsWith(dir_ + "/parent/stage."));
}

// A tree that cannot be removed does not change the test's own status: the
// removal is the launch's report, and the status is the test's.
TEST_F(LaunchSweepTest, ATreeThatCannotBeRemovedIsReportedNotTheTestsStatus) {
  FakeOperations operations;
  operations.run_for_real = false;
  operations.fail_removal = true;
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({.argv = {"probe"}, .environment = Environment(), .stage = true},
             operations));
  EXPECT_EQ(launched.wait_status, 0);
  EXPECT_EQ(StatusToErrno(launched.cleanup), EIO);
}

// A run that does not start (fork or pidfd_open failing) is the launch's
// error, which also says that the tree it built stays, if it does.
TEST_F(LaunchSweepTest, ARunThatDoesNotStartIsAnErrorThatSaysIfTheTreeStays) {
  FakeOperations operations;
  operations.fail_run = true;
  LaunchRequest request = {
      .argv = {"probe"}, .environment = Environment(), .stage = true};
  absl::StatusOr<Launched> launched = Launch(request, operations);
  ASSERT_FALSE(launched.ok());
  EXPECT_EQ(StatusToErrno(launched.status()), EAGAIN);
  EXPECT_THAT(launched.status().ToString(), Not(HasSubstr("stays")));
  EXPECT_THAT(Left(), ElementsAre("tmp"));
  operations.fail_removal = true;
  launched = Launch(request, operations);
  ASSERT_FALSE(launched.ok());
  EXPECT_EQ(StatusToErrno(launched.status()), EAGAIN);
  EXPECT_THAT(launched.status().ToString(), HasSubstr("the staged tree stays"));
  EXPECT_THAT(launched.status().ToString(), HasSubstr("unlink"));
}

TEST_F(LaunchSweepTest, AFailedRunOfAnUnstagedTestIsAnError) {
  FakeOperations operations;
  operations.fail_at = 1;
  absl::StatusOr<Launched> status = Launch({.argv = {"probe"}}, operations);
  ASSERT_FALSE(status.ok());
  EXPECT_EQ(StatusToErrno(status.status()), EIO);
}

// The directory the tree is built beside: TEST_TMPDIR's own, unless that is on
// another file system than the runfiles and the XML file's is not.
TEST_F(LaunchSweepTest,
       TheTreeIsBuiltBesideTheTemporaryDirectoryOnTheRunfilesDevice) {
  FakeOperations operations;
  operations.run_for_real = false;
  ASSERT_OK_AND_ASSIGN(struct stat tree, StageOperations().Stat(runfiles_, 0));
  LaunchRequest request = {
      .argv = {"probe"}, .environment = Environment(), .stage = true};
  ASSERT_THAT(Launch(request, operations), IsOk());
  EXPECT_THAT(operations.run().back(), StartsWith(dir_ + "/parent/stage."));
  // The temporary directory's parent is on another device: the XML file's.
  operations.patches[dir_ + "/parent"] = {
      .uid = 0, .gid = 0, .mode = kFileMode, .device = tree.st_dev + 1};
  ASSERT_THAT(Launch(request, operations), IsOk());
  EXPECT_THAT(operations.run().back(), StartsWith(dir_ + "/xml/stage."));
  // Both are: the first is as good as any, copies being what the tree is of.
  operations.patches[dir_ + "/xml"] = {
      .uid = 0, .gid = 0, .mode = kFileMode, .device = tree.st_dev + 1};
  ASSERT_THAT(Launch(request, operations), IsOk());
  EXPECT_THAT(operations.run().back(), StartsWith(dir_ + "/parent/stage."));
}

// The user may write what is its own and writable for the owner, what is its
// group's and writable for the group, and what is writable for all: only the
// rest is made its own.
TEST_F(LaunchSweepTest, WhatTheUserCanWriteByOwnerGroupOrWorldIsLeftAlone) {
  // chosen: modes that differ in the one bit that matters in each case.
  constexpr mode_t kOwnerWritable = 0700;
  constexpr mode_t kOwnerReadOnly = 0500;
  constexpr mode_t kGroupWritable = 0070;
  constexpr mode_t kGroupReadOnly = 0050;
  constexpr mode_t kWorldWritable = 0007;
  constexpr mode_t kWorldReadOnly = 0005;
  uid_t uid = syscalls::getuid();
  gid_t gid = syscalls::getegid();
  struct Case {
    uid_t owner;
    gid_t group;
    mode_t mode;
    bool made_the_users;
  };
  for (const Case &c : {Case{.owner = uid,
                             .group = gid,
                             .mode = kOwnerWritable,
                             .made_the_users = false},
                        Case{.owner = uid,
                             .group = gid,
                             .mode = kOwnerReadOnly,
                             .made_the_users = true},
                        Case{.owner = uid + 1,
                             .group = gid,
                             .mode = kGroupWritable,
                             .made_the_users = false},
                        Case{.owner = uid + 1,
                             .group = gid,
                             .mode = kGroupReadOnly,
                             .made_the_users = true},
                        Case{.owner = uid + 1,
                             .group = gid + 1,
                             .mode = kWorldWritable,
                             .made_the_users = false},
                        Case{.owner = uid + 1,
                             .group = gid + 1,
                             .mode = kWorldReadOnly,
                             .made_the_users = true}}) {
    FakeOperations operations;
    operations.run_for_real = false;
    operations.patches[dir_ + "/outputs"] = {
        .uid = c.owner, .gid = c.group, .mode = c.mode, .device = 0};
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         StageOperations().Stat(dir_ + "/outputs", 0));
    operations.patches[dir_ + "/outputs"].device = st.st_dev;
    ASSERT_THAT(
        Launch({.argv = {"probe"},
                .environment = Environment(),
                .stage = true,
                .credentials = ChildCredentials{.uid = uid, .gid = gid}},
               operations),
        IsOk());
    bool chowned = std::ranges::find(operations.chowned(), dir_ + "/outputs") !=
                   operations.chowned().end();
    EXPECT_EQ(chowned, c.made_the_users) << c.mode;
  }
}

}  // namespace
}  // namespace dcfs
