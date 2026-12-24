// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/write_error.h"

#include <cerrno>
#include <cstdint>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(WriteErrorTest, EveryOpenThatWasThereIsToldOnce) {
  WriteError error;
  uint64_t one = error.Sample();
  uint64_t other = error.Sample();
  EXPECT_EQ(error.Tell(one), 0);
  error.Fail(ENOSPC);
  EXPECT_EQ(error.Tell(one), ENOSPC);
  EXPECT_EQ(error.Tell(one), 0);
  EXPECT_EQ(error.Tell(other), ENOSPC);
  EXPECT_EQ(error.Tell(other), 0);
}

TEST(WriteErrorTest, AnOpenMadeAfterIsToldIfNobodyWas) {
  WriteError error;
  error.Fail(EIO);
  EXPECT_EQ(error.Untold(), EIO);
  uint64_t first = error.Sample();
  uint64_t second = error.Sample();
  EXPECT_EQ(error.Tell(first), EIO);
  EXPECT_EQ(error.Untold(), 0);
  uint64_t late = error.Sample();
  EXPECT_EQ(error.Tell(late), 0);
  EXPECT_EQ(error.Tell(second), EIO);
}

TEST(WriteErrorTest, ANewFailureIsToldToAllAgain) {
  WriteError error;
  uint64_t told = error.Sample();
  uint64_t slow = error.Sample();
  error.Fail(EIO);
  EXPECT_EQ(error.Tell(told), EIO);
  uint64_t late = error.Sample();
  error.Fail(ENOSPC);
  EXPECT_EQ(error.Tell(told), ENOSPC);
  EXPECT_EQ(error.Tell(late), ENOSPC);
  // Two failures between two fsyncs are told as one, the last.
  EXPECT_EQ(error.Tell(slow), ENOSPC);
  EXPECT_EQ(error.Tell(slow), 0);
  // Two that nobody was told of are one failure.
  error.Fail(EIO);
  error.Fail(EIO);
  EXPECT_EQ(error.Tell(told), EIO);
  EXPECT_EQ(error.Tell(told), 0);
}

}  // namespace
}  // namespace dcfs
