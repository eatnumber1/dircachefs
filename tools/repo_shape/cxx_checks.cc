// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/cxx_checks.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/comment_text.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

constexpr std::array<std::string_view, 3> kProduct = {"bedrock/", "dcfs/",
                                                      "fusewire/"};
constexpr std::array<std::string_view, 6> kOurs = {
    "bedrock/", "bench/", "dcfs/", "fusewire/", "test/", "tools/"};

constexpr std::string_view kUnseededList = "tools/repo_shape_unseeded.txt";
constexpr Rule kUnseededRule(
    "docs/rules/process/nonreproducible-failure-ratchet.md");

bool IsOurCxx(std::string_view path) {
  return IsCxxFile(path) &&
         (IsBelowOneOf(path, kOurs) || path.starts_with("examples/"));
}

// Our C++ without the examples and the known-bad inputs of the matchers.
bool IsCheckedCxx(std::string_view path) {
  return IsCxxFile(path) && IsBelowOneOf(path, kOurs) &&
         !path.starts_with("tools/style_matchers/");
}

bool IsOfTests(std::string_view path) {
  return path.ends_with("_test.cc") || absl::StrContains(path, "/testonly/");
}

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

int CountMatches(std::string_view text, const RE2 &pattern) {
  int count = 0;
  while (RE2::FindAndConsume(&text, pattern)) ++count;
  return count;
}

// Whether a comment on the line at `index`, or in the block just above it and
// above the lines of `uses` that come before it, speaks of a key.
bool SaysWhyKeysStay(const CommentLines &comments,
                     const std::vector<bool> &uses, size_t index) {
  static const absl::NoDestructor<RE2> kKey(R"((?i)\bkeys?\b)");
  auto same_line = comments.find(NumberOf(index));
  if (same_line != comments.end() &&
      RE2::PartialMatch(same_line->second.text, *kKey)) {
    return true;
  }
  while (index > 0 && uses[index - 1]) --index;
  while (index > 0) {
    auto above = comments.find(NumberOf(--index));
    if (above == comments.end() || !above->second.alone) return false;
    if (RE2::PartialMatch(above->second.text, *kKey)) return true;
  }
  return false;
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

bool HasCommaOutsideBrackets(std::string_view arguments) {
  int depth = 0;
  for (char c : arguments) {
    if (absl::StrContains("([{", c)) ++depth;
    if (absl::StrContains(")]}", c)) --depth;
    if (c == ',' && depth == 0) return true;
  }
  return false;
}

// `std::vector<T> name(size);` and `std::string name(size, '\0');`. A pair of
// iterators has a comma. What is not indented is no local, and a name that
// begins with a capital is a method's.
bool IsBufferSizedOnce(std::string_view line) {
  static const absl::NoDestructor<RE2> kVector(
      R"(std::vector<.+>\s+[a-z_]\w*\((.*)\);)");
  static const absl::NoDestructor<RE2> kString(
      R"(std::string\s+\w+\(.*,\s*'\\0'\);)");
  if (!line.starts_with(' ')) return false;
  std::string_view arguments;
  return RE2::PartialMatch(line, *kString) ||
         (RE2::PartialMatch(line, *kVector, &arguments) &&
          !HasCommaOutsideBrackets(arguments));
}

// The words that give tests as a reason, or empty. A sentence about the test
// suite does not.
std::string_view TestReason(std::string_view comment) {
  static const absl::NoDestructor<RE2> kReason(
      R"((?i)(\bonly (?:in|for|by|used (?:in|by|for)) )"
      R"((?:the |unit |these |our )?tests?\b)"
      R"(|\btest[- ]only\b|\bfor testing\b)"
      R"(|\b(?:so|in order) (?:that )?(?:a |the |unit )?tests? )"
      R"((?:can|may|could|are|is)\b)"
      R"(|\ba tests? that\b|ForTest|_for_test))");
  static const absl::NoDestructor<RE2> kForTests(
      R"((?i)\b(for (?:the |unit |these |our )?tests?)\b(\s+suite)?)");
  std::string_view found;
  if (RE2::PartialMatch(comment, *kReason, &found)) return found;
  std::string_view suite;
  while (RE2::FindAndConsume(&comment, *kForTests, &found, &suite)) {
    if (suite.empty()) return found;
  }
  return "";
}

// What the comment of line `number` says, without what opens and closes it.
std::string_view WordsOf(const CommentLines &comments, int number) {
  auto comment = comments.find(number);
  if (comment == comments.end()) return "";
  constexpr std::string_view kMarks = " \t\r/*";
  std::string_view text = comment->second.text;
  text.remove_prefix(std::min(text.find_first_not_of(kMarks), text.size()));
  return text.substr(0, text.find_last_not_of(kMarks) + 1);
}

// The words that say that code is for a case that never comes, or empty.
std::string Confession(std::string_view comment) {
  static const absl::NoDestructor<RE2> kConfession(
      R"((?i)\b((?:cannot|can't|shouldn't)\s+happen|just\s+in\s+case|)"
      R"(be\s+exact\s+anyway|defensive|paranoia|for\s+safety)\b)");
  std::string found;
  RE2::PartialMatch(comment, *kConfession, &found);
  return found;
}

// The rows of tools/repo_shape_unseeded.txt: a path, or a directory with its
// `/`, and the reason.
bool MayBeUnseeded(const std::vector<std::vector<std::string>> &rows,
                   std::string_view path) {
  return absl::c_any_of(rows, [path](const std::vector<std::string> &row) {
    return row[0] == path ||
           (row[0].ends_with('/') && path.starts_with(row[0]));
  });
}

bool IsScriptOrCode(std::string_view path) {
  static constexpr std::array<std::string_view, 7> kSuffixes = {
      ".awk", ".c", ".cc", ".h", ".py", ".sh", "/init"};
  return absl::c_any_of(kSuffixes, [path](std::string_view suffix) {
    return path.ends_with(suffix);
  });
}

bool BeginsAComment(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  return line.starts_with('#') || line.starts_with("//") ||
         line.starts_with("/*") || line.starts_with('*');
}

// The lines of `file`, in any language, that read a source whose bytes nobody
// can say beforehand.
std::vector<Refusal> RandomSourcesRead(const SourceFile &file) {
  static const absl::NoDestructor<RE2> kSource(
      R"((/dev/u?random\b|/proc/sys/kernel/random/uuid|\bsrand\s*\(\s*\)))");
  std::vector<Refusal> refusals;
  std::vector<std::string_view> lines = TextLines(file.text);
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string_view found;
    if (BeginsAComment(lines[i]) ||
        !RE2::PartialMatch(lines[i].substr(0, lines[i].find(" #")), *kSource,
                           &found)) {
      continue;
    }
    refusals.emplace_back(
        Phrase::About(At(file.path, i),
                      "reads a source whose bytes differ in every run (", found,
                      ")"),
        Phrase("write the content with `testutil seedfile PATH BYTES SEED`: "
               "the same bytes in every run"),
        kUnseededRule);
  }
  return refusals;
}

}  // namespace

std::vector<Refusal> DebugLogging(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kDebugMacro(
      R"(\b(DLOG(?:_IF|_EVERY_N|_FIRST_N|_EVERY_N_SEC|_EVERY_POW_2)?)"
      R"(|DVLOG|DPLOG|DCHECK(?:_[A-Z]+)?|DQCHECK)"
      R"(|ABSL_DLOG|ABSL_DCHECK(?:_[A-Z]+)?)\s*\()");
  return RefuseInCode(
      FilesOf(tree, IsCheckedCxx),
      {.pattern = *kDebugMacro,
       .what = "uses a debug-only logging or check macro, which the shipped "
               "binary does not run",
       .fix = "use LOG, VLOG (rate-limited with LOG_EVERY_N where it can fire "
              "per request), CHECK or, in a function that returns a Status, "
              "RET_CHECK",
       .rule = Rule("docs/rules/style/abseil-logging.md")});
}

std::vector<Refusal> AbslStdAliases(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kAlias(
      R"(\b(absl::(?:string_view|optional|nullopt_t|nullopt|make_optional)"
      R"(|variant|monostate|bad_optional_access|bad_variant_access)"
      R"(|holds_alternative|in_place_t|in_place))\b)");
  return RefuseInCode(
      FilesOf(tree, IsCheckedCxx),
      {.pattern = *kAlias,
       .what = "spells a std type through its absl alias",
       .fix = "write the std name (std::string_view, std::optional, "
              "std::nullopt, std::variant)",
       .rule = Rule("docs/rules/style/std-optional-string-view.md")});
}

std::vector<Refusal> NodiscardOnStatus(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kNodiscard(
      R"((\[\[nodiscard\]\]|ABSL_MUST_USE_RESULT)\s+absl::Status(?:Or<|\s))");
  return RefuseInCode(
      FilesOf(tree, IsOurCxx),
      {.pattern = *kNodiscard,
       .what = "marks a function that returns absl::Status or StatusOr, which "
               "are must-use already",
       .fix = "remove the attribute",
       .rule = Rule("docs/rules/style/nodiscard.md")});
}

std::vector<Refusal> UnsafeBufferPragma(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kPragma(
      R"(^\s*(#\s*pragma\s+clang\s+unsafe_buffer_usage)\b)");
  return RefuseInCode(
      FilesOf(tree,
              [](std::string_view path) {
                return (IsCxxFile(path) || path.ends_with(".c")) &&
                       path != "bedrock/span_of.h";
              }),
      {.pattern = *kPragma,
       .what = "silences -Wunsafe-buffer-usage outside bedrock/span_of.h",
       .fix = "make the span with bedrock::SpanOf(pointer, count) from "
              "bedrock/span_of.h, only for a pointer and a count somebody else "
              "hands us; a buffer of ours has a container to make its span "
              "from",
       .rule = Rule("docs/rules/style/span-of-factory.md")});
}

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

std::vector<Refusal> AbslPrefixedStatusMacros(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kLongMacro(
      R"(\bABSL_(?:RETURN_IF_ERROR|ASSIGN_OR_RETURN)\()");
  return CompareCounts(
      tree,
      CountsOf(FilesOf(tree, IsOurCxx),
               [](const SourceFile &file) {
                 return CountMatches(CodeText(file.text), *kLongMacro);
               }),
      {.list = "tools/repo_shape_absl_macros.txt",
       .what = "ABSL_RETURN_IF_ERROR / ABSL_ASSIGN_OR_RETURN use(s)",
       .fix = "use the short RETURN_IF_ERROR / ASSIGN_OR_RETURN",
       .rule = Rule("docs/rules/style/propagate-with-macros.md")});
}

std::vector<Refusal> NodeHashWithoutReason(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kNodeHash(
      R"(\bnode_hash_(?:map|set)\s*<)");
  std::vector<Refusal> refusals;
  for (const SourceFile &file : FilesOf(tree, IsCheckedCxx)) {
    std::string code = CodeText(file.text);
    std::vector<bool> uses;
    for (std::string_view line : TextLines(code)) {
      uses.push_back(RE2::PartialMatch(line, *kNodeHash));
    }
    if (!absl::c_linear_search(uses, true)) continue;
    CommentLines comments = ReadComments(file.path, file.text);
    for (size_t i = 0; i < uses.size(); ++i) {
      if (!uses[i] || SaysWhyKeysStay(comments, uses, i)) continue;
      refusals.emplace_back(
          Phrase::About(At(file.path, i),
                        "uses node_hash_map or node_hash_set with no comment "
                        "that says why the keys must keep their address too"),
          Phrase("use absl::flat_hash_map<Key, std::unique_ptr<Value>> if only "
                 "the values must keep theirs, or say in a comment above why "
                 "the keys must stay put as well"),
          Rule("docs/rules/style/hash-table-choice.md"));
    }
  }
  return refusals;
}

std::vector<Refusal> ErrnoOutsideWrappers(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kWrapper(
      R"(bedrock/(?:backing_)?syscalls\w*\.(?:cc|h))"
      R"(|dcfs/syscalls\w*\.(?:cc|h))"
      R"(|bedrock/testonly/syscalls_extra\.(?:cc|h))");
  static const absl::NoDestructor<RE2> kInclude(R"((?m)^\s*#\s*include\b.*$)");
  static const absl::NoDestructor<RE2> kErrno(R"(\berrno\b)");
  return CompareCounts(
      tree,
      CountsOf(FilesOf(tree,
                       [](std::string_view path) {
                         return IsCheckedCxx(path) &&
                                (path.ends_with("_test.cc") ||
                                 !RE2::FullMatch(path, *kWrapper));
                       }),
               [](const SourceFile &file) {
                 std::string code = CodeText(file.text);
                 RE2::GlobalReplace(&code, *kInclude, "");
                 return CountMatches(code, *kErrno);
               }),
      {.list = "tools/repo_shape_errno.txt",
       .what = "use(s) of errno",
       .fix = "read errno in a syscall wrapper only and return the status of "
              "the call (bedrock::ErrnoToStatus in a wrapper)",
       .rule = Rule("docs/rules/style/status-only-error-channel.md")});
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

std::vector<Refusal> UnseededRandom(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kUnseeded(
      R"((\babsl::(?:Insecure)?BitGen(?:\s+\w+\s*(?:\{\s*\}|;))"
      R"(|\s*(?:\(\s*\)|\{\s*\}))|\bstd::random_device\b)"
      R"(|\bgetrandom\s*\())");
  std::vector<std::vector<std::string>> rows = TableRows(tree, kUnseededList);
  std::vector<Refusal> refusals;
  for (const std::vector<std::string> &row : rows) {
    if (row.size() > 1 && !row[1].empty()) continue;
    refusals.emplace_back(
        Phrase::About(absl::StrCat(kUnseededList, ":", row[0]),
                      "leaves a file out with no reason"),
        Phrase("say in the row why the file may take a random number"),
        kUnseededRule);
  }
  std::vector<SourceFile> files = FilesOf(tree, [&rows](std::string_view path) {
    return IsBelowOneOf(path, kOurs) && IsScriptOrCode(path) &&
           !MayBeUnseeded(rows, path);
  });
  for (const SourceFile &file : files) {
    absl::c_move(RandomSourcesRead(file), std::back_inserter(refusals));
  }
  std::erase_if(files, [](const SourceFile &file) {
    return !IsCxxFile(file.path) && !file.path.ends_with(".c");
  });
  absl::c_move(
      RefuseInCode(files, {.pattern = *kUnseeded,
                           .what = "takes a random number that nobody can say "
                                   "beforehand",
                           .fix = "use SeededBitGen() of "
                                  "dcfs/testonly/seeded_bitgen.h, or give the "
                                  "generator a std::seed_seq",
                           .rule = kUnseededRule}),
      std::back_inserter(refusals));
  return refusals;
}

std::vector<Refusal> FixedArrays(const SourceTree &tree) {
  return CompareCounts(
      tree,
      CountsOf(
          FilesOf(tree,
                  [](std::string_view path) {
                    return !IsOfTests(path) &&
                           ((IsCxxFile(path) && IsBelowOneOf(path, kProduct)) ||
                            (path.starts_with("tools/") &&
                             path.ends_with(".cc")));
                  }),
          [](const SourceFile &file) {
            std::string code = WithoutComments(file.text);
            return static_cast<int>(
                absl::c_count_if(TextLines(code), IsBufferSizedOnce));
          }),
      {.list = "tools/repo_shape_fixed_arrays.txt",
       .what = "local buffer(s) sized once",
       .fix = "make it an absl::FixedArray",
       .rule = Rule("docs/rules/style/fixed-arrays.md")});
}

std::vector<Refusal> NoTestOnlyComments(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kName(
      R"((\w*(?:ForTest|_for_test)\w*))");
  std::vector<Refusal> refusals;
  for (const SourceFile &file : FilesOf(tree, [](std::string_view path) {
         return IsCxxFile(path) && !IsOfTests(path) &&
                (IsBelowOneOf(path, kProduct) || path.starts_with("bench/"));
       })) {
    CommentLines comments = ReadComments(file.path, file.text);
    std::vector<std::string_view> lines = TextLines(file.text);
    for (size_t i = 0; i < lines.size(); ++i) {
      auto it = comments.find(NumberOf(i));
      std::string_view found =
          it == comments.end() ? "" : TestReason(it->second.text);
      if (found.empty() && !RE2::PartialMatch(lines[i], *kName, &found)) {
        continue;
      }
      refusals.emplace_back(
          Phrase::About(At(file.path, i),
                        "gives tests as the reason for code (", found, ")"),
          Phrase("make the seam a feature of the class, with a production "
                 "default, described in production terms"),
          Rule("docs/rules/style/no-test-only-things.md"));
    }
  }
  return refusals;
}

std::vector<Refusal> NoConfessionComments(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  for (const SourceFile &file : FilesOf(tree, [](std::string_view path) {
         return (IsCxxFile(path) || path.ends_with(".c")) && !IsOfTests(path) &&
                (path.starts_with("dcfs/") || path.starts_with("tools/"));
       })) {
    CommentLines comments = ReadComments(file.path, file.text);
    for (const auto &[number, unused] : comments) {
      std::string_view words = WordsOf(comments, number);
      std::string found = Confession(words);
      // A phrase may go on in the next line, which is asked for its own.
      std::string_view next = WordsOf(comments, number + 1);
      if (found.empty() && Confession(next).empty()) {
        found = Confession(absl::StrCat(words, " ", next));
      }
      if (found.empty()) continue;
      refusals.emplace_back(
          Phrase::About(absl::StrCat(file.path, ":", number),
                        "says that its code is for a case that never comes (",
                        found, ")"),
          Phrase("delete the code, make it a RET_CHECK that names the "
                 "invariant, or say which input reaches it"),
          Rule("docs/rules/style/reachable-cause.md"));
    }
  }
  return refusals;
}

}  // namespace dcfs
