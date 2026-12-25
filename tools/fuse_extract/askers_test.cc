// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Whose answer a function of fs/fuse looks at (askers.h).
#include "tools/fuse_extract/askers.h"

#include <linux/fuse.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/program.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

constexpr std::string_view kKernel = R"(
enum { FUSE_NOTIFY_POLL = 1, FUSE_NOTIFY_STORE, FUSE_NOTIFY_DELETE, OTHER };
int outside(void);
int rule(int n) { return n; }
int by_via(int n) { return rule(n); }
int getattr(void) { return by_via(1); }
int lookup(void) { return rule(1); }
int by_two(void) { return by_via(2); }
int mknod(void) { return by_two(); }
int checks(int n) { return n; }
int sends(void) { return 1; }
int both(void) { checks(1); return sends(); }
int judges(int n) { return n; }
int asks_two(void) { judges(1); return sends(); }
int unknown(void) { return 1; }
int unreadable(void) { return 1; }
int asks_unknown(void) { return rule(2); }
int of_callee(void) { return getattr(); }
int poll(int n) { return n; }
int store(int n) { return n; }
int also(int n) { return n; }
int notify(int code) {
  int err = 0;
  also(1);
  switch (code) {
    case FUSE_NOTIFY_POLL: return poll(1);
    case FUSE_NOTIFY_STORE: case FUSE_NOTIFY_DELETE: err = store(1); break;
    case OTHER: return also(1);
    case 9: return also(2);
  }
  return err;
}
long do_write(int n) { return notify(n) + again(n); }
int again(int n) { return n ? do_write(n) : 0; }
long dev_write(int n) { return do_write(n); }
int nobody(int n) { return outside(); }
struct operations { int flags; long (*write)(int); int (*bad)(void); };
const struct operations dev_operations = { .flags = 1, .write = dev_write,
                                           .bad = outside };
extern const struct operations elsewhere;
union either { int number; long (*write)(int); };
long later(int n) { return n; }
union either second = { .write = later };
struct tailed { int (*first)(void); int rest[]; };
struct tailed tail = { .first = getattr };
int count = 1;
int counts[] = { 1, 2 };
)";

const std::vector<std::string> &Requests() {
  static const absl::NoDestructor<std::vector<std::string>> kRequests({
      "k fs/fuse/dev.c:getattr#1 derived | via=by_via | op=3[GETATTR] | in=",
      "k fs/fuse/dev.c:lookup#1 not derived: why | via=- | op=1[LOOKUP]",
      "k fs/fuse/dev.c:mknod#1 derived | via=by_two | op=8[MKNOD] | in=",
      "k fs/fuse/dev.c:sends#1 derived | via=- | op=8[MKNOD] | in=",
      "k fs/fuse/dev.c:asks_two#1 derived | via=- | op=3[GETATTR] | in=",
      "k fs/fuse/dev.c:unknown#1 not derived: why",
      "k fs/fuse/dev.c:unreadable#1 derived | via=- | op=x[NEW] | in=",
      "k fs/fuse/dev.c:unknown#2 derived | via=- | op=77[NEW] | in=",
      "k fs/fuse/dev.c:notify not derived: `cs` converts it",
  });
  return *kRequests;
}

absl::btree_set<std::string> For(std::string_view function) {
  absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
      ParseUnit(kKernel, {"-std=gnu89"}, "fs/fuse/dev.c");
  EXPECT_THAT(unit, absl_testing::IsOk());
  std::vector<clang::ASTContext *> units = {&(*unit)->getASTContext()};
  FuseProgram program(units, "");
  std::vector<Opcode> opcodes = {
      {.name = "FUSE_GETATTR", .value = FUSE_GETATTR},
      {.name = "FUSE_MKNOD", .value = FUSE_MKNOD},
      {.name = "FUSE_LOOKUP", .value = FUSE_LOOKUP}};
  return Askers(program, Requests(), opcodes)
      .For(absl::StrCat("fs/fuse/dev.c:", function));
}

TEST(AskersTest, AFunctionRunsForTheRequestsItMakes) {
  EXPECT_THAT(For("getattr"), ElementsAre("FUSE_GETATTR"));
  EXPECT_THAT(For("of_callee"), ElementsAre("?", "FUSE_GETATTR"));
  EXPECT_THAT(For("unknown"), ElementsAre("?"));
  EXPECT_THAT(For("unreadable"), ElementsAre("?"));
}

TEST(AskersTest, AFunctionRunsForWhoCallsIt) {
  EXPECT_THAT(For("rule"),
              ElementsAre("?", "FUSE_GETATTR", "FUSE_LOOKUP", "FUSE_MKNOD"));
  // By a caller that has another function send it.
  EXPECT_THAT(For("checks"), ElementsAre("?", "FUSE_MKNOD"));
  // ... beside one that it makes itself.
  EXPECT_THAT(For("judges"), ElementsAre("FUSE_GETATTR", "FUSE_MKNOD"));
  // Through one that sends it, and through two.
  EXPECT_THAT(For("by_via"), ElementsAre("FUSE_GETATTR", "FUSE_MKNOD"));
  EXPECT_THAT(For("nobody"), ElementsAre("?"));
}

TEST(AskersTest, ANotificationAndAnEntryAreNamed) {
  EXPECT_THAT(For("poll"), ElementsAre("FUSE_NOTIFY_POLL"));
  EXPECT_THAT(For("store"),
              ElementsAre("FUSE_NOTIFY_DELETE", "FUSE_NOTIFY_STORE"));
  EXPECT_THAT(For("also"), ElementsAre("dev_operations.write"));
  EXPECT_THAT(For("notify"), ElementsAre("dev_operations.write"));
  EXPECT_THAT(For("later"), ElementsAre("second.write"));
}

}  // namespace
}  // namespace dcfs
