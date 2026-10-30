// SPDX-License-Identifier: MIT
// The testonly program's events (lane_rootfs_events.h): with DCFS_ROOTFS_TRACE
// naming an output, each event is one line "DCFS-ROOTFS <trace> <json>",
// written with one write(2) (docs/plan/notes/lane-rootfs-trace-2026-10-30.md,
// "Events"). <trace> is DCFS_ROOTFS_TRACE_NAME ("t" without it). Then, and
// only then, DCFS_LANE_ROOTFS_CRASH_AT=<point>[:<n>] ends the process at the
// n-th time (1 without it) it reaches crash point <point>,
// DCFS_LANE_ROOTFS_PAUSE_AT=<point>:<fifo> holds it at the first time it
// reaches <point> until a test has opened the FIFO <fifo> for writing and
// closed it again, and DCFS_LANE_ROOTFS_FAULT (no_global, no_key_lock) builds
// in a code fault.
#include <fcntl.h>
#include <sys/file.h>

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_process.h"
#include "third_party/debian/lane_rootfs_events.h"

namespace dcfs::lane_rootfs {
namespace {

// The exit status of a crash: neither the program's success (0), failure (1)
// nor usage error (2), so that a test tells it apart.
constexpr int kCrashExit = 3;
// A line that cannot be written leaves a trace that is no answer; the
// process stops at once rather than go on unrecorded.
constexpr int kTraceFailedExit = 4;

std::string Env(const char *name) {
  const char *value = std::getenv(name);
  return value == nullptr ? "" : value;
}

class Recorder final : public Events {
 public:
  Recorder(FileDescriptor out, std::string trace, std::string cache_root,
           std::string crash_point, int crash_at, std::string pause_point,
           std::string pause_fifo, std::optional<Fault> fault)
      : out_(std::move(out)),
        trace_(std::move(trace)),
        mutex_path_(absl::StrCat(cache_root, "/.trace.lock")),
        crash_point_(std::move(crash_point)),
        crash_at_(crash_at),
        pause_point_(std::move(pause_point)),
        pause_fifo_(std::move(pause_fifo)),
        fault_(fault),
        actor_(absl::StrCat(syscalls::getpid())) {}

  bool Recording() const override { return true; }

  void Emit(std::string_view ev, std::initializer_list<Field> fields) override {
    std::string line = absl::StrCat("DCFS-ROOTFS ", trace_, " {\"ev\":\"", ev,
                                    "\",\"a\":\"", actor_, "\"");
    for (const Field &field : fields) {
      const std::string_view quote = field.bare ? "" : "\"";
      absl::StrAppend(&line, ",\"", field.name, "\":", quote, field.value,
                      quote);
    }
    absl::StrAppend(&line, "}\n");
    // One write: O_APPEND puts it at the end in one piece (open(2),
    // O_APPEND), and a terminal takes a write this short whole.
    const absl::StatusOr<size_t> n =
        syscalls::write(out_, line.data(), line.size());
    if (!n.ok() || *n != line.size()) Die("write of a trace line", n.status());
  }

  void Serialized(absl::FunctionRef<void()> step) override {
    if (!mutex_.valid()) {
      absl::StatusOr<FileDescriptor> fd =
          syscalls::open(mutex_path_, O_RDONLY | O_CREAT | O_CLOEXEC, 0644);
      if (!fd.ok()) Die("open of the trace mutex", fd.status());
      mutex_ = *std::move(fd);
    }
    // Blocking: every holder runs one syscall and one write before it lets
    // go (the note, "Order of events").
    if (const absl::Status locked = syscalls::flock(mutex_, LOCK_EX);
        !locked.ok()) {
      Die("lock of the trace mutex", locked);
    }
    step();
    if (const absl::Status unlocked = syscalls::flock(mutex_, LOCK_UN);
        !unlocked.ok()) {
      Die("unlock of the trace mutex", unlocked);
    }
  }

  void CrashPoint(std::string_view point,
                  absl::FunctionRef<void()> close_locks) override {
    if (point == pause_point_ && !paused_) {
      paused_ = true;
      Pause();
    }
    if (point != crash_point_ || ++reached_ != crash_at_) return;
    // The lock descriptors are closed inside the mutex, each the last
    // reference to its open file description, so its lock goes there
    // (flock(2): released "when all such file descriptors have been
    // closed"); left to _exit they would go after the line, in an order a
    // try in between could see (the note, "Order of events").
    Serialized([&] {
      Emit("crash", {});
      close_locks();
    });
    syscalls::_exit(kCrashExit);
  }

  bool Has(Fault fault) const override { return fault_ == fault; }

 private:
  // Waits on the FIFO's events, outside the trace mutex. The test holds its
  // read end (testonly/pause_gate.h), so the open for writing returns at
  // once (fifo(7): it blocks only "until the other end is opened also"),
  // and the byte written tells the test this process is here. poll(2) with
  // no events waits for POLLERR, which the write end of a pipe gets "when
  // the read end has been closed" (a FIFO's too, on Linux: fs/pipe.c,
  // pipe_poll): the test's close lets the process go on.
  void Pause() {
    absl::StatusOr<FileDescriptor> fifo =
        syscalls::open(pause_fifo_, O_WRONLY | O_CLOEXEC);
    if (!fifo.ok()) Die("open of the pause FIFO", fifo.status());
    const char byte = 0;
    const absl::StatusOr<size_t> n = syscalls::write(*fifo, &byte, 1);
    if (!n.ok()) Die("write of the pause FIFO", n.status());
    // poll(2): "Specifying a negative value in timeout means an infinite
    // timeout."
    constexpr int kNoTimeout = -1;
    const absl::StatusOr<short> woke = syscalls::poll(*fifo, 0, kNoTimeout);
    if (!woke.ok()) Die("poll of the pause FIFO", woke.status());
  }

  [[noreturn]] static void Die(std::string_view what,
                               const absl::Status &status) {
    absl::FPrintF(stderr, "lane_rootfs_extract: trace: %s: %s\n", what,
                  status.ToString());
    std::fflush(stderr);
    syscalls::_exit(kTraceFailedExit);
  }

  FileDescriptor out_;
  std::string trace_;
  std::string mutex_path_;
  FileDescriptor mutex_;
  std::string crash_point_;
  int crash_at_;
  int reached_ = 0;
  std::string pause_point_;
  std::string pause_fifo_;
  bool paused_ = false;
  std::optional<Fault> fault_;
  std::string actor_;
};

}  // namespace

absl::StatusOr<std::unique_ptr<Events>> MainEvents(
    const std::string &cache_root) {
  const std::string output = Env("DCFS_ROOTFS_TRACE");
  if (output.empty()) return std::make_unique<Events>();
  std::string trace = Env("DCFS_ROOTFS_TRACE_NAME");
  if (trace.empty()) trace = "t";
  std::string point = Env("DCFS_LANE_ROOTFS_CRASH_AT");
  int at = 1;
  if (const size_t colon = point.find(':'); colon != point.npos) {
    if (!absl::SimpleAtoi(std::string_view(point).substr(colon + 1), &at) ||
        at < 1) {
      return absl::InvalidArgumentError(
          absl::StrCat("DCFS_LANE_ROOTFS_CRASH_AT=", point,
                       ": want <point>[:<n>], n at least 1"));
    }
    point.resize(colon);
  }
  std::string pause = Env("DCFS_LANE_ROOTFS_PAUSE_AT");
  std::string fifo;
  if (!pause.empty()) {
    const size_t colon = pause.find(':');
    if (colon == pause.npos || colon + 1 == pause.size()) {
      return absl::InvalidArgumentError(absl::StrCat(
          "DCFS_LANE_ROOTFS_PAUSE_AT=", pause, ": want <point>:<fifo>"));
    }
    fifo = pause.substr(colon + 1);
    pause.resize(colon);
  }
  std::optional<Fault> fault;
  const std::string named = Env("DCFS_LANE_ROOTFS_FAULT");
  if (named == "no_global") {
    fault = Fault::kNoGlobalLock;
  } else if (named == "no_key_lock") {
    fault = Fault::kNoKeyLock;
  } else if (!named.empty()) {
    return absl::InvalidArgumentError(
        absl::StrCat("DCFS_LANE_ROOTFS_FAULT=", named, ": unknown fault"));
  }
  ASSIGN_OR_RETURN(
      FileDescriptor out,
      syscalls::open(
          output, O_WRONLY | O_APPEND | O_CREAT | O_NOCTTY | O_CLOEXEC, 0644));
  return std::make_unique<Recorder>(std::move(out), std::move(trace),
                                    cache_root, std::move(point), at,
                                    std::move(pause), std::move(fifo), fault);
}

}  // namespace dcfs::lane_rootfs
