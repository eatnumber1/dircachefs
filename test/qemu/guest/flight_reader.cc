// SPDX-License-Identifier: MIT
#include "test/qemu/guest/flight_reader.h"

#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/flight_stream.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs::testonly {
namespace {

// One read of trace_pipe_raw returns at most one page, 4096 bytes on x86_64
// (flight_decoder.h; flight_pages_test.cc's kPageSize).
constexpr size_t kReadBytes = 4096;

// Writes one whole frame to `out`: write(2) may write short, or fail EINTR
// after writing nothing; both are completed inside. Any other error, a
// closed pipe's EPIPE among them, is the caller's.
absl::Status WriteFrame(const BorrowedFd &out, std::string_view frame) {
  size_t done = 0;
  while (done < frame.size()) {
    absl::StatusOr<size_t> written =
        backing::Write(out.get(), frame.data() + done, frame.size() - done);
    if (written.ok()) {
      done += *written;
      continue;
    }
    if (StatusToErrno(written.status()) == EINTR) continue;
    return written.status();
  }
  return absl::OkStatus();
}

// Drains one CPU's trace_pipe_raw. EAGAIN, or EWOULDBLOCK which is the same
// number on Linux, is "no more data now"; a read of 0 bytes is the same.
absl::Status DrainCpuPipe(std::string_view pipe_path, int cpu,
                          const BorrowedFd &out, FlightDrainStats *stats) {
  ASSIGN_OR_RETURN(FileDescriptor pipe, backing::Openat(DirFd::Cwd(), pipe_path,
                                                        O_RDONLY | O_NONBLOCK));
  absl::FixedArray<char> buf(kReadBytes);
  while (true) {
    absl::StatusOr<size_t> page = backing::Read(pipe, buf.data(), buf.size());
    if (!page.ok()) {
      if (StatusToErrno(page.status()) == EAGAIN) return absl::OkStatus();
      return page.status();
    }
    if (*page == 0) return absl::OkStatus();
    RETURN_IF_ERROR(WriteFrame(
        out, EncodeFlightFrame(static_cast<uint16_t>(cpu),
                               std::string_view(buf.data(), *page))));
    ++stats->frames;
    stats->bytes += *page;
    ++stats->per_cpu_frames[cpu];
  }
}

}  // namespace

absl::Status DrainFlightPages(const Tracefs &tracefs, int out_fd,
                              FlightDrainStats *stats) {
  ASSIGN_OR_RETURN(std::vector<std::string> entries,
                   ListDirectory(tracefs.Path("per_cpu")));
  BorrowedFd out(out_fd);
  for (const std::string &entry : entries) {
    // per_cpu holds the cpuN directories of the possible CPUs
    // (kernel/trace/trace.c's per-cpu dentry creation, Linux v6.18.59);
    // another name is a surprise the caller should see.
    int cpu = -1;
    std::string_view digits(entry);
    constexpr std::string_view kCpuPrefix = "cpu";
    if (!digits.starts_with(kCpuPrefix) ||
        !absl::SimpleAtoi(digits.substr(kCpuPrefix.size()), &cpu) || cpu < 0) {
      return absl::InvalidArgumentError(
          absl::StrCat("unexpected tracefs per_cpu entry: ", entry));
    }
    RETURN_IF_ERROR(DrainCpuPipe(
        tracefs.Path(absl::StrCat("per_cpu/", entry, "/trace_pipe_raw")), cpu,
        out, stats));
  }
  return absl::OkStatus();
}

}  // namespace dcfs::testonly
