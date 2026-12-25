// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/state_dump.h"

#include <cstddef>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The numbers of the marked lines.
std::vector<std::size_t> Marked(const std::vector<std::string_view> &lines) {
  std::vector<bool> traces = StateDumpTraces(lines);
  std::vector<std::size_t> marked;
  for (std::size_t i = 0; i < traces.size(); ++i) {
    if (traces[i]) marked.push_back(i);
  }
  return marked;
}

TEST(StateDumpTracesTest, TheTraceOfEachTaskIsTheDumps) {
  EXPECT_THAT(Marked({"sysrq: Show State", "task:init state:S",
                      "Call Trace:", " <TASK>", "task:kworker/0:1 state:I",
                      "Workqueue: events_freezable mmc_rescan", "Call Trace:",
                      "Showing busy workqueues and worker pools:"}),
              ElementsAre(2, 6));
}

TEST(StateDumpTracesTest, EchoesStampsAndCarriageReturnsAreNoPartOfALine) {
  EXPECT_THAT(
      Marked({"^_[   18.862021] sysrq: Show State\r",
              "[   18.866359] task:init state:S\r",
              "[   18.867794] Call Trace:\r",
              "[   18.962845] Showing busy workqueues and worker pools:\r"}),
      ElementsAre(2));
}

TEST(StateDumpTracesTest, ATraceOutsideADumpIsNotTheDumps) {
  EXPECT_THAT(
      Marked({"task:x", "Call Trace:", "sysrq: Show State", "task:y",
              "Call Trace:", "Showing busy workqueues and worker pools:",
              "task:z", "Call Trace:"}),
      ElementsAre(4));
}

TEST(StateDumpTracesTest, ATraceInADumpThatNoTaskAnnouncedIsNotTheDumps) {
  EXPECT_THAT(
      Marked({"sysrq: Show State", "Call Trace:", "task:x",
              "Call Trace:", "INFO: rcu_sched self-detected stall on CPU",
              "Call Trace:", "BUG: unable to handle page fault",
              "Showing busy workqueues and worker pools:"}),
      ElementsAre(3));
}

TEST(StateDumpTracesTest, ADumpWithNoEndHasNoTraceOfItsOwn) {
  EXPECT_THAT(Marked({"sysrq: Show State", "task:x", "Call Trace:"}),
              IsEmpty());
}

TEST(StateDumpTracesTest, OnlyTheDumpThatEndedCounts) {
  EXPECT_THAT(
      Marked({"sysrq: Show State", "task:x", "Call Trace:", "sysrq: Show State",
              "task:y",
              "Call Trace:", "Showing busy workqueues and worker pools:"}),
      ElementsAre(5));
}

TEST(StateDumpTracesTest, ABracketWithNoStampIsPartOfTheLine) {
  EXPECT_THAT(Marked({"sysrq: Show State", "task:x", "[Call Trace:",
                      "Showing busy workqueues and worker pools:"}),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs
