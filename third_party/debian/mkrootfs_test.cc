// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs $MKROOTFS with the real tools ($MKE2FS, $MKE2FS_CONF, $DEBUGFS,
// $QEMU_IMG) on small tars.
#include "third_party/debian/mkrootfs.h"

#include <fcntl.h>
#include <sys/types.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/image_inodes.h"
#include "third_party/debian/tar_entries.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Field;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::Le;
using ::testing::Not;

using Inodes = absl::btree_map<std::string, ImageInode>;

// The time of every entry, and a later one for the clock of e2fsprogs: no
// entry's is clamped, and any that this build made is.
constexpr int64_t kTime = 1700000000;
constexpr int64_t kEpoch = kTime + 100;

// The modes of SmallTree.
constexpr mode_t kProgram = 0755;
constexpr mode_t kSetUserMode = 04755;
constexpr mode_t kSetGroupMode = 02755;
constexpr mode_t kShared = 02775;
constexpr mode_t kPrivate = 0700;
constexpr mode_t kSecret = 0600;
constexpr mode_t kLinkMode = 0777;
// Its groups.
constexpr gid_t kShadow = 42;
constexpr gid_t kStaff = 50;

TarEntry Directory(std::string name, mode_t mode = 0755, gid_t gid = 0) {
  return {.name = std::move(name),
          .kind = TarKind::kDirectory,
          .mode = mode,
          .uid = 0,
          .gid = gid,
          .mtime = kTime,
          .contents = "",
          .target = ""};
}

TarEntry File(std::string name, std::string_view contents, mode_t mode = 0644,
              gid_t gid = 0) {
  TarEntry entry = Directory(std::move(name), mode, gid);
  entry.kind = TarKind::kFile;
  entry.contents = contents;
  return entry;
}

TarEntry Link(std::string name, TarKind kind, std::string target) {
  TarEntry entry = Directory(std::move(name), kLinkMode);
  entry.kind = kind;
  entry.target = std::move(target);
  return entry;
}

// A tar of `entries` in a new directory `name`, and its path.
absl::StatusOr<std::string> Tar(std::string_view name,
                                const std::vector<TarEntry> &entries) {
  ASSIGN_OR_RETURN(std::string directory, ScriptNewDirectory(name));
  ASSIGN_OR_RETURN(std::string text, WriteTar(entries));
  std::string path = absl::StrCat(directory, "/in.tar");
  RETURN_IF_ERROR(ScriptWriteFile(path, text));
  return path;
}

absl::StatusOr<ScriptOutcome> Mkrootfs(std::vector<std::string> args,
                                       int64_t epoch = kEpoch) {
  args.insert(args.end(), {"--debugfs", ScriptPathFromEnv("DEBUGFS"),
                           "--source-date-epoch", absl::StrCat(epoch)});
  return RunScript(ScriptPathFromEnv("MKROOTFS"), args);
}

// The command line for an image of `tar` at `out`.
std::vector<std::string> NewImageArgs(const std::string &tar,
                                      const std::string &out) {
  return {"--flat",        tar,
          "--out",         out,
          "--size",        "32M",
          "--mke2fs",      ScriptPathFromEnv("MKE2FS"),
          "--mke2fs-conf", ScriptPathFromEnv("MKE2FS_CONF")};
}

// The image of `entries`, in a new directory `name`, and its path.
absl::StatusOr<std::string> Image(std::string_view name,
                                  const std::vector<TarEntry> &entries,
                                  const std::vector<std::string> &more = {},
                                  int64_t epoch = kEpoch) {
  ASSIGN_OR_RETURN(std::string tar, Tar(name, entries));
  std::string out = absl::StrCat(tar, ".ext4");
  std::vector<std::string> args = NewImageArgs(tar, out);
  args.insert(args.end(), more.begin(), more.end());
  ASSIGN_OR_RETURN(ScriptOutcome outcome, Mkrootfs(args, epoch));
  if (outcome.exit_code == 0 && outcome.output.empty()) return out;
  return InternalErrorBuilder()
         << "exit code " << outcome.exit_code << ": " << outcome.output;
}

// What debugfs prints for `request`.
absl::StatusOr<std::string> Debugfs(const std::string &image,
                                    std::string request) {
  ASSIGN_OR_RETURN(
      ScriptOutcome outcome,
      RunScript(ScriptPathFromEnv("DEBUGFS"), {"-R", std::move(request), image},
                {.capture = ScriptCapture::kStdout}));
  return outcome.output;
}

absl::StatusOr<Inodes> InodesOf(const std::string &image,
                                const std::vector<std::string> &paths) {
  return ImageInodes(ScriptPathFromEnv("DEBUGFS"), image, paths);
}

std::vector<TarEntry> SmallTree() {
  return {Directory("./"), Directory("./usr/"), Directory("./usr/bin/"),
          Link("./bin", TarKind::kSymlink, "usr/bin"),
          // Through the link: these are in usr/bin.
          File("./bin/mount", "mount", kSetUserMode),
          File("./bin/chage", "chage", kSetGroupMode, kShadow),
          File("./bin/perl", "perl", kProgram),
          Link("./bin/perl5", TarKind::kHardLink, "./usr/bin/perl"),
          // The image's own directory, never the host's.
          Link("./abs", TarKind::kSymlink, "/usr/share"),
          File("./abs/doc", "doc"),
          // The tar lacks the directories.
          File("./var/lib/dpkg/status", "status"),
          Directory("./var/local/", kShared, kStaff),
          File("./lib/system-a\\x2db.slice", "slice"),
          File("./caf\xe9 au lait", "not UTF-8"), Directory("./etc/"),
          Directory("./etc/dir-secret/", kPrivate),
          File("./etc/dir-secret/key", "key", kSecret)};
}

TEST(MkrootfsTest, TheImageIsAsTheTarSays) {
  ASSERT_OK_AND_ASSIGN(std::string image, Image("small", SmallTree()));
  ASSERT_OK_AND_ASSIGN(
      Inodes inodes,
      InodesOf(
          image,
          {"", "usr/bin", "usr/bin/mount", "usr/bin/chage", "usr/bin/perl",
           "usr/bin/perl5", "bin", "abs", "usr/share/doc", "var/lib/dpkg",
           "var/lib/dpkg/status", "var/local", "lib/system-a\\x2db.slice",
           "caf\xe9 au lait", "etc", "etc/dir-secret", "etc/dir-secret/key"}));
  auto is = [](std::string_view type, mode_t mode, gid_t gid) {
    return AllOf(Field(&ImageInode::type, type), Field(&ImageInode::mode, mode),
                 Field(&ImageInode::uid, 0), Field(&ImageInode::gid, gid));
  };
  EXPECT_THAT(inodes[""], is("directory", 0755, 0));
  EXPECT_THAT(inodes["usr/bin/mount"], is("regular", kSetUserMode, 0));
  EXPECT_THAT(inodes["usr/bin/chage"], is("regular", kSetGroupMode, kShadow));
  EXPECT_THAT(inodes["usr/bin/perl"], is("regular", 0755, 0));
  EXPECT_EQ(inodes["usr/bin/perl"].number, inodes["usr/bin/perl5"].number);
  EXPECT_THAT(inodes["bin"], is("symlink", 0777, 0));
  EXPECT_THAT(inodes["abs"], is("symlink", 0777, 0));
  EXPECT_THAT(inodes["usr/share/doc"], is("regular", 0644, 0));
  EXPECT_THAT(inodes["var/lib/dpkg"], is("directory", 0755, 0));
  EXPECT_THAT(inodes["var/lib/dpkg/status"], is("regular", 0644, 0));
  EXPECT_THAT(inodes["var/local"], is("directory", kShared, kStaff));
  EXPECT_THAT(inodes["lib/system-a\\x2db.slice"], is("regular", 0644, 0));
  EXPECT_THAT(inodes["caf\xe9 au lait"], is("regular", 0644, 0));
  EXPECT_THAT(inodes["etc/dir-secret"], is("directory", kPrivate, 0));
  EXPECT_THAT(inodes["etc/dir-secret/key"], is("regular", kSecret, 0));

  for (std::string_view path :
       {"usr/bin/mount", "bin", "usr/bin", "var/local", "etc/dir-secret/key"}) {
    EXPECT_EQ(inodes[path].mtime, kTime) << path;
  }
  EXPECT_THAT(inodes["var/lib/dpkg"].mtime, Le(kEpoch));
}

TEST(MkrootfsTest, ALinkUpwardsStaysInTheTree) {
  ASSERT_OK_AND_ASSIGN(
      std::string image,
      Image("upwards", {Link("./var/up", TarKind::kSymlink, "../usr/share"),
                        File("./var/up/doc", "doc"),
                        // More levels than there are: the root is its own.
                        Link("./top", TarKind::kSymlink, "../../etc"),
                        File("./top/name", "name")}));
  ASSERT_OK_AND_ASSIGN(Inodes inodes,
                       InodesOf(image, {"usr/share/doc", "etc/name"}));
  EXPECT_EQ(inodes["usr/share/doc"].type, "regular");
  EXPECT_EQ(inodes["etc/name"].type, "regular");
}

TEST(MkrootfsTest, ThePathsThatNoPackageShipsAreMade) {
  ASSERT_OK_AND_ASSIGN(std::string image, Image("unshipped", SmallTree()));
  ASSERT_OK_AND_ASSIGN(
      Inodes inodes,
      InodesOf(image, {"etc/mtab", "usr/bin/sh", "usr/bin/awk", "etc/exports",
                       "var/lib/nfs/etab", "usr/local/bin"}));
  EXPECT_EQ(inodes["etc/mtab"].target, "/proc/self/mounts");
  EXPECT_EQ(inodes["usr/bin/sh"].target, "/bin/bash");
  EXPECT_EQ(inodes["usr/bin/awk"].target, "mawk");
  EXPECT_EQ(inodes["etc/exports"].type, "regular");
  EXPECT_THAT(inodes["etc/exports"].mtime, Le(kEpoch));
  EXPECT_EQ(inodes["var/lib/nfs/etab"].type, "regular");
  EXPECT_EQ(inodes["usr/local/bin"].type, "directory");
}

TEST(MkrootfsTest, TheSameInputsMakeTheSameImage) {
  ASSERT_OK_AND_ASSIGN(std::string one, Image("one", SmallTree()));
  ASSERT_OK_AND_ASSIGN(std::string two, Image("two", SmallTree()));
  ASSERT_OK_AND_ASSIGN(std::string first, ScriptReadFile(one));
  ASSERT_OK_AND_ASSIGN(std::string second, ScriptReadFile(two));
  // Not EXPECT_EQ, which would print them.
  EXPECT_TRUE(first == second);
  // Two images of one second would agree on the clock of the host as well.
  constexpr size_t kLastWrite = 1024 + 48;  // s_wtime, little-endian
  std::array<char, sizeof(uint32_t)> bytes = {};
  absl::c_copy(std::string_view(first).substr(kLastWrite, bytes.size()),
               bytes.begin());
  EXPECT_EQ(std::bit_cast<uint32_t>(bytes), kEpoch);
}

// The files of the host that the --tree tests add: a program and a module.
absl::StatusOr<std::string> Stage() {
  ASSIGN_OR_RETURN(std::string stage, ScriptNewDirectory("stage"));
  std::string runner = absl::StrCat(stage, "/runner");
  RETURN_IF_ERROR(ScriptWriteFile(runner, "a program"));
  RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, runner, 0555, /*flags=*/0));
  std::string module = absl::StrCat(stage, "/nfs4.0/const.py");
  RETURN_IF_ERROR(ScriptWriteFile(module, "a module"));
  RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, module, 0644, /*flags=*/0));
  return stage;
}

TEST(MkrootfsTreeTest, FilesOfTheHostAreAdded) {
  ASSERT_OK_AND_ASSIGN(std::string stage, Stage());
  std::string runner = absl::StrCat(stage, "/runner");
  ASSERT_OK_AND_ASSIGN(std::string image,
                       Image("tree", SmallTree(),
                             {"--tree", absl::StrCat("/opt/pynfs=", stage, "/"),
                              runner, absl::StrCat(stage, "/nfs4.0/const.py"),
                              "--tree", "/srv/=", runner}));
  ASSERT_OK_AND_ASSIGN(
      Inodes inodes,
      InodesOf(image, {"opt/pynfs/runner", "opt/pynfs/nfs4.0/const.py",
                       "srv/runner"}));
  EXPECT_THAT(
      inodes["opt/pynfs/runner"],
      AllOf(Field(&ImageInode::type, "regular"), Field(&ImageInode::mode, 0555),
            Field(&ImageInode::uid, 0), Field(&ImageInode::gid, 0),
            Field(&ImageInode::mtime, kEpoch)));
  EXPECT_THAT(
      inodes["opt/pynfs/nfs4.0/const.py"],
      AllOf(Field(&ImageInode::type, "regular"), Field(&ImageInode::mode, 0644),
            Field(&ImageInode::uid, 0), Field(&ImageInode::gid, 0)));
  EXPECT_EQ(inodes["srv/runner"].type, "regular");
}

TEST(MkrootfsTreeTest, APathOutsideTheTreeIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::string stage, Stage());
  EXPECT_THAT(Image("prefix", SmallTree(),
                    {"--tree", "/opt=other/", absl::StrCat(stage, "/runner")}),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("exit code 1"),
                             HasSubstr("does not start with other/"))));
  // It starts with the prefix and is a file.
  std::string prefix = absl::StrCat(stage, "/nfs4.0/");
  EXPECT_THAT(Image("escape", SmallTree(),
                    {"--tree", absl::StrCat("/opt=", prefix),
                     absl::StrCat(prefix, "../runner")}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("strips to an unsafe name")));
}

TEST(MkrootfsLinkTest, ALinkOutOfTheImageIsNotFollowed) {
  ASSERT_OK_AND_ASSIGN(std::string host, ScriptNewDirectory("host"));
  // As deep as a test's directory can be: a tar has no room for that path as a
  // link's target. A path through this process's descriptor is short.
  constexpr size_t kDeep = 100;
  std::string path = absl::StrCat(host, "/", std::string(kDeep, 'd'));
  ASSERT_THAT(ScriptWriteFile(path, "data of the host"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  std::string secret = absl::StrReplaceAll(
      ProcFdPath(file), {{"self", absl::StrCat(syscalls::getpid())}});
  ASSERT_OK_AND_ASSIGN(
      std::string image,
      Image("link", {Link("./link", TarKind::kSymlink, secret),
                     Link("./hard", TarKind::kHardLink, "./link"),
                     Link("./dangling", TarKind::kSymlink, "/nowhere"),
                     Link("./hard2", TarKind::kHardLink, "./dangling")}));
  ASSERT_OK_AND_ASSIGN(Inodes inodes, InodesOf(image, {"hard", "hard2"}));
  EXPECT_EQ(inodes["hard"].type, "symlink");
  EXPECT_EQ(inodes["hard2"].type, "symlink");
  EXPECT_THAT(Debugfs(image, "cat /hard"),
              IsOkAndHolds(Not(HasSubstr("data of the host"))));
}

TEST(MkrootfsRefusalTest, WhatNoImageCanHoldIsAnError) {
  struct Case {
    std::string name;
    std::vector<TarEntry> entries;
    std::string message;
  };
  for (const Case &test : std::vector<Case>{
           {.name = "missing",
            .entries = {Link("./a", TarKind::kHardLink, "./missing")},
            .message = "./a: a hard link to ./missing, which is no file"},
           {.name = "dotdot",
            .entries = {File("./a/..", "")},
            .message = "names no file in a directory"},
           {.name = "over",
            .entries = {Directory("./d/"), File("./d", "x")},
            .message = "./d: a file where a directory is"},
           {.name = "below",
            .entries = {File("./f", "x"), File("./f/g", "x")},
            .message = "f is not a directory"},
           {.name = "loop",
            .entries = {Link("./l", TarKind::kSymlink, "l"), File("./l/f", "")},
            .message = "too many links in l"},
           {.name = "quote",
            .entries = {File("./a\"b", "")},
            .message = "a path that debugfs cannot be told"}}) {
    EXPECT_THAT(
        Image(test.name, test.entries),
        StatusIs(absl::StatusCode::kInternal,
                 AllOf(HasSubstr("exit code 1"), HasSubstr(test.message))));
  }
}

TEST(MkrootfsRefusalTest, APackageNewerThanTheClockIsAnError) {
  // e2fsprogs would clamp its time: the snapshot moved and the epoch did not.
  EXPECT_THAT(
      Image("newer", {File("./f", "")}, {}, kTime - 1),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("--source-date-epoch")));
}

TEST(MkrootfsRefusalTest, ACommandLineUsedWronglyIsAnError) {
  struct Case {
    std::vector<std::string> args;
    std::string message;
  };
  for (const Case &test : std::vector<Case>{
           {.args = {"--flat", "t"}, .message = "--out is needed"},
           {.args = {"--flat", "t", "--out", "o"},
            .message = "--size is needed"},
           {.args = {"--flat", "t", "--out", "o", "--size", "9X"},
            .message = "not a size: 9X"},
           {.args = {"--flat", "t", "--out", "o", "--size", ""},
            .message = "not a size: "},
           {.args = {"--flat", "t", "--out", "o", "--size", "9999999999G"},
            .message = "not a size: 9999999999G"},
           {.args = {"--flat", "t", "--out", "o", "--base", "b"},
            .message = "--qemu-img is needed"},
           {.args = {"--flat", "t", "--flat", "t"},
            .message = "--flat is given twice"},
           {.args = {"--colour", "t"}, .message = "no such option: --colour"},
           {.args = {"--tree", "a=b"},
            .message = "--tree needs DESTINATION=PREFIX and a PATH"},
           {.args = {"--tree", "a", "b"},
            .message = "--tree needs DESTINATION=PREFIX and a PATH"}}) {
    EXPECT_THAT(Mkrootfs(test.args),
                IsOkAndHolds(FieldsAre(1, HasSubstr(test.message))));
  }
  EXPECT_THAT(RunScript(ScriptPathFromEnv("MKROOTFS"), {"--flat"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("--flat needs a value"))));
  EXPECT_THAT(RunScript(ScriptPathFromEnv("MKROOTFS"),
                        {"--flat", "t", "--out", "o", "--debugfs", "d",
                         "--source-date-epoch", "now"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("not a number: now"))));
}

constexpr size_t kBlock = 512;
// Where the partition of Disk begins, in blocks.
constexpr uint64_t kFirstBlock = 34;

void PutNumber(std::string &text, size_t offset, uint64_t number) {
  constexpr unsigned kByteBits = 8;
  constexpr uint64_t kByteMask = 0xff;
  for (size_t i = 0; i < sizeof(number); ++i) {
    text[offset + i] =
        static_cast<char>((number >> (i * kByteBits)) & kByteMask);
  }
}

// A disk with a GPT whose first partition holds `contents` and whose entry says
// it ends at `last_block`.
std::string Disk(std::string_view contents, uint64_t last_block) {
  constexpr size_t kEntriesBlock = 2;
  constexpr size_t kEntriesField = 72;
  constexpr size_t kFirstField = 32;
  std::string disk(kFirstBlock * kBlock, '\0');
  constexpr std::string_view kSignature = "EFI PART";
  disk.replace(kBlock, kSignature.size(), kSignature);
  PutNumber(disk, kBlock + kEntriesField, kEntriesBlock);
  size_t entry = kEntriesBlock * kBlock;
  PutNumber(disk, entry + kFirstField, kFirstBlock);
  PutNumber(disk, entry + kFirstField + sizeof(uint64_t), last_block);
  return absl::StrCat(disk, contents);
}

TEST(FirstPartitionTest, IsWhereTheFirstEntrySays) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("disks"));
  std::string path = absl::StrCat(directory, "/disk");
  ASSERT_THAT(ScriptWriteFile(path, Disk("", kFirstBlock)), IsOk());
  EXPECT_THAT(FirstPartition(path), IsOkAndHolds(kFirstBlock * kBlock));

  ASSERT_THAT(ScriptWriteFile(path, Disk("", kFirstBlock - 1)), IsOk());
  EXPECT_THAT(FirstPartition(path), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("is empty")));
  ASSERT_THAT(ScriptWriteFile(path, std::string(2 * kBlock, 'x')), IsOk());
  EXPECT_THAT(FirstPartition(path), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("has no GPT header")));
}

class DeriveTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        std::string image,
        Image("base",
              {Directory("./"), Directory("./etc/"),
               File("./etc/passwd", "root:x:0:0::/root:/bin/sh\n"),
               File("./etc/group", "root:x:0:\n"), Directory("./usr/"),
               Directory("./usr/bin/"), File("./usr/bin/mount", "mount")}));
    ASSERT_OK_AND_ASSIGN(std::string contents, ScriptReadFile(image));
    std::string raw = absl::StrCat(image, ".raw");
    uint64_t blocks = contents.size() / kBlock;
    ASSERT_THAT(ScriptWriteFile(raw, Disk(contents, kFirstBlock + blocks - 1)),
                IsOk());
    base_ = absl::StrCat(image, ".qcow2");
    ASSERT_THAT(Convert(raw, base_, "qcow2"), IsOk());
    ASSERT_OK_AND_ASSIGN(
        overlay_,
        Tar("overlay",
            {Directory("./usr/"), Directory("./usr/bin/"),
             File("./usr/bin/mount", "other"), Directory("./usr/sbin/"),
             File("./usr/sbin/rpcbind", "rpc", 04750, /*gid=*/7),
             Link("./usr/sbin/rpcbind.link", TarKind::kSymlink, "rpcbind"),
             Directory("./usr/share/doc/x/"),
             File("./usr/share/doc/x/copyright", "c")}));
  }

  static absl::Status Convert(const std::string &from, const std::string &to,
                              const std::string &format) {
    ASSIGN_OR_RETURN(ScriptOutcome outcome,
                     RunScript(ScriptPathFromEnv("QEMU_IMG"),
                               {"convert", "-O", format, from, to}));
    if (outcome.exit_code == 0) return absl::OkStatus();
    return InternalErrorBuilder() << "qemu-img: " << outcome.output;
  }

  // The image derived from the base, `name`, and its path.
  absl::StatusOr<std::string> Derive(
      std::string_view name, const std::vector<std::string> &more = {}) const {
    std::string out = absl::StrCat(overlay_, ".", name);
    std::vector<std::string> args = {
        "--base",        base_,
        "--qemu-img",    ScriptPathFromEnv("QEMU_IMG"),
        "--flat",        overlay_,
        "--out",         out,
        "--passwd-line", "_rpc:x:989:65534::/run/rpcbind:/usr/sbin/nologin",
        "--group-line",  "rpcgrp:x:990:"};
    args.insert(args.end(), more.begin(), more.end());
    ASSIGN_OR_RETURN(ScriptOutcome outcome, Mkrootfs(args));
    if (outcome.exit_code == 0 && outcome.output.empty()) return out;
    return InternalErrorBuilder()
           << "exit code " << outcome.exit_code << ": " << outcome.output;
  }

 private:
  std::string base_;
  std::string overlay_;
};

TEST_F(DeriveTest, WhatTheBaseLacksIsAdded) {
  ASSERT_OK_AND_ASSIGN(std::string derived, Derive("derived"));
  std::string raw = absl::StrCat(derived, ".raw");
  ASSERT_THAT(Convert(derived, raw, "raw"), IsOk());
  std::string image = absl::StrCat(raw, "?offset=", kFirstBlock * kBlock);
  ASSERT_OK_AND_ASSIGN(
      Inodes inodes,
      InodesOf(image, {"usr/sbin/rpcbind", "usr/sbin/rpcbind.link",
                       "usr/share/doc/x", "etc/passwd"}));
  EXPECT_THAT(
      inodes["usr/sbin/rpcbind"],
      AllOf(Field(&ImageInode::type, "regular"),
            Field(&ImageInode::mode, 04750), Field(&ImageInode::gid, 7)));
  EXPECT_THAT(Debugfs(image, "cat /usr/sbin/rpcbind"), IsOkAndHolds("rpc"));
  EXPECT_THAT(
      inodes["usr/sbin/rpcbind.link"],
      AllOf(Field(&ImageInode::type, "symlink"), Field(&ImageInode::mode, 0777),
            Field(&ImageInode::target, "rpcbind")));
  // What the base has stays, and documentation is left out.
  EXPECT_THAT(Debugfs(image, "cat /usr/bin/mount"), IsOkAndHolds("mount"));
  EXPECT_FALSE(inodes.contains("usr/share/doc/x"));

  EXPECT_THAT(Debugfs(image, "cat /etc/passwd"),
              IsOkAndHolds("root:x:0:0::/root:/bin/sh\n"
                           "_rpc:x:989:65534::/run/rpcbind:/usr/sbin/"
                           "nologin\n"));
  EXPECT_THAT(Debugfs(image, "cat /etc/group"),
              IsOkAndHolds("root:x:0:\nrpcgrp:x:990:\n"));
  for (std::string_view path : {"usr/sbin/rpcbind", "etc/passwd"}) {
    EXPECT_THAT(inodes[path], AllOf(Field(&ImageInode::ctime, kEpoch),
                                    Field(&ImageInode::mtime, kEpoch)))
        << path;
  }
}

TEST_F(DeriveTest, FilesOfTheHostAreAdded) {
  ASSERT_OK_AND_ASSIGN(std::string stage, Stage());
  ASSERT_OK_AND_ASSIGN(
      std::string derived,
      Derive("files", {"--tree", "/opt/=", absl::StrCat(stage, "/runner")}));
  std::string raw = absl::StrCat(derived, ".raw");
  ASSERT_THAT(Convert(derived, raw, "raw"), IsOk());
  EXPECT_THAT(Debugfs(absl::StrCat(raw, "?offset=", kFirstBlock * kBlock),
                      "cat /opt/runner"),
              IsOkAndHolds("a program"));
}

// debugfs exits 0 all the same.
TEST_F(DeriveTest, AFileTheBaseHasNoRoomForIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string stage, Stage());
  std::string large = absl::StrCat(stage, "/large");
  constexpr size_t kMoreThanTheBase = size_t{33} << 20;
  ASSERT_THAT(ScriptWriteFile(large, std::string(kMoreThanTheBase, 'x')),
              IsOk());
  EXPECT_THAT(
      Derive("full", {"--tree", "/opt/=", large}),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr("exit code 1"), HasSubstr("debugfs failed"))));
}

TEST_F(DeriveTest, TheSameInputsMakeTheSameImage) {
  ASSERT_OK_AND_ASSIGN(std::string one, Derive("one"));
  ASSERT_OK_AND_ASSIGN(std::string two, Derive("two"));
  ASSERT_OK_AND_ASSIGN(std::string first, ScriptReadFile(one));
  ASSERT_OK_AND_ASSIGN(std::string second, ScriptReadFile(two));
  EXPECT_TRUE(first == second);
}

}  // namespace
}  // namespace dcfs
