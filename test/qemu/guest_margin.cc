// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest_margin.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "test/qemu/tmpfs_pages.h"

namespace dcfs::guest_margin {
namespace {

constexpr double kBytesPerMb = 1e6;
constexpr uint64_t kPagesPerMib = 256;

std::string Archive(std::string_view field) {
  return field == "-" ? "" : std::string(field);
}

// The size of `archive` into `*size`; false, with the reason added to
// `failures`, when it has none. An empty name is an archive the guest does
// not have, of no size.
bool SizeOf(const std::string &target, std::string_view what,
            const std::string &archive,
            const std::map<std::string, ArchiveSize> &sizes, ArchiveSize *size,
            std::vector<std::string> *failures) {
  if (archive.empty()) return true;
  const auto found = sizes.find(archive);
  if (found == sizes.end()) {
    failures->push_back(absl::StrCat(
        target, ": no unpacked size for its ", what, " archive ", archive,
        ", so its margin is unknown (BUILD.bazel, guest_margin_test)"));
    return false;
  }
  *size = found->second;
  return true;
}

}  // namespace

absl::StatusOr<std::vector<Guest>> ParseGuests(std::string_view table) {
  std::vector<Guest> guests;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    if (line.empty()) continue;
    const std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    if (fields.size() != 7) {
      return absl::InvalidArgumentError(absl::StrCat(
          "a guest line has ", fields.size(), " fields, not 7: ", line));
    }
    Guest guest;
    guest.target = std::string(fields[0]);
    if (!absl::SimpleAtoi(fields[1], &guest.mem_mib) || guest.mem_mib <= 0) {
      return absl::InvalidArgumentError(
          absl::StrCat(fields[0], ": mem is not a number: ", fields[1]));
    }
    if (!absl::SimpleAtoi(fields[2], &guest.cpus) || guest.cpus <= 0) {
      return absl::InvalidArgumentError(
          absl::StrCat(fields[0], ": cpus is not a number: ", fields[2]));
    }
    guest.image = Archive(fields[3]);
    guest.modules = Archive(fields[4]);
    guest.scripts = Archive(fields[5]);
    guest.ram_disks = Archive(fields[6]);
    if (guest.image.empty() || guest.modules.empty()) {
      return absl::InvalidArgumentError(
          absl::StrCat(fields[0], ": every guest has an image and modules"));
    }
    guests.push_back(std::move(guest));
  }
  return guests;
}

absl::StatusOr<std::map<std::string, ArchiveSize>> ParseSizes(
    std::string_view lines) {
  std::map<std::string, ArchiveSize> sizes;
  for (std::string_view line : absl::StrSplit(lines, '\n')) {
    if (line.empty()) continue;
    const std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    ArchiveSize size;
    if (fields.size() != 4 ||
        !absl::SimpleAtoi(fields[1], &size.unpacked_bytes) ||
        !absl::SimpleAtoi(fields[2], &size.packed_bytes) ||
        !absl::SimpleAtoi(fields[3], &size.file_pages)) {
      return absl::InvalidArgumentError(
          absl::StrCat("not a name and three sizes: ", line));
    }
    sizes[std::string(fields[0])] = size;
  }
  return sizes;
}

Report CheckMargins(const std::vector<Guest> &guests,
                    const std::map<std::string, ArchiveSize> &sizes,
                    absl::Span<const Overhead> overheads, double floor_mb) {
  Report report;
  for (const Guest &guest : guests) {
    Row row;
    row.target = guest.target;
    row.mem_mib = guest.mem_mib;
    row.cpus = guest.cpus;
    ArchiveSize image, modules, scripts, ram_disks;
    bool known = SizeOf(guest.target, "image", guest.image, sizes, &image,
                        &report.failures);
    known &= SizeOf(guest.target, "modules", guest.modules, sizes, &modules,
                    &report.failures);
    known &= SizeOf(guest.target, "scripts", guest.scripts, sizes, &scripts,
                    &report.failures);
    known &= SizeOf(guest.target, "ram-disks", guest.ram_disks, sizes,
                    &ram_disks, &report.failures);
    if (!known) continue;
    row.image_bytes = image.unpacked_bytes;
    row.modules_bytes = modules.unpacked_bytes;
    row.scripts_bytes = scripts.unpacked_bytes;
    row.ram_disks_bytes = ram_disks.unpacked_bytes;
    row.packed_bytes = image.packed_bytes + modules.packed_bytes +
                       scripts.packed_bytes + ram_disks.packed_bytes;
    row.file_pages = image.file_pages + modules.file_pages +
                     scripts.file_pages + ram_disks.file_pages;
    const uint64_t mem_pages = guest.mem_mib * kPagesPerMib;
    const uint64_t packed_pages =
        (row.packed_bytes + kPageBytes - 1) / kPageBytes;
    const Overhead *overhead = nullptr;
    for (const Overhead &measured : overheads) {
      if (measured.mem_mib == guest.mem_mib && measured.cpus == guest.cpus) {
        overhead = &measured;
      }
    }
    if (overhead == nullptr) {
      report.failures.push_back(absl::StrCat(
          guest.target, ": no kernel overhead was measured for mem ",
          guest.mem_mib, " MiB with ", guest.cpus,
          " CPUs: boot a guest like this with ignore_loglevel, read the "
          "Memory: line and add the pages to kOverheads (guest_margin.h)"));
      continue;
    }
    const uint64_t reserved_pages = overhead->pages + packed_pages;
    const uint64_t totalram_pages =
        mem_pages > reserved_pages ? mem_pages - reserved_pages : 0;
    row.limit_pages = totalram_pages / 2;
    row.margin_mb = (static_cast<double>(row.limit_pages) -
                     static_cast<double>(row.file_pages)) *
                    kPageBytes / kBytesPerMb;
    report.rows.push_back(row);
  }
  std::stable_sort(
      report.rows.begin(), report.rows.end(),
      [](const Row &a, const Row &b) { return a.margin_mb < b.margin_mb; });
  for (const Row &row : report.rows) {
    if (row.margin_mb >= floor_mb) continue;
    report.failures.push_back(absl::StrFormat(
        "%s: its margin is %.1f MB, below the floor of %.1f MB: at mem %d "
        "MiB the root tmpfs holds %.1f MB (half of what is left of the "
        "memory after the kernel's own and the %.1f MB packed initramfs) and "
        "this guest unpacks files of %.1f MB (cpio %.1f MB: image %.1f, "
        "modules %.1f, scripts %.1f, ram-disks %.1f). Raise the test's mem= "
        "or shrink the image",
        row.target, row.margin_mb, floor_mb, row.mem_mib,
        row.limit_pages * kPageBytes / kBytesPerMb,
        row.packed_bytes / kBytesPerMb,
        row.file_pages * kPageBytes / kBytesPerMb,
        (row.image_bytes + row.modules_bytes + row.scripts_bytes +
         row.ram_disks_bytes) /
            kBytesPerMb,
        row.image_bytes / kBytesPerMb, row.modules_bytes / kBytesPerMb,
        row.scripts_bytes / kBytesPerMb, row.ram_disks_bytes / kBytesPerMb));
  }
  return report;
}

std::string FormatRow(const Row &row) {
  return absl::StrFormat(
      "%7.1f MB margin  mem %4d  files %6.1f of %6.1f  packed %5.1f  "
      "image %6.1f  modules %5.1f  scripts %5.2f  ram-disks %5.1f  %s",
      row.margin_mb, row.mem_mib, row.file_pages * kPageBytes / kBytesPerMb,
      row.limit_pages * kPageBytes / kBytesPerMb,
      row.packed_bytes / kBytesPerMb, row.image_bytes / kBytesPerMb,
      row.modules_bytes / kBytesPerMb, row.scripts_bytes / kBytesPerMb,
      row.ram_disks_bytes / kBytesPerMb, row.target);
}

}  // namespace dcfs::guest_margin
