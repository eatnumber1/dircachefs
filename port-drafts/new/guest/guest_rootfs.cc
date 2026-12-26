// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest_rootfs.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "third_party/debian/rootfs_tree.h"
#include "third_party/debian/tar_entries.h"

namespace dcfs {
namespace {

constexpr mode_t kProgramMode = 0755;
constexpr mode_t kDataMode = 0644;

// The directories under which Bazel lays the files of these repositories
// (Bazel 9.2.0). Its format is no interface, so a file that is not under one
// is an error here.
constexpr std::string_view kXfstestsMark = "+http_archive+xfstests/";
constexpr std::string_view kTclLibraryMark = "+http_archive+tcl/library/";
constexpr std::string_view kSqliteMark = "+http_archive+sqlite_src/";

struct User {
  std::string_view name;
  uid_t id;
  std::string_view home;
};

std::string_view LastComponent(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

// The part of `path` after `mark`.
absl::StatusOr<std::string_view> After(std::string_view path,
                                       std::string_view mark) {
  size_t at = path.find(mark);
  if (at == std::string_view::npos) {
    return InvalidArgumentErrorBuilder()
           << path << ": no " << mark << " in the path";
  }
  return path.substr(at + mark.size());
}

absl::StatusOr<mode_t> ModeFor(std::string_view path) {
  constexpr mode_t kAnyExecute = S_IXUSR | S_IXGRP | S_IXOTH;
  ASSIGN_OR_RETURN(struct stat attributes,
                   BackingFstatat(DirFd::kCwd, path));
  return (attributes.st_mode & kAnyExecute) == 0 ? kDataMode : kProgramMode;
}

// A tree and the time of each file in it.
class Stage {
 public:
  explicit Stage(int64_t epoch) : epoch_(epoch), tree_(epoch) {}

  absl::Status Copy(std::string_view name, std::string_view source,
                    mode_t mode) {
    return tree_.AddHostFile(name, source, mode);
  }
  absl::Status Text(std::string_view name, std::string_view text) {
    return Add(name, TarKind::kFile, kDataMode, text, "");
  }
  absl::Status Link(std::string_view name, std::string_view target) {
    return Add(name, TarKind::kSymlink, /*mode=*/0, "", target);
  }
  absl::Status Directory(std::string_view name, mode_t mode) {
    return Add(name, TarKind::kDirectory, mode, "", "");
  }

  const RootfsTree &tree() const { return tree_; }
  RootfsTree Finish() && { return std::move(tree_); }

 private:
  absl::Status Add(std::string_view name, TarKind kind, mode_t mode,
                   std::string_view contents, std::string_view target) {
    return tree_.Add({.name = std::string(name),
                      .kind = kind,
                      .mode = mode,
                      .uid = 0,
                      .gid = 0,
                      .mtime = epoch_,
                      .contents = contents,
                      .target = std::string(target)});
  }

  int64_t epoch_;
  RootfsTree tree_;
};

// Adds what is at `path` of the Debian tree, `name` in it; a directory goes to
// `directories` for its contents.
absl::Status StageDebianEntry(
    std::string_view tree, std::string_view name, std::string path,
    Stage &stage,
    std::vector<std::pair<std::string, std::string>> &directories) {
  ASSIGN_OR_RETURN(struct stat attributes,
                   BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  if (S_ISLNK(attributes.st_mode)) {
    ASSIGN_OR_RETURN(std::string target, syscalls::readlink(path));
    if (!target.starts_with('/')) return stage.Link(name, target);
    // The tree has no such link, so it is the sandbox's. No other is followed:
    // a file of the host would come into the image.
    std::string expected = absl::StrCat("/", LastComponent(tree), "/", name);
    if (!target.ends_with(expected)) {
      return InvalidArgumentErrorBuilder()
             << path << ": absolute link to " << target << ", which is not "
             << expected
             << " in the tree's output; fix: make the link relative in the "
                "tree (third_party/debian's tree_links) or drop the package "
                "that makes it";
    }
    path = std::move(target);
    ASSIGN_OR_RETURN(attributes,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    if (S_ISLNK(attributes.st_mode)) {
      ASSIGN_OR_RETURN(std::string own_target, syscalls::readlink(path));
      return stage.Link(name, own_target);
    }
  }
  if (S_ISDIR(attributes.st_mode)) {
    RETURN_IF_ERROR(stage.Directory(name, kProgramMode));
    directories.emplace_back(std::string(name), std::move(path));
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(mode_t mode, ModeFor(path));
  return stage.Copy(name, path, mode);
}

absl::Status StageDebian(std::string_view tree, Stage &stage) {
  tree = absl::StripSuffix(tree, "/");
  for (std::string_view name : {"bin", "sbin", "lib", "lib64"}) {
    RETURN_IF_ERROR(stage.Link(name, absl::StrCat("usr/", name)));
  }
  // The name of each directory in the tree, and its path.
  std::vector<std::pair<std::string, std::string>> directories = {
      {"", std::string(tree)}};
  while (!directories.empty()) {
    auto [directory, path] = std::move(directories.back());
    directories.pop_back();
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(path));
    for (const std::string &last : names) {
      std::string name =
          absl::StrCat(directory, directory.empty() ? "" : "/", last);
      // su of util-linux asks PAM, which has no configuration here and refuses
      // every user. The one of busybox reads /etc/passwd.
      if (name == "usr/bin/su") continue;
      RETURN_IF_ERROR(StageDebianEntry(
          tree, name, absl::StrCat(path, "/", last), stage, directories));
    }
  }
  // An alternatives link, which gawk's postinst makes.
  return stage.Link("usr/bin/awk", "gawk");
}

absl::Status StageBusybox(const std::string &busybox, Stage &stage) {
  RETURN_IF_ERROR(stage.Copy("bin/busybox", busybox, kProgramMode));
  const std::string command[] = {busybox, "--list-full"};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(busybox, command, Capture::kStdout));
  if (run.wait_status != 0) {
    return InternalErrorBuilder()
           << busybox << " --list-full: wait status " << run.wait_status;
  }
  absl::btree_set<std::string> taken;
  for (const auto &[path, index] : stage.tree().paths()) {
    std::string_view name = LastComponent(path);
    std::string_view directory =
        absl::StripSuffix(std::string_view(path), name);
    if (directory == "bin/" || directory == "sbin/" ||
        directory == "usr/bin/" || directory == "usr/sbin/") {
      taken.emplace(name);
    }
  }
  absl::btree_set<std::string> applets =
      absl::StrSplit(run.output, '\n', absl::SkipEmpty());
  for (const std::string &applet : applets) {
    if (!taken.emplace(LastComponent(applet)).second) continue;
    std::string target;
    for (auto i = std::ranges::count(applet, '/'); i > 0; --i) {
      target += "../";
    }
    RETURN_IF_ERROR(stage.Link(applet, absl::StrCat(target, "bin/busybox")));
  }
  return absl::OkStatus();
}

absl::Status StageEtc(std::string_view hostname, std::span<const User> users,
                      std::string_view shell, Stage &stage) {
  std::string passwd;
  std::string group;
  for (const User &user : users) {
    absl::StrAppendFormat(&passwd, "%1$s:x:%2$d:%2$d::%3$s:%4$s\n", user.name,
                          user.id, user.home, shell);
    absl::StrAppendFormat(&group, "%s:x:%d:\n",
                          user.name == "root" ? "wheel" : user.name, user.id);
  }
  absl::StrAppend(&group, "root:x:0:\n");
  RETURN_IF_ERROR(stage.Text("etc/passwd", passwd));
  RETURN_IF_ERROR(stage.Text("etc/group", group));
  RETURN_IF_ERROR(stage.Text("etc/hostname", absl::StrCat(hostname, "\n")));
  RETURN_IF_ERROR(
      stage.Text("etc/hosts", "127.0.0.1 localhost\n::1 localhost\n"));
  return stage.Link("etc/mtab", "/proc/self/mounts");
}

absl::Status StageMountPoints(std::span<const std::string_view> names,
                              Stage &stage) {
  constexpr mode_t kSharedMode = 01777;
  for (std::string_view name : names) {
    RETURN_IF_ERROR(stage.Directory(name, kProgramMode));
  }
  return stage.Directory("tmp", kSharedMode);
}

// Whether a file of xfstests is a test: 001, 001-name.
bool IsTestName(std::string_view name) {
  constexpr size_t kDigits = 3;
  return name.size() >= kDigits &&
         std::ranges::all_of(name.substr(0, kDigits), absl::ascii_isdigit) &&
         std::ranges::all_of(name.substr(kDigits), [](char c) {
           return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '-';
         });
}

// The line of a test in group.list, or none if the test has no line that says
// its groups.
std::string GroupLine(std::string_view name, std::string_view test) {
  for (std::string_view line : absl::StrSplit(test, '\n')) {
    if (!absl::ConsumePrefix(&line, "_begin_fstest")) continue;
    if (!line.empty() && !absl::ascii_isspace(static_cast<unsigned char>(line.front()))) continue;
    return absl::StrCat(absl::StripTrailingAsciiWhitespace(absl::StrCat(
                            name, " ", absl::StripAsciiWhitespace(line))),
                        "\n");
  }
  return "";
}

absl::Status StageXfstestsFiles(std::span<const std::string> files,
                                Stage &stage) {
  // What xfstests' Makefile has tools/mkgroupfile write.
  std::string groups =
      "# QA groups control file, generated by mkguest_rootfs from\n"
      "# each test's _begin_fstest line (tools/mkgroupfile).\n\n";
  absl::btree_map<std::string, std::string> generic;
  for (const std::string &path : files) {
    ASSIGN_OR_RETURN(std::string_view name, After(path, kXfstestsMark));
    ASSIGN_OR_RETURN(mode_t mode, ModeFor(path));
    std::string_view in_tests = name;
    bool is_test = absl::ConsumePrefix(&in_tests, "tests/") &&
                   IsTestName(LastComponent(name));
    // `check` runs a test as a program.
    if (is_test || name == "check") mode = kProgramMode;
    RETURN_IF_ERROR(stage.Copy(absl::StrCat("xfstests/", name), path, mode));
    if (is_test && absl::ConsumePrefix(&in_tests, "generic/") &&
        !absl::StrContains(in_tests, '/')) {
      generic.emplace(in_tests, path);
    }
  }
  for (const auto &[name, path] : generic) {
    ASSIGN_OR_RETURN(std::string test, ReadFileToString(path));
    groups += GroupLine(name, test);
  }
  return stage.Text("xfstests/tests/generic/group.list", groups);
}

// Where the program of a target of @xfstests goes, below /xfstests.
absl::StatusOr<std::string> HelperPlace(std::string_view name) {
  std::string_view source = name;
  if (absl::ConsumePrefix(&source, "helper_vfs_")) {
    return absl::StrCat("src/vfs/", source);
  }
  if (absl::ConsumePrefix(&source, "helper_aio-dio-regress_")) {
    return absl::StrCat("src/aio-dio-regress/", source);
  }
  if (absl::ConsumePrefix(&source, "helper_")) {
    return absl::StrCat("src/", source);
  }
  if (name == "fsstress" || name == "fsx" || name == "aio-stress") {
    return absl::StrCat("ltp/", name);
  }
  return InvalidArgumentErrorBuilder() << name << ": not a helper program";
}

// Whether SQLite's tests read a file, by its path in the repository.
bool IsSqliteTestFile(std::string_view name) {
  if (!absl::ConsumePrefix(&name, "test/") || absl::StrContains(name, '/')) {
    return false;
  }
  constexpr std::string_view kEndings[] = {".test", ".tcl", ".db", ".sql",
                                           ".in"};
  return std::ranges::any_of(
      kEndings, [&](std::string_view ending) { return name.ends_with(ending); });
}

// `bytes` in whole units, rounded up.
int64_t RoundUp(int64_t bytes, int64_t unit) {
  return (bytes + unit - 1) / unit * unit;
}

// The bytes `tree` takes in ext4, in whole blocks.
int64_t TreeBytes(const RootfsTree &tree) {
  constexpr int64_t kBlock = 4096;
  // An entry has a head of 8 bytes before the name, and "." and ".." take 24.
  constexpr int64_t kEntryHead = 8;
  constexpr int64_t kDotEntries = 24;
  // A longer target is not in the inode.
  constexpr size_t kLongestTargetInInode = 59;
  // The bytes of the entries of each directory; the root is the empty path.
  absl::btree_map<std::string, int64_t> directories = {{"", kDotEntries}};
  int64_t total = 0;
  for (const auto &[path, index] : tree.paths()) {
    std::string_view name = LastComponent(path);
    std::string_view parent = absl::StripSuffix(
        absl::StripSuffix(std::string_view(path), name), "/");
    directories[parent] += kEntryHead + static_cast<int64_t>(name.size());
    const RootfsNode &node = tree.node(index);
    if (node.kind == TarKind::kDirectory) {
      directories[path] += kDotEntries;
    } else if (node.target.size() > kLongestTargetInInode) {
      total += kBlock;
    } else {
      total += RoundUp(node.size, kBlock);
    }
  }
  for (const auto &[path, bytes] : directories) total += RoundUp(bytes, kBlock);
  return total;
}

}  // namespace

absl::StatusOr<RootfsTree> XfstestsTree(const XfstestsInputs &inputs,
                                        int64_t epoch) {
  // The users the tests expect (xfstests' README, step 6). bash is their
  // shell: that of busybox runs its own applets in place of coreutils'.
  constexpr User kUsers[] = {{"root", 0, "/root"},
                             {"nobody", 65534, "/"},
                             {"daemon", 2, "/"},
                             {"fsgqa", 123456, "/home/fsgqa"},
                             {"123456-fsgqa", 123457, "/home/123456-fsgqa"},
                             {"fsgqa2", 123458, "/home/fsgqa2"}};
  constexpr std::string_view kMountPoints[] = {"proc",
                                               "sys",
                                               "dev",
                                               "mnt/test",
                                               "mnt/scratch",
                                               "cache",
                                               "src",
                                               "root",
                                               "home/fsgqa",
                                               "home/123456-fsgqa",
                                               "home/fsgqa2",
                                               "run",
                                               "var/tmp",
                                               "usr/local/bin",
                                               "xfstests/results"};
  Stage stage(epoch);
  // First, for the merged-usr links, which busybox's /bin/sh goes through.
  RETURN_IF_ERROR(StageDebian(inputs.debian, stage));
  RETURN_IF_ERROR(StageBusybox(inputs.busybox, stage));
  RETURN_IF_ERROR(StageXfstestsFiles(inputs.xfstests, stage));
  for (const std::string &path : inputs.helpers) {
    ASSIGN_OR_RETURN(std::string place, HelperPlace(LastComponent(path)));
    RETURN_IF_ERROR(
        stage.Copy(absl::StrCat("xfstests/", place), path, kProgramMode));
  }
  RETURN_IF_ERROR(StageEtc("dcfs-xfstests", kUsers, "/bin/bash", stage));
  for (const std::string &path : inputs.lists) {
    RETURN_IF_ERROR(
        stage.Copy(absl::StrCat("xfstests/dcfs/", LastComponent(path)), path,
                   kDataMode));
  }
  for (const auto &[name, path] : inputs.wrappers) {
    RETURN_IF_ERROR(stage.Copy(absl::StrCat("usr/local/bin/", name), path,
                               kProgramMode));
  }
  RETURN_IF_ERROR(StageMountPoints(kMountPoints, stage));
  return std::move(stage).Finish();
}

absl::StatusOr<RootfsTree> SqliteTree(const SqliteInputs &inputs,
                                      int64_t epoch) {
  constexpr User kUsers[] = {{"root", 0, "/root"}};
  constexpr std::string_view kMountPoints[] = {
      "proc", "sys", "dev", "mnt/test", "mnt/scratch", "cache", "root"};
  Stage stage(epoch);
  RETURN_IF_ERROR(StageBusybox(inputs.busybox, stage));
  RETURN_IF_ERROR(
      stage.Copy("sqlite/testfixture", inputs.testfixture, kProgramMode));
  for (const std::string &path : inputs.tcl_library) {
    ASSIGN_OR_RETURN(std::string_view name, After(path, kTclLibraryMark));
    // The library path that Tcl is built with (third_party/tcl/BUILD.tcl).
    RETURN_IF_ERROR(
        stage.Copy(absl::StrCat("usr/lib/tcl8.6/", name), path, kDataMode));
  }
  bool any = false;
  for (const std::string &path : inputs.tests) {
    ASSIGN_OR_RETURN(std::string_view name, After(path, kSqliteMark));
    if (!IsSqliteTestFile(name)) continue;
    RETURN_IF_ERROR(
        stage.Copy(absl::StrCat("sqlite/", name), path, kDataMode));
    any = true;
  }
  if (!any) {
    return InvalidArgumentErrorBuilder() << "no SQLite test files staged";
  }
  RETURN_IF_ERROR(StageEtc("dcfs-sqlite", kUsers, "/bin/sh", stage));
  RETURN_IF_ERROR(StageMountPoints(kMountPoints, stage));
  return std::move(stage).Finish();
}

int64_t ImageBytes(const RootfsTree &tree, int64_t margin) {
  constexpr int64_t kMebibyte = 1 << 20;
  // A sixteenth more is for what mke2fs keeps besides: of the inode tables, a
  // 256-byte inode for each 16 KiB (mke2fs.conf), that is a sixty-fourth, and
  // the bitmaps and descriptors are less than that.
  constexpr int64_t kOverheadPart = 16;
  int64_t bytes = TreeBytes(tree);
  return RoundUp(bytes + (bytes / kOverheadPart) + margin, kMebibyte);
}

}  // namespace dcfs
