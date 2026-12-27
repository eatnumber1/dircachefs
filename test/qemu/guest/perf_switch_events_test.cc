// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The software perf event that dcfs waits for a thread's next context switch
// with (F1045), in the User-Mode Linux guests: arch/um has none of its own, so
// 0010-um-software-perf-events.patch gives it (third_party/linux). The facts
// about the event itself are kernel_facts_caller_syscall_test.cc's.
#include <linux/perf_event.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <future>
#include <thread>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

TEST(PerfSwitchEventsTest, ASwitchOfAnotherThreadIsSampledAndEndsAPoll) {
  std::promise<pid_t> started;
  std::promise<void> go;
  std::promise<void> finish;
  std::thread sleeper([&] {
    started.set_value(syscalls::gettid());
    go.get_future().wait();
    finish.get_future().wait();
  });
  pid_t tid = started.get_future().get();

  absl::StatusOr<FileDescriptor> event = PerfEventOpenContextSwitches(tid);
  EXPECT_THAT(event.status(), IsOk());
  if (event.ok()) {
    size_t size = 2 * syscalls::page_size();
    absl::StatusOr<void *> buffer =
        syscalls::mmap(nullptr, size, PROT_READ, MAP_SHARED, *event, 0);
    EXPECT_THAT(buffer.status(), IsOk());
    if (buffer.ok()) {
      absl::StatusOr<int64_t> start = GuestNanoseconds();
      go.set_value();
      EXPECT_THAT(syscalls::poll(*event, POLLIN, -1), IsOkAndHolds(POLLIN));
      absl::StatusOr<int64_t> end = GuestNanoseconds();
      auto *page = static_cast<perf_event_mmap_page *>(*buffer);
      EXPECT_GT(std::atomic_ref(page->data_head).load(), 0U);
      EXPECT_THAT(start.status(), IsOk());
      EXPECT_THAT(end.status(), IsOk());
      if (start.ok() && end.ok()) {
        absl::PrintF("TT-LOG switch_to_poll_ns=%d head=%d\n", *end - *start,
                     std::atomic_ref(page->data_head).load());
      }
      EXPECT_THAT(syscalls::munmap(*buffer, size), IsOk());
    } else {
      go.set_value();
    }
  } else {
    go.set_value();
  }
  finish.set_value();
  sleeper.join();
}

}  // namespace
}  // namespace dcfs
