// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The order of each object by itself. What is kept apart by it is in the tests
// of whoever takes it.
// No proof: crux has no second coroutine that waits for the first.
#include "dcfs/object_order.h"

#include <optional>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ringwork/co.h"
#include "ringwork/testonly/fake_io.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Eq;
using ::testing::Not;
using ::testing::Optional;

using Taken = co::Request<absl::StatusOr<ObjectOrder::Held>>;

TEST(ObjectOrderTest, OneObjectHasOneHolderAndAnotherObjectItsOwn) {
  AssertMayWaitForDisk();
  co::FakeIo io;
  ObjectOrder order;
  std::optional<Taken> first;
  first.emplace(io, order.Take(1));
  Taken second(io, order.Take(1));
  Taken third(io, order.Take(1));
  Taken other(io, order.Take(2));
  for (Taken *request : {&*first, &second, &third, &other}) request->Start();
  EXPECT_THAT(first->result(), Optional(IsOk()));
  EXPECT_THAT(other.result(), Optional(IsOk()));
  EXPECT_THAT(second.result(), Eq(std::nullopt));

  first.reset();
  io.inbox().FinishAnswered();
  EXPECT_THAT(second.result(), Optional(IsOk()));
  EXPECT_THAT(third.result(), Eq(std::nullopt));
  second.result().reset();
  io.inbox().FinishAnswered();
  EXPECT_THAT(third.result(), Optional(IsOk()));
}

TEST(ObjectOrderTest, WhoIsCancelledAsItWaitsLeavesTheOrderToTheNext) {
  AssertMayWaitForDisk();
  co::FakeIo io;
  ObjectOrder order;
  std::optional<Taken> first;
  first.emplace(io, order.Take(1));
  Taken cancelled(io, order.Take(1));
  Taken next(io, order.Take(1));
  for (Taken *request : {&*first, &cancelled, &next}) request->Start();
  cancelled.Cancel();
  io.inbox().FinishAnswered();
  EXPECT_THAT(cancelled.result(), Optional(Not(IsOk())));
  EXPECT_THAT(next.result(), Eq(std::nullopt));
  first.reset();
  io.inbox().FinishAnswered();
  EXPECT_THAT(next.result(), Optional(IsOk()));
}

}  // namespace
}  // namespace dcfs
