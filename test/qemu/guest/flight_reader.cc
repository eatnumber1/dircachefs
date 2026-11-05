// SPDX-License-Identifier: MIT
#include "test/qemu/guest/flight_reader.h"

#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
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

// Returns the CPU numbers found in the instance's per_cpu directory, sorted
// numerically. Each entry must be "cpuN" with N >= 0.
absl::StatusOr<std::vector<int>> ListInstanceCpus(const Tracefs &tracefs) {
  ASSIGN_OR_RETURN(std::vector<std::string> entries,
                   ListDirectory(tracefs.Path("per_cpu")));
  std::vector<int> cpus;
  cpus.reserve(entries.size());
  constexpr std::string_view kCpuPrefix = "cpu";
  for (const std::string &entry : entries) {
    int cpu = -1;
    std::string_view digits(entry);
    if (!digits.starts_with(kCpuPrefix) ||
        !absl::SimpleAtoi(digits.substr(kCpuPrefix.size()), &cpu) || cpu < 0) {
      return absl::InvalidArgumentError(
          absl::StrCat("unexpected tracefs per_cpu entry: ", entry));
    }
    cpus.push_back(cpu);
  }
  absl::c_sort(cpus);
  return cpus;
}

struct CpuStats {
  uint64_t read_events = 0;
  uint64_t dropped = 0;
  uint64_t overrun = 0;
  uint64_t commit_overrun = 0;
};

// Reads per_cpu/cpuN/stats and extracts the counters from "read events:",
// "dropped events:", "overrun:", and "commit overrun:".
absl::StatusOr<CpuStats> ReadCpuStats(std::string_view path) {
  ASSIGN_OR_RETURN(std::string content, testonly::ReadFileToString(path));
  CpuStats stats;
  for (std::string_view line :
       absl::StrSplit(content, '\n', absl::SkipEmpty())) {
    line = absl::StripAsciiWhitespace(line);
    constexpr std::string_view kReadEvents = "read events:";
    constexpr std::string_view kDroppedEvents = "dropped events:";
    constexpr std::string_view kCommitOverrun = "commit overrun:";
    constexpr std::string_view kOverrun = "overrun:";
    if (line.starts_with(kReadEvents)) {
      (void)absl::SimpleAtoi(
          absl::StripLeadingAsciiWhitespace(line.substr(kReadEvents.size())),
          &stats.read_events);
    } else if (line.starts_with(kDroppedEvents)) {
      (void)absl::SimpleAtoi(
          absl::StripLeadingAsciiWhitespace(line.substr(kDroppedEvents.size())),
          &stats.dropped);
    } else if (line.starts_with(kCommitOverrun)) {
      (void)absl::SimpleAtoi(
          absl::StripLeadingAsciiWhitespace(line.substr(kCommitOverrun.size())),
          &stats.commit_overrun);
    } else if (line.starts_with(kOverrun)) {
      (void)absl::SimpleAtoi(
          absl::StripLeadingAsciiWhitespace(line.substr(kOverrun.size())),
          &stats.overrun);
    }
  }
  return stats;
}

}  // namespace

absl::Status DrainFlightPages(const Tracefs &tracefs, int out_fd,
                              FlightDrainStats *stats) {
  ASSIGN_OR_RETURN(std::vector<int> cpus, ListInstanceCpus(tracefs));
  BorrowedFd out(out_fd);
  for (int cpu : cpus) {
    RETURN_IF_ERROR(DrainCpuPipe(
        tracefs.Path(absl::StrCat("per_cpu/cpu", cpu, "/trace_pipe_raw")), cpu,
        out, stats));
  }
  return absl::OkStatus();
}

absl::Status WriteFlightSetupRecord(const Tracefs &tracefs, int out_fd,
                                    std::string_view uname_release) {
  ASSIGN_OR_RETURN(std::vector<int> cpus, ListInstanceCpus(tracefs));
  std::string text =
      absl::StrCat("uname=", uname_release, "\ncpus=", cpus.size(), "\n");
  return WriteFrame(BorrowedFd(out_fd),
                    EncodeFlightRecord(FlightRecordKind::kSetup, text));
}

absl::Status WriteFlightStatsRecord(const Tracefs &tracefs, int out_fd) {
  ASSIGN_OR_RETURN(std::vector<int> cpus, ListInstanceCpus(tracefs));
  std::string text;
  for (int cpu : cpus) {
    std::string stats_path =
        tracefs.Path(absl::StrCat("per_cpu/cpu", cpu, "/stats"));
    ASSIGN_OR_RETURN(CpuStats stats, ReadCpuStats(stats_path));
    absl::StrAppend(&text, "cpu", cpu, " read_events=", stats.read_events,
                    " dropped=", stats.dropped, " overrun=", stats.overrun,
                    " commit_overrun=", stats.commit_overrun, "\n");
  }
  return WriteFrame(BorrowedFd(out_fd),
                    EncodeFlightRecord(FlightRecordKind::kStats, text));
}

}  // namespace dcfs::testonly
