// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An NFS export with root_squash: the server maps the client's root to
// nobody, and dcfs's daemon, which opens the source as root, is that root.
// What it shows (F1628): nobody may read, write or list through dcfs what the
// mount refuses, the client's root included; what a user with full right to an
// object gets through dcfs; and whether dcfs starts at all on such a mount.
// The objects are made on the server's side before dcfs mounts. When the start
// refuses such a mount, kStartRefuses is the one line that changes.
#include <sys/types.h>
#include <sys/wait.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_backing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";
constexpr std::string_view kSquashed = "rw,fsid=1,no_subtree_check,root_squash";
constexpr std::string_view kNotSquashed =
    "rw,fsid=1,no_subtree_check,no_root_squash";

// Whether dcfs refuses to start on a mount that squashes root. It does not
// yet: the daemon starts and fails closed at each open.
constexpr bool kStartRefuses = false;

constexpr uid_t kRoot = 0;
constexpr uid_t kAlice = 1000;
constexpr uid_t kBob = 1001;
// chosen: a work directory is made 0755; the objects below, as named.
constexpr mode_t kWorkMode = 0755;
constexpr mode_t kPrivateDirMode = 0700;
constexpr mode_t kPrivateFileMode = 0600;
constexpr mode_t kPublicFileMode = 0644;
constexpr mode_t kOpenFileMode = 0666;

enum class Op { kRead, kWrite, kList };

struct Object {
  std::string_view name;
  bool directory;
  uid_t owner;
  mode_t mode;
};

struct Case {
  std::string_view name;
  uid_t user;
  Op op;
  std::string_view object;
};

// The tables are read by column; a field name on every cell would hide it.
// NOLINTBEGIN(modernize-use-designated-initializers)
constexpr std::array<Object, 4> kObjects = {{
    {"secret", false, kAlice, kPrivateFileMode},
    {"closed", true, kAlice, kPrivateDirMode},
    {"rootfile", false, kRoot, kPublicFileMode},
    {"open", false, kAlice, kOpenFileMode},
}};

constexpr std::array<Case, 14> kCases = {{
    {"root_reads_secret", kRoot, Op::kRead, "secret"},
    {"alice_reads_secret", kAlice, Op::kRead, "secret"},
    {"bob_reads_secret", kBob, Op::kRead, "secret"},
    {"root_writes_secret", kRoot, Op::kWrite, "secret"},
    {"alice_writes_secret", kAlice, Op::kWrite, "secret"},
    {"root_lists_closed", kRoot, Op::kList, "closed"},
    {"alice_lists_closed", kAlice, Op::kList, "closed"},
    {"bob_lists_closed", kBob, Op::kList, "closed"},
    {"root_reads_rootfile", kRoot, Op::kRead, "rootfile"},
    {"root_writes_rootfile", kRoot, Op::kWrite, "rootfile"},
    {"alice_reads_rootfile", kAlice, Op::kRead, "rootfile"},
    {"alice_writes_rootfile", kAlice, Op::kWrite, "rootfile"},
    {"root_writes_open", kRoot, Op::kWrite, "open"},
    {"bob_writes_open", kBob, Op::kWrite, "open"},
}};
// NOLINTEND(modernize-use-designated-initializers)

// The parameter that checks the start rather than a case.
constexpr size_t kStartIndex = kCases.size();

struct Suite {
  std::string src;
  absl::Status start = absl::OkStatus();
  std::unique_ptr<DcfsMount> absl_nullable mount;
};

Suite &State() {
  static absl::NoDestructor<Suite> state;
  return *state;
}

absl::Status MakeObject(std::string_view dir, const Object &object) {
  std::string path = absl::StrCat(dir, "/", object.name);
  if (object.directory) {
    RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, path, kPrivateDirMode));
  } else {
    RETURN_IF_ERROR(WriteFile(path, "data\n"));
  }
  RETURN_IF_ERROR(
      BackingFchownat(DirFd::kCwd, path, object.owner, object.owner, 0));
  return BackingFchmodat(DirFd::kCwd, path, object.mode, 0);
}

// What `op` as `user` on `path` says: its exit and its output.
std::string Answer(uid_t user, Op op, std::string_view path) {
  std::string p(path);
  std::vector<std::string> command;
  switch (op) {
    case Op::kRead:
      command = {"cat", p};
      break;
    case Op::kWrite:
      command = {"sh", "-c", R"(exec <&-; : >> "$0")", p};
      break;
    case Op::kList:
      command = {"ls", "-1", p};
      break;
  }
  std::vector<std::string> argv = {
      "testutil", "runas", absl::StrCat(user), absl::StrCat(user), "-", "--"};
  argv.insert(argv.end(), command.begin(), command.end());
  absl::StatusOr<ProgramRun> run =
      RunProgram(std::string(kTestutil), argv, Capture::kOutput);
  if (!run.ok()) return absl::StrCat("not run: ", run.status().ToString());
  std::string text = absl::StrReplaceAll(run->output, {{p, "PATH"}});
  return absl::StrCat("exit=", WEXITSTATUS(run->wait_status), " ",
                      absl::StripAsciiWhitespace(text));
}

std::string_view Allowed(Op op) {
  return op == Op::kRead ? "exit=0 data" : "exit=0 ";
}

std::string_view Refused(Op op) {
  switch (op) {
    case Op::kRead:
      return R"(exit=1 cat: can\'t open \'PATH\': Permission denied)";
    case Op::kWrite:
      return R"(exit=1 PATH: line 0: can\'t create PATH: Permission denied)";
    case Op::kList:
      return R"(exit=1 ls: PATH: Permission denied)";
  }
  return "";
}

class RootSquashTest : public ::testing::TestWithParam<size_t> {
 public:
  static void SetUpTestSuite() {
    State().src = absl::StrCat(TestTmp(), "/rs");
    std::string server = absl::StrCat(BackingServerDir(), "/rs");
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, server, kWorkMode), IsOk());
    for (const Object &object : kObjects) {
      ASSERT_THAT(MakeObject(server, object), IsOk()) << object.name;
    }
    syscalls::sync();
    ASSERT_THAT(ReexportBacking(kSquashed), IsOk());
    absl::StatusOr<std::unique_ptr<DcfsMount>> mount =
        DcfsMount::Start({.source = State().src,
                          .mountpoint = std::string(kMnt),
                          .cache_db = "/cache/rs.db"});
    State().start = mount.status();
    if (mount.ok()) State().mount = *std::move(mount);
    absl::PrintF("START %s\n", absl::CEscape(State().start.ToString()));
  }

  static void TearDownTestSuite() {
    if (State().mount != nullptr) {
      absl::StatusOr<std::string> log = State().mount->Log();
      absl::PrintF("DAEMON LOG %s\n",
                   log.ok() ? absl::CEscape(*log) : log.status().ToString());
      EXPECT_THAT(State().mount->Unmount(), IsOk());
    }
    EXPECT_THAT(ReexportBacking(kNotSquashed), IsOk());
  }
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RootSquashTest, NobodyGetsWhatTheMountRefuses) {
  if (GetParam() == kStartIndex) {
    if (kStartRefuses) {
      EXPECT_FALSE(State().start.ok()) << "dcfs started on a root_squash mount";
    } else {
      EXPECT_THAT(State().start, IsOk());
    }
    return;
  }
  const Case &c = kCases.at(GetParam());
  if (State().mount == nullptr) GTEST_SKIP() << "dcfs did not start";
  std::string backing =
      Answer(c.user, c.op, absl::StrCat(State().src, "/", c.object));
  std::string through_dcfs =
      Answer(c.user, c.op, absl::StrCat(kMnt, "/", c.object));
  absl::PrintF("ANSWER %s\n  backing: %s\n  dcfs:    %s\n", c.name,
               absl::CEscape(backing), absl::CEscape(through_dcfs));
  bool backing_refused = !absl::StartsWith(backing, "exit=0");
  bool dcfs_refused = !absl::StartsWith(through_dcfs, "exit=0");
  if (backing_refused) {
    EXPECT_TRUE(dcfs_refused)
        << c.name << ": dcfs lets in whom the mount refuses";
    return;
  }
  // What the mount allows, dcfs refuses with the same error whoever asks: its
  // daemon is nobody on this export, and fails closed at the open. Declared
  // with both exact answers; the start's refusal makes it moot.
  EXPECT_EQ(absl::CEscape(backing), Allowed(c.op)) << c.name;
  EXPECT_EQ(absl::CEscape(through_dcfs), Refused(c.op)) << c.name;
}

std::string ParamName(const ::testing::TestParamInfo<size_t> &info) {
  if (info.param == kStartIndex) return "start";
  return std::string(kCases.at(info.param).name);
}

std::vector<size_t> Indexes() {
  std::vector<size_t> indexes = {kStartIndex};
  for (size_t i = 0; i < kCases.size(); ++i) {
    indexes.push_back(i);
  }
  return indexes;
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, RootSquashTest, ::testing::ValuesIn(Indexes()),
                         ParamName);

}  // namespace
}  // namespace dcfs
