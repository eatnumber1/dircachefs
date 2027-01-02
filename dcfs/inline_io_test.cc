// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/inline_io.h"

#include <optional>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/proved_test.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ringwork/co.h"
#include "ringwork/inbox.h"
#include "ringwork/io.h"
#include "ringwork/turns.h"

namespace dcfs {
namespace {

// An operation's call, which counts how often it is made.
struct Counted {
  int operator()() {
    ++calls;
    return answer;
  }
  int answer = 0;
  int calls = 0;
};

// Whatever the call answers. A cancellation that comes after it does not make
// the call again.
PROVED_TEST(InlineIoTest, AnOperationIsCalledOnceAndAnsweredAtOnce) {
  Counted call = {.answer = static_cast<int>(Any32("answer"))};
  co::Operation operation(call);
  InlineIo io;
  std::optional<int> result = io.Submit(operation);
  EXPECT_EQ(call.calls, 1);
  EXPECT_TRUE(result == call.answer);
  io.Cancel(operation);
  EXPECT_EQ(call.calls, 1);
  SOMETIMES(call.answer < 0);
}

co::Co<unsigned> One() { co_return 1; }

// Awaits so often that it is put off twice.
co::Co<absl::StatusOr<unsigned>> AwaitsOften() {
  unsigned awaited = 0;
  while (awaited < 2 * co::Turns::kHandovers) awaited += co_await One();
  co_return awaited;
}

// No proof: tried crux-llvm, which can only run this one case, as here: nothing
// in it is unknown.
TEST(InlineIoTest, ARequestThatIsPutOffIsAnsweredToo) {
  AssertMayWaitForDisk();
  InlineIo io;
  co::Request<absl::StatusOr<unsigned>> request(io, AwaitsOften());
  EXPECT_THAT(AnswerAtOnce(io, request),
              absl_testing::IsOkAndHolds(2 * co::Turns::kHandovers));
}

// No proof: tried in the one above, and crux ends in absl::Mutex, the inbox's
// lock, whose check for deadlocks asks sysconf(3).
TEST(InlineIoTest, ItsInboxHasNothingToFinish) {
  Counted call = {.answer = 1};
  co::Operation operation(call);
  InlineIo io;
  ASSERT_EQ(io.Submit(operation), 1);
  io.inbox().FinishAnswered();
  EXPECT_EQ(call.calls, 1);
}

}  // namespace
}  // namespace dcfs
