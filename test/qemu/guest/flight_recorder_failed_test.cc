// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest whose flight recorder failed still passes: the command line says
// dcfs_flight_recorder=fail (qemu_cc_test `flight_recorder = "fail"`), so
// init's recorder fails at once. The test shows that it did (the failure file
// has the reason, no pid file) and passes; the host check wants an empty
// stream. An init that failed or hung on a failed recorder would not pass.
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/flight_recorder.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

TEST(FlightRecorderFailedTest, TheTestPassesThoughTheRecorderFailed) {
  ASSERT_OK_AND_ASSIGN(std::string failure,
                       ReadFileToString(kFlightRecorderFailureFile));
  EXPECT_THAT(failure,
              HasSubstr("flight_recorder: INTERNAL: failing on purpose"));
  EXPECT_THAT(ReadFileToString(kFlightRecorderPidFile),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
