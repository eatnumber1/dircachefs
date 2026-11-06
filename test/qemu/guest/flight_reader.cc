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
absl::Status WriteFrame(const FileDescriptor &out, std::string_view frame) {
  size_t done = 0;
  while (done < frame.size()) {
    absl::StatusOr<size_t> written =
        backing::Write(out, frame.data() + done, frame.size() - done);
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
                          const FileDescriptor &out, FlightDrainStats *stats) {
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

// The value of the one line "<name>: <decimal>" of a stats file; no such
// line, two of them or a value that is not a decimal number fitting in 64 bits
// is an error naming the counter.
absl::Status ParseCounter(std::string_view text, std::string_view name,
                          uint64_t *value) {
  std::string prefix = absl::StrCat(name, ":");
  int found = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.starts_with(prefix)) {
      continue;
    }
    ++found;
    std::string_view digits =
        absl::StripAsciiWhitespace(line.substr(prefix.size()));
    if (!absl::SimpleAtoi(digits, value)) {
      return absl::InvalidArgumentError(absl::StrCat(
          "stats counter \"", name, "\" is not a number: \"", digits, "\""));
    }
  }
  if (found != 1) {
    return absl::InvalidArgumentError(absl::StrCat(
        "stats counter \"", name, "\" appears ", found, " times, want once"));
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<int>> ListFlightCpus(const Tracefs &tracefs) {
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

absl::StatusOr<FlightCpuStats> ParseFlightCpuStats(std::string_view text) {
  FlightCpuStats stats;
  RETURN_IF_ERROR(ParseCounter(text, "read events", &stats.read_events));
  RETURN_IF_ERROR(ParseCounter(text, "dropped events", &stats.dropped));
  RETURN_IF_ERROR(ParseCounter(text, "overrun", &stats.overrun));
  RETURN_IF_ERROR(ParseCounter(text, "commit overrun", &stats.commit_overrun));
  return stats;
}

absl::Status DrainFlightPages(const Tracefs &tracefs, const FileDescriptor &out,
                              FlightDrainStats *stats) {
  ASSIGN_OR_RETURN(std::vector<int> cpus, ListFlightCpus(tracefs));
  for (int cpu : cpus) {
    RETURN_IF_ERROR(DrainCpuPipe(
        tracefs.Path(absl::StrCat("per_cpu/cpu", cpu, "/trace_pipe_raw")), cpu,
        out, stats));
  }
  return absl::OkStatus();
}

absl::Status DrainFlightPages(const Tracefs &tracefs, int out_fd,
                              FlightDrainStats *stats) {
  BorrowedFd out(out_fd);
  return DrainFlightPages(tracefs, out.get(), stats);
}

absl::Status WriteFlightSetupRecord(const Tracefs &tracefs,
                                    const FileDescriptor &out,
                                    std::string_view uname_release) {
  ASSIGN_OR_RETURN(std::vector<int> cpus, ListFlightCpus(tracefs));
  std::string text =
      absl::StrCat("uname=", uname_release, "\ncpus=", cpus.size(), "\n");
  ASSIGN_OR_RETURN(std::string frame,
                   EncodeFlightRecord(FlightRecordKind::kSetup, text));
  return WriteFrame(out, frame);
}

absl::Status WriteFlightSetupRecord(const Tracefs &tracefs, int out_fd,
                                    std::string_view uname_release) {
  BorrowedFd out(out_fd);
  return WriteFlightSetupRecord(tracefs, out.get(), uname_release);
}

absl::Status WriteFlightStatsRecord(const Tracefs &tracefs,
                                    const FileDescriptor &out) {
  ASSIGN_OR_RETURN(std::vector<int> cpus, ListFlightCpus(tracefs));
  std::string text;
  for (int cpu : cpus) {
    std::string stats_path =
        tracefs.Path(absl::StrCat("per_cpu/cpu", cpu, "/stats"));
    ASSIGN_OR_RETURN(std::string content,
                     testonly::ReadFileToString(stats_path));
    ASSIGN_OR_RETURN(FlightCpuStats stats, ParseFlightCpuStats(content));
    absl::StrAppend(&text, "cpu", cpu, " read_events=", stats.read_events,
                    " dropped=", stats.dropped, " overrun=", stats.overrun,
                    " commit_overrun=", stats.commit_overrun, "\n");
  }
  ASSIGN_OR_RETURN(std::string frame,
                   EncodeFlightRecord(FlightRecordKind::kStats, text));
  return WriteFrame(out, frame);
}

absl::Status WriteFlightStatsRecord(const Tracefs &tracefs, int out_fd) {
  BorrowedFd out(out_fd);
  return WriteFlightStatsRecord(tracefs, out.get());
}

}  // namespace dcfs::testonly
