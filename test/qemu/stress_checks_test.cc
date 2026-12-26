// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the fsstress/fsx test's checks: sources the real guest/lib.sh
// and guest/stress_lib.sh (the functions guest/stress.sh calls) and runs them
// over trees and logs that are damaged on purpose. A tree that differs from
// its twin in one byte of a file, in a mode, by an extra name or by being
// empty, an fsx log that does not say A-OK (or says it for another number of
// operations) and an fsstress log with too few operations must each be
// rejected with the check's own FAIL line; identical trees and good logs
// pass. The functions run under the guest's busybox (applets first on PATH).
// Environment, from BUILD.bazel: BUSYBOX, LIB_SH, STRESS_LIB, TESTUTIL.
#include <sys/wait.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::StartsWith;

// Two trees made here differ in ctime (the time they were made), which no
// test can set, so the `stat` stress_digest runs answers its format with the
// mtime in both places; the fixtures set the mtimes. (A ctime difference is
// found by the same line as an mtime one; the guest run compares real
// ctimes.) stress_digest runs stat through `xargs -0 -r`, and busybox's
// xargs runs its own stat applet before any file on PATH, so the stub is
// this xargs function, which hands the names to it.
constexpr char kXargs[] = R"(
if [ "$1 $2 $3" != "-0 -r stat" ]; then command xargs "$@"; return; fi
shift 3
[ "$1 $2" = "-c %n mtime=%Y ctime=%Z" ] ||
  { echo "stat: unexpected arguments: $*" >&2; return 1; }
command xargs -0 -r sh -c \
  'for n; do busybox stat -c "%n mtime=%Y ctime=%Y" "$n"; done' sh
)";

// The tree every fixture starts from: a file, a directory with a file of mode
// 640 and a nested file, and a symlink, all with the mtime 1700000000.
constexpr char kMakeTree[] = R"(
set -e
dir=$1
mkdir -p "$dir/d/e"
printf 'hello\n' >"$dir/f"
printf 'world\n' >"$dir/d/g"
ln -s f "$dir/l"
printf 'x' >"$dir/d/e/h"
chmod 640 "$dir/d/g"
find "$dir" -exec touch -h -d @1700000000 {} +
)";

// After a mutation that writes, adds or removes an entry: every mtime back to
// kMakeTree's, so the case differs from tree `a` in what it names alone.
constexpr char kSameMtimes[] =
    "\nfind \"$dir\" -exec touch -h -d @1700000000 {} +";

class StressChecksTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        BusyboxShell shell,
        BusyboxShell::Create({"awk",    "basename", "cat",    "chmod", "cut",
                              "diff",   "find",     "grep",   "head",  "ln",
                              "md5sum", "mkdir",    "mkfifo", "rm",    "sed",
                              "seq",    "sh",       "sort",   "tail",  "touch",
                              "tr",     "uniq",     "wc",     "xargs"}));
    shell_ = std::make_unique<BusyboxShell>(std::move(shell));
    shell_->AddFunction("xargs", kXargs);
    lib_sh_ = TestEnvironmentValue("LIB_SH");
    stress_lib_ = TestEnvironmentValue("STRESS_LIB");
    testutil_ = fs::absolute(TestEnvironmentValue("TESTUTIL")).string();
  }

  // Makes the work directory's tree `name` as kMakeTree does, then runs
  // `mutation` on it (as $dir); a failing script fails
  // the test.
  void Tree(const std::string &name, const std::string &mutation = "") {
    absl::StatusOr<ShellRun> run =
        shell_->Sh(absl::StrCat(kMakeTree, mutation), {shell_->Path(name)},
                   ShellCapture::kOutput);
    ASSERT_THAT(run, absl_testing::IsOk());
    ASSERT_TRUE(WIFEXITED(run->wait_status) &&
                WEXITSTATUS(run->wait_status) == 0)
        << "tree " << name << ": " << run->output;
  }

  std::string P(const std::string &name) { return shell_->Path(name); }

  // The verdict lines ("TEST <name> PASS|FAIL ...") of the check `command`
  // run with the real libraries.
  std::string Verdict(const std::vector<std::string> &command) {
    std::vector<std::string> args = {lib_sh_, stress_lib_};
    args.insert(args.end(), command.begin(), command.end());
    absl::StatusOr<std::string> out = shell_->Output(
        R"(
FAILED=0
. "$1" >/dev/null 2>&1 || true
. "$2"
shift 2
"$@" 2>&1 | grep "^TEST " || true
)",
        args, {{"TESTUTIL", testutil_}, {"TMPDIR", shell_->work()}});
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  void ExpectPass(const std::string &name,
                  const std::vector<std::string> &command) {
    EXPECT_THAT(Verdict(command),
                StartsWith(absl::StrCat("TEST ", name, " PASS")))
        << name << ": want PASS";
  }

  void ExpectReject(const std::string &name, const std::string &what,
                    const std::vector<std::string> &command) {
    EXPECT_THAT(Verdict(command),
                StartsWith(absl::StrCat("TEST ", name, " FAIL (")))
        << what << ": want " << name << " FAIL";
  }

  void Write(const std::string &name, const std::string &contents) {
    ASSERT_THAT(shell_->WriteFile(name, contents), absl_testing::IsOk());
  }

  // Compares tree "a" with the tree `name`, which differs from it by
  // `mutation` (a script that sees the tree as $dir).
  void ExpectTreeRejected(const std::string &name, const std::string &what,
                          const std::string &mutation) {
    Tree("a");
    Tree(name, mutation);
    ExpectReject("same", what, {"stress_same_tree", "same", P("a"), P(name)});
  }

  // Each of aread and awrite, and one io_uring operation, must succeed once:
  // fsstress quietly drops the io_uring operations when io_uring_queue_init
  // fails, and the verdict names what is missing. `good` is a log every check
  // passes.
  void ExpectEachAsyncOperationRequired(const std::string &good);

  // A negative result is minus the errno: res=-5 is an EIO.
  void ExpectAFailedAsyncOperationRejected(const std::string &good);

  std::unique_ptr<BusyboxShell> shell_;
  std::string lib_sh_;
  std::string stress_lib_;
  std::string testutil_;
};

// The digest's stat is the stub's: a ctime in it is the file's mtime, so two
// trees made a second apart still digest alike.
TEST_F(StressChecksTest, TheDigestReadsTheStubbedCtime) {
  Tree("a");
  absl::StatusOr<std::string> out = shell_->Output(
      R"(
. "$1" >/dev/null 2>&1 || true
. "$2"
stress_digest "$3" | grep '^\./f '
)",
      {lib_sh_, stress_lib_, P("a")},
      {{"TESTUTIL", testutil_}, {"TMPDIR", shell_->work()}});
  ASSERT_THAT(out, absl_testing::IsOk());
  EXPECT_THAT(*out, HasSubstr("./f mtime=1700000000 ctime=1700000000\n"));
}

TEST_F(StressChecksTest, IdenticalTreesPass) {
  Tree("a");
  Tree("b");
  ExpectPass("same", {"stress_same_tree", "same", P("a"), P("b")});
}

TEST_F(StressChecksTest, AFileDifferingInOneByteIsRejected) {
  // One byte of one file, the size unchanged.
  ExpectTreeRejected(
      "bytes", "a file differing in one byte",
      absl::StrCat(R"(printf 'hellp\n' >"$dir/f")", kSameMtimes));
}

TEST_F(StressChecksTest, AFileWhoseNameHoldsANewlineIsCompared) {
  // The walks that stat and checksum every name must take a name with a
  // newline whole: split at the newline it names no file, and both trees
  // would lose the file from the digest alike.
  constexpr char kMake[] =
      "name=$(printf 'two\\nlines')\nprintf '%s' \"$content\" >\"$dir/$name\"";
  Tree("a", absl::StrCat("content=one\n", kMake, kSameMtimes));
  Tree("b", absl::StrCat("content=two\n", kMake, kSameMtimes));
  ExpectReject("same", "a differing file whose name holds a newline",
               {"stress_same_tree", "same", P("a"), P("b")});
  Tree("c", absl::StrCat("content=one\n", kMake, kSameMtimes));
  ExpectPass("same", {"stress_same_tree", "same", P("a"), P("c")});
}

TEST_F(StressChecksTest, ADifferingModeIsRejected) {
  ExpectTreeRejected("mode", "a differing mode", "chmod 600 \"$dir/d/g\"");
}

TEST_F(StressChecksTest, AnExtraNameIsRejected) {
  ExpectTreeRejected("extra", "an extra name",
                     absl::StrCat(": >\"$dir/d/e/extra\"", kSameMtimes));
}

TEST_F(StressChecksTest, AMissingNameIsRejected) {
  ExpectTreeRejected("missing", "a missing name",
                     absl::StrCat("rm \"$dir/d/g\"", kSameMtimes));
}

TEST_F(StressChecksTest, ADifferingSymlinkTargetIsRejected) {
  ExpectTreeRejected("link", "a differing symlink target",
                     absl::StrCat("ln -sf d \"$dir/l\"", kSameMtimes));
}

TEST_F(StressChecksTest, ADifferingMtimeIsRejected) {
  ExpectTreeRejected("mtime", "a differing mtime",
                     "touch -d @1700000001 \"$dir/d/g\"");
}

TEST_F(StressChecksTest, AFileWithAnExtraXattrIsRejected) {
  Tree("a");
  Tree("xattr");
  absl::StatusOr<ShellRun> set =
      shell_->Sh(R"("$1" setxattr "$2/f" user.k v)", {testutil_, P("xattr")},
                 ShellCapture::kOutput);
  ASSERT_THAT(set, absl_testing::IsOk());
  ASSERT_TRUE(WIFEXITED(set->wait_status) && WEXITSTATUS(set->wait_status) == 0)
      << "this test's temporary directory does not take user xattrs: the "
         "xattr fixture cannot run: "
      << set->output;
  absl::StatusOr<ShellRun> touched =
      shell_->Sh("find \"$1\" -exec touch -h -d @1700000000 {} +", {P("xattr")},
                 ShellCapture::kOutput);
  ASSERT_THAT(touched, absl_testing::IsOk());
  ASSERT_TRUE(WIFEXITED(touched->wait_status) &&
              WEXITSTATUS(touched->wait_status) == 0)
      << touched->output;
  ExpectReject("same", "a file with an extra xattr",
               {"stress_same_tree", "same", P("a"), P("xattr")});
}

TEST_F(StressChecksTest, AFifoWhereAFileWasIsRejected) {
  ExpectTreeRejected("fifo", "a fifo where a file was",
                     "rm \"$dir/d/e/h\"\nmkfifo \"$dir/d/e/h\"\n"
                     "find \"$dir\" -exec touch -h -d @1700000000 {} +");
}

TEST_F(StressChecksTest, TwoEmptyTreesAreRejected) {
  absl::StatusOr<ShellRun> made = shell_->Sh(
      R"(mkdir "$1" "$2")", {P("empty1"), P("empty2")}, ShellCapture::kOutput);
  ASSERT_THAT(made, absl_testing::IsOk());
  ASSERT_TRUE(WIFEXITED(made->wait_status) &&
              WEXITSTATUS(made->wait_status) == 0)
      << made->output;
  ExpectReject("same", "two empty trees",
               {"stress_same_tree", "same", P("empty1"), P("empty2")});
}

TEST_F(StressChecksTest, FsxVerdicts) {
  Write("fsx_good", "Seed set to 1\nAll 2500 operations completed A-OK!\n");
  Write("fsx_bad",
        "Seed set to 1\nmapped read: BAD DATA\nREAD BAD DATA: offset = 0x0\n");
  Write("fsx_short", "Seed set to 1\nAll 100 operations completed A-OK!\n");
  Write("fsx_empty", "");
  ExpectPass("fsx", {"fsx_verdict", "fsx", P("fsx_good"), "2500"});
  ExpectReject("fsx", "an fsx run that found bad data",
               {"fsx_verdict", "fsx", P("fsx_bad"), "2500"});
  ExpectReject("fsx", "an fsx run of fewer operations",
               {"fsx_verdict", "fsx", P("fsx_short"), "2500"});
  ExpectReject("fsx", "an empty fsx log",
               {"fsx_verdict", "fsx", P("fsx_empty"), "2500"});
}

// Operations of each kind in a log, and the bytes an asynchronous one moves.
constexpr int kOperationsPerKind = 100;
constexpr int kAsyncBytes = 4096;

// The fsstress -v lines of kOperationsPerKind operations of each of seven
// kinds, each line made by `line(i, op)`.
template <typename Line>
std::string StressLog(Line line) {
  std::string log;
  for (int i = 1; i <= kOperationsPerKind; ++i) {
    for (std::string_view op :
         {"creat", "mkdir", "link", "symlink", "rename", "unlink", "write"}) {
      absl::StrAppend(&log, line(i, op), "\n");
    }
  }
  return log;
}

// The asynchronous lines fsstress -v prints for operation `i`: aread and
// awrite (libaio) and uring_read (io_uring), each with "(res=<result>)" before
// a last number that is not the operation's; half of them read 0 bytes.
std::string AsyncLines(int i) {
  int res = i % 2 * kAsyncBytes;
  return absl::StrCat("0/", i, ": aread f", i, " [0,", kAsyncBytes,
                      "(res=", res, ")] 0\n", "0/", i, ": awrite f", i, " [0,",
                      kAsyncBytes, "(res=", res, ")] 0\n", "0/", i,
                      ": uring_read f", i, " [0, ", kAsyncBytes, "(res=", res,
                      ")] 0\n");
}

// The lines of `log` that `keep` keeps.
template <typename Keep>
std::string Lines(const std::string &log, Keep keep) {
  std::vector<std::string_view> kept;
  for (std::string_view line : absl::StrSplit(log, '\n', absl::SkipEmpty())) {
    if (keep(line)) kept.push_back(line);
  }
  return absl::StrCat(absl::StrJoin(kept, "\n"), "\n");
}

void StressChecksTest::ExpectEachAsyncOperationRequired(
    const std::string &good) {
  for (std::string op : {"aread", "awrite", "uring_read"}) {
    std::string marker = absl::StrCat(": ", op, " ");
    Write("ss_no_op", Lines(good, [&](std::string_view line) {
            return !absl::StrContains(line, marker);
          }));
    std::vector<std::string> command = {"fsstress_verdict", "ss", P("ss_no_op"),
                                        "1"};
    ExpectReject("ss", absl::StrCat("an fsstress log with no successful ", op),
                 command);
    std::string named = op == "uring_read" ? "uring" : op;
    EXPECT_THAT(Verdict(command), HasSubstr(named))
        << "the verdict does not name " << op;
  }
}

void StressChecksTest::ExpectAFailedAsyncOperationRejected(
    const std::string &good) {
  constexpr std::string_view kResult = "res=";
  for (std::string op : {"aread", "awrite", "uring_read", "uring_write"}) {
    std::string log =
        op == "uring_write"
            ? absl::StrReplaceAll(good, {{" uring_read ", " uring_write "}})
            : good;
    std::string marker = absl::StrCat(": ", op, " ");
    std::vector<std::string> lines = absl::StrSplit(log, '\n');
    for (std::string &line : lines) {
      if (!absl::StrContains(line, marker)) continue;
      size_t at = line.find(kResult);
      size_t end = line.find(')', at);
      line.replace(at + kResult.size(), end - at - kResult.size(), "-5");
    }
    Write("ss_var", absl::StrJoin(lines, "\n"));
    std::vector<std::string> command = {"fsstress_verdict", "ss", P("ss_var"),
                                        "1"};
    ExpectReject("ss", absl::StrCat("an fsstress log with a failed ", op),
                 command);
    EXPECT_THAT(Verdict(command), HasSubstr("EIO"))
        << "the verdict does not count the EIO of a failed " << op;
  }
}

TEST_F(StressChecksTest, FsstressVerdicts) {
  std::string good = StressLog([](int i, std::string_view op) {
    return absl::StrCat("0/", i, ": ", op, " f", i, " 0");
  });
  for (int i = 1; i <= kOperationsPerKind; ++i) {
    absl::StrAppend(&good, AsyncLines(i));
  }
  Write("ss_good", good);
  Write("ss_bad", "fsstress: out of memory\n");
  ExpectPass("ss", {"fsstress_verdict", "ss", P("ss_good"), "80"});
  ExpectReject("ss", "an fsstress log with too few operations",
               {"fsstress_verdict", "ss", P("ss_good"), "101"});
  ExpectReject("ss", "an fsstress log with no operations",
               {"fsstress_verdict", "ss", P("ss_bad"), "1"});
  ExpectEachAsyncOperationRequired(good);
  // uring_write alone counts as the io_uring operation, and one success of it
  // is enough.
  Write("ss_var",
        absl::StrReplaceAll(good, {{" uring_read ", " uring_write "}}));
  ExpectPass("ss", {"fsstress_verdict", "ss", P("ss_var"), "80"});
  Write("ss_var", Lines(good, [](std::string_view line) {
          return !absl::StrContains(line, " uring_read ") ||
                 absl::StrContains(line, " f1 ");
        }));
  ExpectPass("ss", {"fsstress_verdict", "ss", P("ss_var"), "80"});
  ExpectAFailedAsyncOperationRejected(good);

  // A log of operations that all failed (ENOENT), the shape of a run whose
  // operations never worked, and one with an EIO among good ones.
  Write("ss_allfail", StressLog([](int i, std::string_view op) {
          return op == "creat"
                     ? absl::StrCat("0/", i, ": creat f", i, " x:0 2 0")
                     : absl::StrCat("0/", i, ": ", op, " f", i, " 2");
        }));
  ExpectReject("ss", "an fsstress log where every operation failed",
               {"fsstress_verdict", "ss", P("ss_allfail"), "1"});
  std::string eio = good;
  for (std::string_view op :
       {"creat", "mkdir", "link", "symlink", "rename", "unlink"}) {
    absl::StrAppend(&eio, "0/200: ", op, " f 0\n");
  }
  absl::StrAppend(&eio, "0/201: write f1 [0,5] 5\n");
  Write("ss_eio", eio);
  ExpectReject("ss", "an fsstress log with an EIO",
               {"fsstress_verdict", "ss", P("ss_eio"), "1"});
}

TEST_F(StressChecksTest, FsstressResultsClassifiesTheLinesOfALog) {
  // Every kind of line fsstress -v prints is classified as a result, a
  // failure or left out.
  Write("ss_mixed",
        "1/0: writev - no filename\n"
        "1/4: mknod c0 0\n"
        "1/4: mknod add id=0,parent=-1\n"
        "1/9: creat f1 x:0 0 0\n"
        "1/9: creat add id=1,parent=-1\n"
        "1/10: creat f2 x:0 17 0\n"
        "1/14: clonerange f1[1 2] [0,1] -> f1[1 2] [2,1] error 95\n"
        "1/18: rename(NOREPLACE) f2 to f3 0\n"
        "1/18: rename source entry: id=2,parent=-1\n"
        "1/26: copyrange f3[1] [0,0] -> f3[1] [2,0]\n"
        "1/28: read - f3[1 2] zero size\n"
        "1/29: setxattr c0 3 -1\n");
  absl::StatusOr<std::string> got =
      shell_->Output(R"(. "$1"; fsstress_results "$2" | tr '\n' ';')",
                     {stress_lib_, P("ss_mixed")});
  ASSERT_THAT(got, absl_testing::IsOk());
  EXPECT_THAT(*got, Eq("clonerange 95 1;copyrange 0 1;creat 0 1;creat 17 1;"
                       "mknod 0 1;rename 0 1;setxattr -1 1;"));
}

TEST_F(StressChecksTest, TheSeedOfTheRandomModeIsANumber) {
  constexpr int kSeedTrials = 3;
  // A UUID's first hex digits, not its dash.
  std::regex number("[0-9]+\n?");
  for (int i = 0; i < kSeedTrials; ++i) {
    absl::StatusOr<std::string> got =
        shell_->Output(". \"$1\"; stress_seed", {stress_lib_});
    ASSERT_THAT(got, absl_testing::IsOk());
    EXPECT_TRUE(std::regex_match(*got, number))
        << "stress_seed: got '" << *got << "'";
  }
}

TEST_F(StressChecksTest, TheFeaturesFsxDisabledMustBeTheExpectedOnes) {
  auto disabled = [](const std::vector<std::string> &features) {
    std::string log = "Seed set to 1\n";
    for (const std::string &feature : features) {
      absl::StrAppend(&log, "fsx: main: filesystem does not support ", feature,
                      ", disabling!\n");
    }
    return log;
  };
  Write("exp",
        "filesystem does not support clone range\n"
        "filesystem does not support dedupe range\n");
  Write("fsx_two", disabled({"dedupe range", "clone range"}));
  Write("fsx_three", disabled({"clone range", "dedupe range", "dontcache IO"}));
  Write("fsx_one", disabled({"clone range"}));
  ExpectPass("dis", {"fsx_disabled_verdict", "dis", P("fsx_two"), P("exp")});
  ExpectReject("dis", "a feature fsx newly disabled",
               {"fsx_disabled_verdict", "dis", P("fsx_three"), P("exp")});
  ExpectReject("dis", "a feature fsx no longer disables",
               {"fsx_disabled_verdict", "dis", P("fsx_one"), P("exp")});
}

}  // namespace
}  // namespace dcfs
