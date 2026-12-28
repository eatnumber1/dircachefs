// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What `dcfs stats` calls, for the proof of its exit status: the system calls
// and those of stdio, each of which may fail, and the two texts, which
// dcfs/stats_test.cc tests: here each is one letter.
#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/stats.h"
#include "tools/parser_proof/command_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

CommandGhost g_command = {};

namespace {

// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern int g_errno __asm__("proof_errno");
int g_errno = ENOTTY;

constexpr int kMount = 3;  // any other than the standard streams'
constexpr std::string_view kForPerson = "t";
constexpr std::string_view kForPrometheus = "p";

bool Fails(const void *absl_nonnull name) {
  bool fails = Either(name);
  g_command.failed |= fails;
  return fails;
}

std::string TextOf(std::string_view mountpoint, const Stats &stats,
                   std::string_view text) {
  Check(mountpoint == "/m", "of-another-mount");
  Check(g_command.answered && stats.metadata_requests == g_command.requests,
        "of-other-stats");
  return std::string(text);
}

}  // namespace

std::string StatsText(std::string_view mountpoint, const Stats &stats,
                      absl::TimeZone) {
  return TextOf(mountpoint, stats, kForPerson);
}
std::string StatsPrometheus(std::string_view mountpoint, const Stats &stats) {
  return TextOf(mountpoint, stats, kForPrometheus);
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).
absl::Status CloseMount(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseMount(int *absl_nonnull fd) {
  if (*fd == kMount) g_command.open = false;
  *fd = -1;
  return absl::OkStatus();
}

int *absl_nonnull Errno() __asm__("__errno_location");
int *absl_nonnull Errno() { return &g_errno; }

int Ioctl(int fd, uint64_t request, Stats *absl_nonnull stats) __asm__("ioctl");
int Ioctl(int fd, uint64_t request, Stats *absl_nonnull stats) {
  Check(fd == kMount && g_command.open, "asks-another-file");
  Check(request == kDcfsIocStats, "another-ioctl");
  if (Fails("ioctl")) return -1;
  g_command.requests = static_cast<int64_t>(Any64("requests"));
  g_command.answered = true;
  stats->metadata_requests = g_command.requests;
  return 0;
}

// absl::PrintF of one string.
int Print(std::FILE *absl_nullable, const void *absl_nonnull, size_t, const std::string *absl_nonnull const *absl_nonnull arguments, size_t count) __asm__(
    "_ZN4absl12lts_2026081719str_format_internal7"
    "FprintFEP8_IO_FILENS1_21UntypedFormatSpecImpl"
    "ENS0_4SpanIKNS1_13FormatArgImplEEE");
int Print(std::FILE *absl_nullable, const void *absl_nonnull, size_t,
          const std::string *absl_nonnull const *absl_nonnull arguments,
          size_t count) {
  Check(count == 1, "prints-one-text");
  std::string_view text = **arguments;
  Check(text == kForPerson || text == kForPrometheus, "another-text");
  ++g_command.printed;
  g_command.prometheus = text == kForPrometheus;
  return 0;
}

int Flush(std::FILE *absl_nullable) __asm__("fflush");
int Flush(std::FILE *absl_nullable) { return Fails("fflush") ? EOF : 0; }
int Error(std::FILE *absl_nullable) __asm__("ferror");
int Error(std::FILE *absl_nullable) { return Fails("ferror") ? 1 : 0; }

// The time zone of the machine, which only the text reads.
void *absl_nullable LocalZone() __asm__(
    "_ZN4absl12lts_2026081713time_internal4cctz15local_time_zoneEv");
void *absl_nullable LocalZone() { return nullptr; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

// The linker resolves this name, as the symbol it overrides.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::StatusOr<FileDescriptor>
OpenMount(std::string_view path, int flags, mode_t) __asm__(
    "_ZN7bedrock8syscalls4openENSt3__117basic_string_viewIcNS1_11char_"
    "traitsIcEEEEij");
absl::StatusOr<FileDescriptor> OpenMount(std::string_view path, int flags,
                                         mode_t) {
  dcfs::Check(path == "/m", "opens-another");
  dcfs::Check(flags == (O_RDONLY | O_DIRECTORY), "other-flags");
  if (dcfs::Fails("open")) return ErrnoToStatus(ENOENT, "");
  dcfs::g_command.open = true;
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = dcfs::kMount;
  return fd;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace bedrock
