// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/wrapper_calls.h"

#include <fcntl.h>
#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "gtest/gtest.h"

// The linker defines these for a section named like a C identifier, around
// whatever the binary put in it. Only a binary with a counter links this
// file, so the section is not empty.
extern "C" {
// NOLINTBEGIN(readability-identifier-naming): the linker's names
extern const bedrock::WrapperCalls __start_dcfs_wrappers[];
extern const bedrock::WrapperCalls __stop_dcfs_wrappers[];
// NOLINTEND(readability-identifier-naming)
}

namespace bedrock {
namespace {

// What gtest runs with no --gtest_filter: every test. A command line without
// the flag therefore does not override the filter the run reports.
constexpr char kGtestDefaultFilter[] = "*";

// A page of counters shared with the children this process forks, one for
// each counter of the section: a wrapper that fires in a child (a daemon
// that detaches, a process of a namespace) still counts for the run. Made
// when the binary starts (WrapperCallsEnvironment), before any wrapper of open
// can count: making it opens a file, so a firing of such a wrapper during it
// would come back here. (A child that execs, as a threadsafe death test
// does, starts a page of its own.)
std::span<std::atomic<uint64_t>> SharedFires() {
  static std::span<std::atomic<uint64_t>> page = [] {
    size_t count = LinkedWrapperCalls().size();
    // A shared mapping of /dev/zero is anonymous memory a fork keeps shared.
    absl::StatusOr<FileDescriptor> zero = syscalls::open("/dev/zero", O_RDWR);
    CHECK_OK(zero);
    absl::StatusOr<void *> mapped =
        syscalls::mmap(nullptr, count * sizeof(std::atomic<uint64_t>),
                       PROT_READ | PROT_WRITE, MAP_SHARED, *zero, 0);
    CHECK_OK(mapped);
    return SpanOf(static_cast<std::atomic<uint64_t> *>(*mapped), count);
  }();
  return page;
}

// The counter's place in the section, or nullopt if it is not in it.
std::optional<size_t> SectionIndex(const WrapperCalls *counter) {
  if (counter < __start_dcfs_wrappers || counter >= __stop_dcfs_wrappers) {
    return std::nullopt;
  }
  return static_cast<size_t>(counter - __start_dcfs_wrappers);
}

// What /proc/self/<name> holds.
std::string ReadSelf(std::string_view name) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(absl::StrCat("/proc/self/", name), O_RDONLY);
  CHECK_OK(fd);
  absl::StatusOr<std::string> text = ReadAll(*fd);
  CHECK_OK(text);
  return *text;
}

// The number of shards this run is one of (1: not sharded), as gtest reads it
// from the environment (run-qemu.sh passes it into the guest).
int TotalShards() {
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> environment =
      ReadEnvironment();
  CHECK_OK(environment);
  int shards = 1;
  if (auto total = environment->find("GTEST_TOTAL_SHARDS");
      total != environment->end()) {
    CHECK(absl::SimpleAtoi(total->second, &shards)) << total->second;
  }
  return shards;
}

// Fails the run, at its end, for each wrapper that should have fired and did
// not.
class WrapperCallsEnvironment : public ::testing::Environment {
 public:
  // The shared page exists before any test forks.
  WrapperCallsEnvironment() { SharedFires(); }

  void TearDown() override {
    WrapperFlags flags = ReadWrapperFlags(ReadSelf("cmdline"));
    const ::testing::UnitTest &unit = *::testing::UnitTest::GetInstance();
    WrapperRun run = {
        .declared = flags.declared,
        .cover_list = flags.cover_list,
        .filter_overridden =
            flags.filter_repeated ||
            GTEST_FLAG_GET(filter) !=
                flags.gtest_filter.value_or(kGtestDefaultFilter),
        .total_shards = TotalShards(),
        .repeat = GTEST_FLAG_GET(repeat),
        .also_run_disabled = GTEST_FLAG_GET(also_run_disabled_tests),
        .failed = unit.Failed(),
        .skipped = unit.skipped_test_count(),
    };
    for (const std::string &line : UnfiredWrappers(LinkedWrapperCalls(), run)) {
      ADD_FAILURE() << line;
    }
  }
};

// Installed when the binary starts, before RUN_ALL_TESTS: the object is
// linked by any counter's Fired(). The main is gtest_main's, so only a
// global's constructor runs before it.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wglobal-constructors"
[[maybe_unused]] const ::testing::Environment *environment =
    ::testing::AddGlobalTestEnvironment(new WrapperCallsEnvironment);
#pragma clang diagnostic pop

}  // namespace

void WrapperCalls::Fired() {
  fires.fetch_add(1, std::memory_order_relaxed);
  if (std::optional<size_t> index = SectionIndex(this); index.has_value()) {
    SharedFires()[*index].fetch_add(1, std::memory_order_relaxed);
  }
}

uint64_t WrapperCalls::Total() const {
  uint64_t total = fires.load(std::memory_order_relaxed);
  // This process's own firings are in both; the children's only in the page.
  if (std::optional<size_t> index = SectionIndex(this); index.has_value()) {
    total =
        std::max(total, SharedFires()[*index].load(std::memory_order_relaxed));
  }
  return total;
}

WrapperFlags ReadWrapperFlags(std::string_view cmdline) {
  WrapperFlags flags;
  for (std::string_view arg : absl::StrSplit(cmdline, '\0')) {
    if (absl::ConsumePrefix(&arg, "--dcfs_wrappers=")) {
      flags.declared = std::string(arg);
    } else if (absl::ConsumePrefix(&arg, "--dcfs_wrapper_cover=")) {
      flags.cover_list = std::string(arg);
    } else if (absl::ConsumePrefix(&arg, "--gtest_filter=")) {
      flags.filter_repeated = flags.gtest_filter.has_value();
      flags.gtest_filter = std::string(arg);
    }
  }
  return flags;
}

std::span<const WrapperCalls> LinkedWrapperCalls() {
  // The linker puts the end at or after the start.
  return SpanOf(
      __start_dcfs_wrappers,
      static_cast<size_t>(__stop_dcfs_wrappers - __start_dcfs_wrappers));
}

std::vector<std::string> UnfiredWrappers(std::span<const WrapperCalls> counters,
                                         const WrapperRun &run) {
  bool suite = run.declared == "suite";
  bool partial = run.filter_overridden || run.total_shards > 1 ||
                 run.repeat != 1 || run.also_run_disabled || run.failed ||
                 run.skipped > 0;
  std::vector<std::string> lines;
  if ((!suite && run.declared != "scenario") || partial) return lines;
  for (const WrapperCalls &counter : counters) {
    bool required = counter.scope == WrapperScope::kScenario ||
                    (counter.scope == WrapperScope::kSuite && suite);
    if (required && counter.Total() == 0) {
      lines.push_back(absl::StrCat(
          "the wrapper at ", counter.where.file_name(), ":",
          counter.where.line(), " (", counter.where.function_name(),
          ") never fired: its --wrap binds no call this test makes, or the "
          "call never reached the point where the wrapper acts",
          run.cover_list.empty()
              ? ""
              : absl::StrCat("; this target runs only the tests of ",
                             run.cover_list,
                             ": add a test that fires it to that list")));
    }
  }
  return lines;
}

}  // namespace bedrock
