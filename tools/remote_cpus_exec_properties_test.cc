// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An action that asks a BuildBuddy executor for CPUs does it through
// remote_cpus (tools/remote_cpus.bzl): `EstimatedCPU` alone is overridden by
// the service's own prediction (a test that asked for 16 got 3 cores); only
// `EstimatedComputeUnits` beside it turns that off. The genquery lists every
// rule the tests reach that sets the first without the second.
#include <string>

#include "absl/status/status_matchers.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace {

using ::absl_testing::IsOkAndHolds;

TEST(RemoteCpusExecPropertiesTest, NoRuleAsksForCpusAlone) {
  EXPECT_THAT(dcfs::ReadFileToString(
                  dcfs::TestVariable("ASKING_WITHOUT_UNITS").value_or("")),
              IsOkAndHolds(::testing::IsEmpty()))
      << "rules whose exec_properties set EstimatedCPU without "
         "EstimatedComputeUnits; fix: build the dict with remote_cpus "
         "(tools/remote_cpus.bzl)";
}

}  // namespace
