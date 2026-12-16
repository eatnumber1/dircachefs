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
// test. The kernel is our own build of one release (third_party/linux,
// test/env/kernel.bzl: 6.18.68), every driver built in.
inline constexpr std::string_view kMeasuredSeries = "6.18";

// Measured on the remote executors (TCG) on our 6.18.68 kernel, 2026-12-15
// (the boots' own lines are in guest_margin_boots.txt, and
// guest_margin_boots_test derives this table from them):
// each guest booted with ignore_loglevel and the pages are the "Memory:" line's
// "reserved" K less "Freeing initrd memory: 27436K", over 4, plus the 98
// pages (392 KiB) that the line's total is short of the memory (the same at
// every size). 1 and 2 CPUs differ by 36 pages (144 KiB) at 256, 320 and 1024
// MiB, and 3 CPUs at 384 read the same as 2 at 320; a section of memmap steps
// at 288, 448, 576 and 704 MiB.
inline constexpr Overhead kOverheads[] = {
    {256, 1, 5260},  {256, 2, 5296},  {288, 1, 5772}, {320, 1, 5868},
    {320, 2, 5904},  {384, 1, 5868},  {384, 3, 5904}, {448, 1, 6380},
    {512, 1, 6380},  {576, 1, 7084},  {704, 1, 7596}, {896, 2, 8144},
    {1024, 1, 8620}, {1024, 2, 8656},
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
