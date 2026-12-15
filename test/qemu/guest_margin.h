// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How near each end-to-end guest is to the memory its initramfs needs
// (guest_margin_test, BUILD.bazel). The kernel unpacks the image and the
// archives appended to it into the root tmpfs, which may hold half of the
// memory the kernel has then; a guest that exceeds it dies at boot with
// "Initramfs unpacking failed: write error" (row F1519). README.md, "Guest
// image margin", has the kernel functions the limit is read from (Linux
// v6.18; the guests run 6.18.68) and what was measured to check it.
//   file pages <= (mem pages - overhead(mem, cpus) - packed archive pages) / 2
#ifndef TEST_QEMU_GUEST_MARGIN_H_
#define TEST_QEMU_GUEST_MARGIN_H_

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/types/span.h"

namespace dcfs::guest_margin {

// overhead(mem, cpus), the kernel's own reservations: the pages of the memory
// that are neither the root's nor the initrd's, measured for a guest that only
// boots as the memory less the "Memory:" line's total and the initrd it
// frees. No formula: the memmap is allocated a 128 MiB section (512 pages) at
// a time, even a partly present one (mm/sparse.c:sparse_buffer_init and
// mm/sparse.c:__populate_section_memmap, Linux v6.18), so it steps as the
// memory passes a multiple of 128 MiB; hash tables are sized from it; each
// CPU takes pages.
// A guest with a memory or CPU count not here fails the test: measure it.
struct Overhead {
  int mem_mib;
  int cpus;
  uint64_t pages;
};

// The kernel series the table was measured on (major.minor of the release in
// its configuration, third_party/linux:config): another series fails the
// test. The branch fixes the series and Alpine's builds inside it come as they
// are (third_party/alpine/README.md); 6.18.67 and 6.18.68 measured equal to
// within a page.
inline constexpr std::string_view kMeasuredSeries = "6.18";

// Measured on the remote executors (TCG): 1 and 2 CPUs differ by 57 pages
// (228 KiB) at 256, 320 and 1024 MiB, 1 and 3 CPUs by 114 pages at 384 (guests
// booted with ignore_loglevel: "79916K reserved" with one CPU, "80372K
// reserved" with three, the same "Freeing initrd memory: 31852K"; 12114 + 114
// is the 3 CPUs' entry, 2026-12-14); a section of memmap steps at 288, 448,
// 576 and 704 MiB.
inline constexpr Overhead kOverheads[] = {
    {256, 1, 11506},  {256, 2, 11563},  {288, 1, 12018}, {320, 1, 12018},
    {320, 2, 12075},  {384, 1, 12114},  {384, 3, 12228}, {448, 1, 12626},
    {512, 1, 12626},  {576, 1, 13138},  {704, 1, 13842}, {896, 2, 14411},
    {1024, 1, 14867}, {1024, 2, 14923},
};

// What one archive weighs, from gzip_unpacked_size.
struct ArchiveSize {
  uint64_t unpacked_bytes = 0;
  // The bytes the kernel is handed.
  uint64_t packed_bytes = 0;
  // tmpfs_pages.h.
  uint64_t file_pages = 0;
};

// One guest test: its memory and the archives its initramfs is made of, by
// the name a size is known by (BUILD.bazel).
struct Guest {
  std::string target;
  // run-qemu.sh --mem of the default configuration.
  int mem_mib = 0;
  int cpus = 0;
  std::string image;
  std::string modules;
  // Empty when the test has none: the image holds its scripts.
  std::string scripts;
  // Empty when the test has no RAM disks.
  std::string ram_disks;
};

struct Row {
  std::string target;
  int mem_mib = 0;
  int cpus = 0;
  uint64_t image_bytes = 0;
  uint64_t modules_bytes = 0;
  uint64_t scripts_bytes = 0;
  uint64_t ram_disks_bytes = 0;
  uint64_t packed_bytes = 0;
  uint64_t file_pages = 0;
  // What the root tmpfs may hold, in pages.
  uint64_t limit_pages = 0;
  // (limit_pages - file_pages) in 1e6 bytes; negative when it does not fit.
  double margin_mb = 0;
};

struct Report {
  // Every guest whose sizes are all known, the nearest first.
  std::vector<Row> rows;
  // One message for each guest below the floor, and for each archive of a
  // guest that has no size: that guest is neither passed nor in `rows`.
  std::vector<std::string> failures;
};

// Reads a table: one guest to a line, tab separated, as target, mem and cpus
// (numbers), image, modules, scripts ("-" for none) and ram_disks ("-" for
// none). An error for a line of another shape, or with no image or modules.
absl::StatusOr<std::vector<Guest>> ParseGuests(std::string_view table);

// Reads the size of each archive, given as lines of its name, its unpacked
// bytes, its packed bytes and its file pages, separated by tabs.
absl::StatusOr<std::map<std::string, ArchiveSize>> ParseSizes(
    std::string_view lines);

Report CheckMargins(const std::vector<Guest> &guests,
                    const std::map<std::string, ArchiveSize> &sizes,
                    absl::Span<const Overhead> overheads, double floor_mb);

// The row as a line of the table in the log.
std::string FormatRow(const Row &row);

}  // namespace dcfs::guest_margin

#endif  // TEST_QEMU_GUEST_MARGIN_H_
