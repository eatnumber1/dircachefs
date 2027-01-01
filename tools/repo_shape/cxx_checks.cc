// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/cxx_checks.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/code_search.h"
#include "tools/repo_shape/function_bodies.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

constexpr std::array<std::string_view, 3> kProduct = {"bedrock/", "dcfs/",
                                                      "fusewire/"};

bool IsOfTests(std::string_view path) {
  return path.ends_with("_test.cc") || absl::StrContains(path, "/testonly/");
}

constexpr std::string_view kStepsList = "tools/repo_shape_blocking_steps.txt";
constexpr Rule kStepsRule("docs/rules/style/no-blocking-in-coroutines.md");

// A source and a function in it.
using Place = std::pair<std::string, std::string>;

int NumberOf(size_t index) { return static_cast<int>(index) + 1; }

std::string At(std::string_view path, size_t index) {
  return absl::StrCat(path, ":", NumberOf(index));
}

// What a line of code may not hold: the first group of `pattern` is what the
// message names.
struct Banned {
  const RE2 &pattern;
  Literal what;
  Literal fix;
  Rule rule;
};

// A refusal for each line of `files`, their comments and literals left out,
// that holds what `banned` says.
std::vector<Refusal> RefuseInCode(const std::vector<SourceFile> &files,
                                  const Banned &banned) {
  std::vector<Refusal> refusals;
  for (const SourceFile &file : files) {
    std::string code = CodeText(file.text);
    std::vector<std::string_view> lines = TextLines(code);
    for (size_t i = 0; i < lines.size(); ++i) {
      std::string found;
      if (!RE2::PartialMatch(lines[i], banned.pattern, &found)) continue;
      refusals.emplace_back(
          Phrase::About(At(file.path, i), banned.what, " (", found, ")"),
          Phrase(banned.fix), banned.rule);
    }
  }
  return refusals;
}

// The names that a string may not be, or begin with, in the product's code.
bool IsFilesystemName(std::string_view word) {
  static constexpr std::array<std::string_view, 35> kNames = {
      "9p",    "bcachefs", "btrfs",   "ceph",     "cifs",    "ecryptfs",
      "erofs", "exfat",    "ext2",    "ext3",     "ext4",    "f2fs",
      "fat",   "fuseblk",  "gfs2",    "hfs",      "hfsplus", "iso9660",
      "jfs",   "msdos",    "nfs",     "nfs4",     "nilfs2",  "ntfs",
      "ntfs3", "ocfs2",    "overlay", "reiserfs", "smb3",    "squashfs",
      "tmpfs", "udf",      "vfat",    "xfs",      "zfs"};
  return absl::c_contains(kNames, word);
}

// Names that are no backing's: the mounts whose options name a layer below, and
// the mount that dcfs makes for itself.
bool MayName(std::string_view path, std::string_view name) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 5>
      kAllowed = {{{"bedrock/proc_status.cc", "overlay"},
                   {"dcfs/mounts_below.cc", "ecryptfs"},
                   {"dcfs/mounts_below.cc", "fuseblk"},
                   {"dcfs/mounts_below.cc", "overlay"},
                   {"dcfs/superblock_probe.cc", "tmpfs"}}};
  return absl::c_contains(kAllowed, std::pair(path, name));
}

// The files that choose nothing: the definitions of the ioctls, and those that
// know the cache's own disk. And backing_filesystem, the one place that holds
// the choices.
bool HoldsFilesystemChoices(std::string_view path) {
  static constexpr std::array<std::string_view, 6> kFiles = {
      "bedrock/ioctl_requests.h",  "dcfs/backing_filesystem.cc",
      "dcfs/backing_filesystem.h", "dcfs/cache_fs_regime.cc",
      "dcfs/cache_fs_regime.h",    "dcfs/xfs_generation.cc"};
  return absl::c_contains(kFiles, path);
}

// Whether `code` has a constant of one file system: its magic number, by name
// or, for the common ones, as a number, or one of btrfs, XFS or ext4. procfs
// and fusectl back nothing.
bool HasFilesystemConstant(std::string_view code) {
  static const absl::NoDestructor<RE2> kSuperMagic(
      R"(\b([A-Z0-9_]+)_SUPER_MAGIC\b)");
  static const absl::NoDestructor<RE2> kConstant(
      R"(\b(?:CIFS|SMB2)_MAGIC_NUMBER\b|\b(?:BTRFS|XFS|EXT4)_[A-Z])"
      R"(|\b0x0*(?i:ef53|58465342|9123683e|ca451a4e|f2f52010|2fc12fc1)"
      R"(|01021994|794c7630|6969)[uUlL]*\b)");
  std::string_view rest = code;
  std::string_view name;
  while (RE2::FindAndConsume(&rest, *kSuperMagic, &name)) {
    if (name != "PROC" && name != "FUSE_CTL") return true;
  }
  return RE2::PartialMatch(code, *kConstant);
}

// `line` still has its strings.
bool HasFilesystemName(std::string_view path, std::string_view line) {
  static const absl::NoDestructor<RE2> kFirstWord(R"re("([a-z0-9]+))re");
  std::string_view name;
  while (RE2::FindAndConsume(&line, *kFirstWord, &name)) {
    if (IsFilesystemName(name) && !MayName(path, name)) return true;
  }
  return false;
}

int CountFilesystemLines(const SourceFile &file) {
  std::string code = CodeText(file.text);
  std::string with_strings = WithoutComments(file.text);
  std::vector<std::string_view> code_lines = TextLines(code);
  std::vector<std::string_view> string_lines = TextLines(with_strings);
  int count = 0;
  for (size_t i = 0; i < code_lines.size(); ++i) {
    if (HasFilesystemConstant(code_lines[i]) ||
        HasFilesystemName(file.path, string_lines[i])) {
      ++count;
    }
  }
  return count;
}

}  // namespace

std::vector<Refusal> ProjectPrefix(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kPrefixed(R"(\b(Dcfs[A-Z]\w*))");
  return RefuseInCode(
      FilesOf(tree,
              [](std::string_view path) {
                return IsCxxFile(path) && IsBelowOneOf(path, kProduct);
              }),
      {.pattern = *kPrefixed,
       .what = "has a name that begins with `Dcfs` (a name says what "
               "distinguishes the thing and never repeats the namespace)",
       .fix =
           "rename it without the Dcfs prefix; a project-name word goes in a "
           "comment",
       .rule = Rule("docs/rules/style/name-never-repeats-namespace.md")});
}

std::vector<Refusal> FilesystemChoices(const SourceTree &tree) {
  return CompareCounts(
      tree,
      CountsOf(FilesOf(tree,
                       [](std::string_view path) {
                         return IsCxxFile(path) &&
                                IsBelowOneOf(path, kProduct) &&
                                !IsOfTests(path) &&
                                !HoldsFilesystemChoices(path);
                       }),
               CountFilesystemLines),
      {.list = "tools/repo_shape_filesystem_choices.txt",
       .what = "line(s) that name one file system",
       .fix = "do what works on any file system as the generic default, and "
              "put the exception for this one in the place that holds them all",
       .rule = Rule("docs/rules/design/filesystem-choices-in-one-place.md")});
}

std::vector<Refusal> BlockingSteps(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kBlocking(R"(\b(Blocking)\b)");
  absl::btree_set<Place> listed;
  std::vector<Refusal> refusals;
  for (const std::vector<std::string> &row : TableRows(tree, kStepsList)) {
    constexpr size_t kFields = 3;  // path, function, reason
    if (row.size() == kFields && !absl::c_linear_search(row, "") &&
        listed.emplace(row[0], row[1]).second) {
      continue;
    }
    refusals.emplace_back(
        Phrase::About(kStepsList, "has the row `", absl::StrJoin(row, " | "),
                      "`, which gives no reason or is there twice"),
        Phrase("write one row `path | function | reason` for it"), kStepsRule);
  }
  absl::btree_set<Place> unused = listed;
  for (const SourceFile &file : FilesOf(tree, [](std::string_view path) {
         return IsCxxFile(path) && path.starts_with("dcfs/") &&
                !IsOfTests(path);
       })) {
    std::string code = CodeText(file.text);
    std::vector<FunctionBody> bodies = FunctionBodies(code);
    for (const CodeMatch &match : MatchesOf(code, *kBlocking)) {
      Place place(file.path, FunctionAround(bodies, match.begin));
      unused.erase(place);
      if (listed.contains(place)) continue;
      refusals.emplace_back(
          Phrase::About(absl::StrCat(file.path, ":", LineOf(code, match.begin)),
                        "names co::Blocking in `", place.second,
                        "` (a request waits for the calls of co::syscalls)"),
          Phrase("await the wrapper of co::syscalls, and add to ringwork the "
                 "one that is missing; a step that has to stay on one thread "
                 "gets a row `path | function | reason` in ",
                 kStepsList),
          kStepsRule);
    }
  }
  for (const auto &[path, function] : unused) {
    refusals.emplace_back(
        Phrase::About(kStepsList, "lists ", path, " | ", function,
                      ", which does not name co::Blocking"),
        Phrase("remove the row"), kStepsRule);
  }
  return refusals;
}

std::vector<Refusal> BelievedLocks(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kBelieved(
      R"(\b(ABSL_ASSERT_(?:EXCLUSIVE|SHARED)_LOCK)"
      R"(|ABSL_NO_THREAD_SAFETY_ANALYSIS)"
      R"(|assert_(?:exclusive|shared)_lock|assert_(?:shared_)?capability)"
      R"(|no_thread_safety_analysis)\b)");
  return RefuseInCode(
      FilesOf(tree,
              [](std::string_view path) {
                return IsCxxFile(path) && path.starts_with("dcfs/") &&
                       !IsOfTests(path) && path != "dcfs/disk_wait.h";
              }),
      {.pattern = *kBelieved,
       .what = "has clang believe that a lock is held",
       .fix = "require the lock of the caller "
              "(ABSL_EXCLUSIVE_LOCKS_REQUIRED); what begins with no lock is a "
              "friend of NoLockHeld (dcfs/disk_wait.h)",
       .rule = Rule("docs/rules/design/coroutine-ready-rules.md")});
}

}  // namespace dcfs
