// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/cxx_checks.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

// The lists of the checks, with no entry, and the files that `files` adds.
SourceTree Tree(SourceTree::Files files) {
  for (std::string_view list : {"absl_macros", "errno", "filesystem_choices",
                                "fixed_arrays", "unseeded"}) {
    files.try_emplace(absl::StrCat("tools/repo_shape_", list, ".txt"),
                      "# known\n");
  }
  return SourceTree(files);
}

SourceTree With(std::string_view path, std::string_view text) {
  return Tree({{std::string(path), std::string(text)}});
}

TEST(DebugLogging, RefusesEachMacroInCode) {
  for (std::string_view call :
       {"DLOG(INFO) << 1;", "DVLOG(2) << 1;", "DCHECK(x);", "DCHECK_EQ(a, b);",
        "DPLOG(ERROR) << 1;", "DLOG_IF(INFO, x) << 1;", "ABSL_DCHECK(x);"}) {
    EXPECT_THAT(
        TextsOfRealRules(DebugLogging(
            With("dcfs/x.cc", absl::StrCat("void f() {\n  ", call, "\n}\n")))),
        ElementsAre(StartsWith("dcfs/x.cc:2: uses a debug-only")))
        << call;
  }
}

TEST(DebugLogging, PassesOverCommentsStringsAndOtherNames) {
  constexpr std::string_view kUse = "void f() { DLOG(INFO) << 1; }\n";
  EXPECT_THAT(TextsOfRealRules(DebugLogging(Tree(
                  {{"dcfs/x.cc",
                    R"src(// DLOG(INFO) is not used
const char *k = "DCHECK(x)";
void f() { MYDCHECK(x); LOG(INFO) << 1; CHECK(x); VLOG(1); }
)src"},
                   {"dcfs/not_there.cc", std::nullopt},
                   {"third_party/x.cc", std::string(kUse)},
                   {"tools/style_matchers/x_bad.cc", std::string(kUse)}}))),
              IsEmpty());
}

TEST(AbslStdAliases, RefusesEachAliasInCode) {
  for (std::string_view text :
       {"absl::string_view f();", "absl::optional<int> g;",
        "auto x = absl::nullopt;", "using V = absl::variant<int>;",
        "absl::bad_optional_access e;"}) {
    EXPECT_THAT(TextsOfRealRules(AbslStdAliases(With("dcfs/x.cc", text))),
                ElementsAre(AllOf(StartsWith("dcfs/x.cc:1: "),
                                  HasSubstr("write the std name"))))
        << text;
  }
}

TEST(AbslStdAliases, PassesOverOtherNames) {
  EXPECT_THAT(TextsOfRealRules(AbslStdAliases(With("dcfs/x.cc",
                                                   R"src(// absl::string_view
const char *k = "absl::optional";
std::string_view f(std::optional<int>);
absl::Span<const int> s; absl::StatusOr<int> o;
)src"))),
              IsEmpty());
}

TEST(NodiscardOnStatus, RefusesItOnAStatusAndNotOnADescriptor) {
  EXPECT_THAT(TextsOfRealRules(NodiscardOnStatus(
                  With("dcfs/nd.h",
                       "[[nodiscard]] absl::Status Close(int fd);\n"
                       "[[nodiscard]] absl::StatusOr<int> Open();\n"
                       "[[nodiscard]] FileDescriptor Own();\n"))),
              ElementsAre(StartsWith("dcfs/nd.h:1: marks a function"),
                          StartsWith("dcfs/nd.h:2: ")));
}

TEST(UnsafeBufferPragma, RefusesItOutsideTheFactory) {
  constexpr std::string_view kPragmas =
      "// a #pragma clang unsafe_buffer_usage begin\n"
      "#pragma clang unsafe_buffer_usage begin\n";
  for (std::string_view path :
       {"dcfs/a.cc", "tools/b.h", "third_party/c.cc", "test/qemu/d.c"}) {
    EXPECT_THAT(TextsOfRealRules(UnsafeBufferPragma(With(path, kPragmas))),
                ElementsAre(AllOf(StartsWith(absl::StrCat(path, ":2: ")),
                                  HasSubstr("SpanOf"))));
  }
  for (std::string_view path : {"bedrock/span_of.h", "docs/x.md"}) {
    EXPECT_THAT(TextsOfRealRules(UnsafeBufferPragma(With(path, kPragmas))),
                IsEmpty())
        << path;
  }
}

TEST(ProjectPrefix, RefusesANameThatBeginsWithIt) {
  EXPECT_THAT(
      TextsOfRealRules(ProjectPrefix(
          With("dcfs/y.h", "namespace dcfs {\nint DcfsFoo();\n}\n"))),
      ElementsAre(AllOf(StartsWith("dcfs/y.h:2: "), HasSubstr("(DcfsFoo)"),
                        HasSubstr("without the Dcfs prefix"))));
}

TEST(ProjectPrefix, PassesOverTextAndLongerNames) {
  EXPECT_THAT(TextsOfRealRules(ProjectPrefix(With("dcfs/z.cc",
                                                  R"src(// DcfsFoo is named here
/* and DcfsFoo
   in a block comment */
const char *kName = "DcfsFoo";
bool ProducedByDcfs(int);
int dcfs_helper;
)src"))),
              IsEmpty());
}

TEST(AbslPrefixedStatusMacros, CountsTheUsesInCode) {
  EXPECT_THAT(TextsOfRealRules(AbslPrefixedStatusMacros(
                  With("bench/new.cc",
                       "// ABSL_RETURN_IF_ERROR(x) in a comment only.\n"
                       "  ABSL_RETURN_IF_ERROR(g());\n"
                       "  ABSL_ASSIGN_OR_RETURN(int x, g());\n"))),
              ElementsAre(StartsWith("bench/new.cc: has 2 ")));
}

TEST(NodeHashWithoutReason, RefusesAUseWithNoWordOfTheKeys) {
  EXPECT_THAT(
      TextsOfRealRules(NodeHashWithoutReason(Tree({
          {"tools/a.cc",
           "#include \"absl/container/node_hash_map.h\"\n\n"
           "absl::node_hash_map<int, int> by_id;\n"},
          {"tools/b.cc",
           "// A node map: Get returns a reference to a value.\n"
           "absl::node_hash_set<int> ids;\n"},
          {"tools/c.cc",
           "int x;  // the key\nabsl::node_hash_map<int, int> a;\n"},
          {"tools/d.cc",
           "// Each key is viewed by the others.\n"
           "absl::node_hash_map<int, int> a;\nint x;\n"
           "absl::node_hash_map<int, int> b;\n"},
          {"tools/e.cc", "absl::node_hash_map<int, int> a;  // by id\n"},
      }))),
      ElementsAre(StartsWith("tools/a.cc:3: "), StartsWith("tools/b.cc:2: "),
                  StartsWith("tools/c.cc:2: "), StartsWith("tools/d.cc:4: "),
                  StartsWith("tools/e.cc:1: ")));
}

TEST(NodeHashWithoutReason, PassesAUseThatSaysWhy) {
  EXPECT_THAT(TextsOfRealRules(NodeHashWithoutReason(Tree({
                  {"tools/a.cc",
                   "// The keys stay put too: a view of each is held\n"
                   "// by the index.\n"
                   "absl::node_hash_map<std::string, int> a;\n"
                   "absl::node_hash_map<std::string, int> b;\n"},
                  {"tools/b.cc",
                   "absl::node_hash_map<int, int> b;  // keys are viewed\n"},
                  {"tools/c.cc",
                   "/* A key is\n   kept by address. */\n"
                   "absl::node_hash_set<int> c;\n"},
              }))),
              IsEmpty());
}

TEST(NodeHashWithoutReason, PassesOverWhatIsNoUse) {
  constexpr std::string_view kUse = "absl::node_hash_map<int, int> a;\n";
  EXPECT_THAT(TextsOfRealRules(NodeHashWithoutReason(
                  Tree({{"other/x.cc", std::string(kUse)},
                        {"tools/style_matchers/x_bad.cc", std::string(kUse)},
                        {"tools/x.cc",
                         "// absl::node_hash_map<int, int> is not used\n"
                         "const char *s = \"absl::node_hash_set<int>\";\n"},
                        {"tools/x.py", std::string(kUse)}}))),
              IsEmpty());
}

TEST(ErrnoOutsideWrappers, CountsTheUsesInCode) {
  EXPECT_THAT(
      TextsOfRealRules(ErrnoOutsideWrappers(
          With("dcfs/x.cc", "int f() {\n  return errno + errno;\n}\n"))),
      ElementsAre(AllOf(StartsWith("dcfs/x.cc: has 2 use(s) of errno, 0 known"),
                        HasSubstr("ErrnoToStatus"))));
  EXPECT_THAT(TextsOfRealRules(ErrnoOutsideWrappers(With("dcfs/x.cc",
                                                         R"src(// errno is read
const char *k = "errno";
int ioctl_errno = 0;
int errno_name;
#include <asm-generic/errno.h>
)src"))),
              IsEmpty());
}

TEST(ErrnoOutsideWrappers, KnowsTheWrappersFromTheirTests) {
  for (std::string_view path :
       {"bedrock/syscalls.cc", "dcfs/syscalls_flock.h",
        "bedrock/backing_syscalls.cc", "bedrock/testonly/syscalls_extra.h",
        "tools/style_matchers/x_bad.cc"}) {
    EXPECT_THAT(
        TextsOfRealRules(ErrnoOutsideWrappers(With(path, "return errno;"))),
        IsEmpty())
        << path;
  }
  for (std::string_view path :
       {"bedrock/backing_syscalls_hooks_test.cc", "dcfs/syscalls_test.cc"}) {
    EXPECT_THAT(
        TextsOfRealRules(ErrnoOutsideWrappers(With(path, "return errno;"))),
        SizeIs(1))
        << path;
  }
}

TEST(FilesystemChoices, RefusesANameOrAConstantOfAFilesystem) {
  for (std::string_view line :
       {"if (f_type == BTRFS_SUPER_MAGIC) return 1;",
        "case XFS_SUPER_MAGIC:", "uint64_t first = BTRFS_FIRST_FREE_OBJECTID;",
        "Call<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &args);",
        R"(if (type == "ext4") return 1;)", R"(return "ext2/3/4";)",
        "case MSDOS_SUPER_MAGIC:", "case SOME_NEW_SUPER_MAGIC:",
        "case CIFS_MAGIC_NUMBER:",
        R"(if (type == "vfat" || type == "cifs") return 1;)",
        R"(if (type == "9p") return 1;)", R"(if (type == "nfs4") return 1;)",
        "if (f_type == 0xEF53) return 1;",
        "if (f_type == 0x9123683e) return 1;"}) {
    EXPECT_THAT(TextsOfRealRules(FilesystemChoices(
                    With("dcfs/x.cc", absl::StrCat("// top\n", line, "\n")))),
                ElementsAre(AllOf(StartsWith("dcfs/x.cc: has 1 line(s)"),
                                  HasSubstr("generic"))))
        << line;
  }
}

TEST(FilesystemChoices, PassesOverWhatChoosesNothing) {
  EXPECT_THAT(TextsOfRealRules(FilesystemChoices(With("dcfs/x.cc",
                                                      R"src(
// ext4 (EXT4_SUPER_MAGIC) commits every 5 s
#include <linux/btrfs.h>
if (f_type != PROC_SUPER_MAGIC) return;
if (f_type != FUSE_CTL_SUPER_MAGIC) return;
if (f_type != kFusectlSuperMagic) return;
return "nfsd is not a file system";
LOG(ERROR) << "a stopped ext4 does";
Mount("fuse.dcfs");
int next = 0xEF531;
Trace("statx, BTRFS_IOC_GET_SUBVOL_INFO");
)src"))),
              IsEmpty());
}

TEST(FilesystemChoices, PassesOverTestsAndThePlaceOfTheChoices) {
  for (std::string_view path :
       {"dcfs/x_test.cc", "dcfs/testonly/x.cc", "tools/x.cc",
        "bedrock/ioctl_requests.h", "dcfs/backing_filesystem.cc",
        "dcfs/cache_fs_regime.cc"}) {
    EXPECT_THAT(TextsOfRealRules(FilesystemChoices(
                    With(path, "int x = EXT4_SUPER_MAGIC;\n"))),
                IsEmpty())
        << path;
  }
}

TEST(FilesystemChoices, AllowsANameInItsFileAlone) {
  constexpr std::string_view kOverlay = "f(\"overlay\");\n";
  EXPECT_THAT(TextsOfRealRules(
                  FilesystemChoices(With("dcfs/mounts_below.cc", kOverlay))),
              IsEmpty());
  EXPECT_THAT(TextsOfRealRules(FilesystemChoices(With("dcfs/x.cc", kOverlay))),
              SizeIs(1));
  EXPECT_THAT(TextsOfRealRules(FilesystemChoices(
                  With("dcfs/mounts_below.cc", "f(\"xfs\");\n"))),
              SizeIs(1));
}

TEST(UnseededRandom, RefusesAGeneratorMadeWithoutASeed) {
  for (std::string_view line :
       {"absl::BitGen rng;", "absl::BitGen rng{};", "absl::InsecureBitGen rng;",
        "auto g = absl::BitGen();", "std::random_device rd;",
        "getrandom(buf, 8, 0);"}) {
    for (std::string_view path : {"dcfs/x_test.cc", "tools/base/x.c"}) {
      EXPECT_THAT(TextsOfRealRules(UnseededRandom(
                      With(path, absl::StrCat("void f() {\n  ", line, "\n}")))),
                  ElementsAre(AllOf(StartsWith(absl::StrCat(path, ":2: ")),
                                    HasSubstr("seed"))))
          << line;
    }
  }
}

TEST(UnseededRandom, PassesASeededGeneratorAndItsKin) {
  EXPECT_THAT(TextsOfRealRules(UnseededRandom(With("dcfs/x_test.cc",
                                                   R"src(
absl::BitGen a{std::seed_seq{4, 10}};
absl::BitGen b = SeededBitGen();
absl::BitGen c(std::seed_seq{1});
absl::BitGenRef ref = a;
inline absl::BitGen SeededBitGen() { return absl::BitGen(s); }
void f(absl::BitGen &gen, absl::BitGen *other);
std::mt19937 fixed_by_default;
// absl::BitGen rng; in a comment
const char *k = "absl::BitGen rng;";
)src"))),
              IsEmpty());
}

TEST(UnseededRandom, RefusesAReadOfARandomSource) {
  for (std::string_view line : {"dd if=/dev/urandom of=/src/x bs=1M count=4",
                                "head -c 8 /dev/random >/tmp/x",
                                "id=$(cat /proc/sys/kernel/random/uuid)",
                                "awk 'BEGIN { srand(); print rand() }'"}) {
    EXPECT_THAT(
        TextsOfRealRules(UnseededRandom(With(
            "test/qemu/guest/x.sh", absl::StrCat("echo start\n", line, "\n")))),
        ElementsAre(AllOf(StartsWith("test/qemu/guest/x.sh:2: "),
                          HasSubstr("seedfile"))))
        << line;
  }
  EXPECT_THAT(TextsOfRealRules(UnseededRandom(With(
                  "dcfs/x.cc", R"(int fd = open("/dev/urandom", O_RDONLY);)"))),
              SizeIs(1));
}

TEST(UnseededRandom, PassesOverCommentsAndASeededAwk) {
  EXPECT_THAT(TextsOfRealRules(UnseededRandom(
                  Tree({{"test/qemu/guest/x.sh",
                         "# /dev/urandom is not read here\n"
                         "true # nor /dev/urandom here\n"
                         "awk 'BEGIN { srand(7); print rand() }'\n"},
                        {"tools/base/x.c",
                         "// reads /dev/urandom\n/* reads /dev/urandom */\n"
                         " * and /dev/urandom\n"},
                        {"docs/x.md", "/dev/urandom\n"}}))),
              IsEmpty());
}

TEST(UnseededRandom, LeavesOutWhatItsListNames) {
  SourceTree::Files files;
  for (std::string_view path :
       {"dcfs/main.cc", "dcfs/other.cc", "tools/style_matchers/x_bad.cc"}) {
    files[std::string(path)] = "absl::BitGen rng;\n";
  }
  files["tools/repo_shape_unseeded.txt"] =
      "dcfs/main.cc\ntools/style_matchers/ |\nx.cc | a reason\n";
  EXPECT_THAT(TextsOfRealRules(UnseededRandom(Tree(files))),
              ElementsAre(AllOf(HasSubstr("unseeded.txt:dcfs/main.cc: "),
                                HasSubstr("no reason")),
                          AllOf(HasSubstr("unseeded.txt:tools/style_matchers/"),
                                HasSubstr("no reason")),
                          StartsWith("dcfs/other.cc:1: ")));
}

TEST(FixedArrays, RefusesALocalBufferSizedOnce) {
  for (std::string_view line :
       {"  std::vector<int> v(n);", R"(  std::string s(n, '\0');)",
        "  std::vector<int> v(Size(a, b));"}) {
    for (std::string_view path :
         {"dcfs/base/m.cc", "dcfs/m.h", "fusewire/m.cc", "tools/a/b/n.cc"}) {
      EXPECT_THAT(TextsOfRealRules(FixedArrays(With(path, line))),
                  ElementsAre(AllOf(
                      StartsWith(absl::StrCat(path, ": has 1 local buffer(s)")),
                      HasSubstr("absl::FixedArray"))))
          << line;
    }
  }
}

TEST(FixedArrays, PassesOverOtherDeclarations) {
  EXPECT_THAT(TextsOfRealRules(FixedArrays(With("dcfs/o.cc",
                                                R"src(
std::vector<int> AtNamespaceScope(int n);
void f(const std::vector<int>& a) {
  std::vector<int> v(a.begin(), a.end());
  std::vector<int> w{a.size()};
  std::vector<int> x = a;
  std::string s(3, 'x');
  // std::vector<int> v(n);
}
class Rows {
  std::vector<int> Of(const int& root);
};
)src"))),
              IsEmpty());
}

TEST(FixedArrays, PassesOverTests) {
  for (std::string_view path :
       {"dcfs/p_test.cc", "dcfs/testonly/q.cc", "tools/r.h", "bench/s.cc"}) {
    EXPECT_THAT(
        TextsOfRealRules(FixedArrays(With(path, "  std::vector<int> v(n);"))),
        IsEmpty())
        << path;
  }
}

TEST(NoTestOnlyComments, RefusesTestsAsAReason) {
  EXPECT_THAT(TextsOfRealRules(NoTestOnlyComments(With("bench/c.h",
                                                       R"src(
int a;  // they nest only in tests
/* A knob
 * for tests of the command line. */
// test-only
// for testing
// fortest
// so that a test can reach it
// IF NOT EXISTS: a test that makes a v2 database
void f_for_test();
// for the test suite and for a unit test, for tests
)src"))),
              AllOf(SizeIs(9), Each(HasSubstr("gives tests as the reason")),
                    Contains(StartsWith("bench/c.h:2: ")),
                    Contains(StartsWith("bench/c.h:4: "))));
}

TEST(NoTestOnlyComments, PassesOverSentencesAboutTheSuite) {
  EXPECT_THAT(TextsOfRealRules(NoTestOnlyComments(
                  With("dcfs/e.h",
                       "// Run for the test suite by CI.\n"
                       "// The testonly builds install the recorder.\n"))),
              IsEmpty());
}

TEST(NoTestOnlyComments, PassesOverTestsAndTools) {
  for (std::string_view path :
       {"dcfs/a_test.cc", "dcfs/testonly/a.h", "tools/a.cc"}) {
    EXPECT_THAT(
        TextsOfRealRules(NoTestOnlyComments(With(path, "// for testing\n"))),
        IsEmpty())
        << path;
  }
}

TEST(NoConfessionComments, RefusesEachPhrase) {
  for (std::string_view phrase :
       {"cannot happen", "can't happen", "shouldn't happen", "just in case",
        "be exact anyway", "defensive", "paranoia", "for safety",
        "Cannot Happen"}) {
    EXPECT_THAT(TextsOfRealRules(NoConfessionComments(
                    With("dcfs/a.cc", absl::StrCat("int a;\n// It is ", phrase,
                                                   ", so return.\nint b;\n")))),
                ElementsAre(AllOf(StartsWith("dcfs/a.cc:2: "),
                                  HasSubstr(absl::StrCat("(", phrase, ")")))))
        << phrase;
  }
}

TEST(NoConfessionComments, RefusesAPhraseOverTwoLinesOnce) {
  EXPECT_THAT(
      TextsOfRealRules(NoConfessionComments(With("tools/a.h", R"src(
// The count is below zero, which cannot
// happen.
/* Checked again, just
 * in case. */
int a;  // be exact
        // anyway
)src"))),
      ElementsAre(StartsWith("tools/a.h:2: "), StartsWith("tools/a.h:4: "),
                  StartsWith("tools/a.h:6: ")));
}

TEST(NoConfessionComments, NamesTheLineThatHasTheWholePhrase) {
  EXPECT_THAT(TextsOfRealRules(NoConfessionComments(
                  With("dcfs/a.cc", "// The branch is\n// defensive.\n"))),
              ElementsAre(StartsWith("dcfs/a.cc:2: ")));
}

TEST(NoConfessionComments, ReadsTheProductAndTheTools) {
  for (std::string_view path :
       {"dcfs/a.cc", "dcfs/a.h", "tools/a.cc", "tools/b/a.h", "tools/a.c"}) {
    EXPECT_THAT(
        TextsOfRealRules(NoConfessionComments(With(path, "// paranoia\n"))),
        SizeIs(1))
        << path;
  }
  for (std::string_view path :
       {"dcfs/a_test.cc", "dcfs/testonly/a.h", "bench/a.cc", "tools/a.py"}) {
    EXPECT_THAT(
        TextsOfRealRules(NoConfessionComments(With(path, "// paranoia\n"))),
        IsEmpty())
        << path;
  }
}

TEST(NoConfessionComments, PassesOverCodeOtherWordsAndCommentsApart) {
  EXPECT_THAT(TextsOfRealRules(NoConfessionComments(With("dcfs/a.cc", R"src(
const char *k = "cannot happen";
int defensive = 1;
// An interruption must not happen here. Defensively is another word.
// The kernel cannot
int b;
// happen to ask.
)src"))),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs
