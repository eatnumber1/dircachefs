// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// gzip_unpacked_size ARCHIVE OUTPUT: writes to OUTPUT one line for ARCHIVE, a
// file of gzip members holding newc cpio archives: its size unpacked, its
// size packed (the bytes the kernel is handed) and the pages the kernel's
// unpacking takes of the root file system, in decimal (BUILD.bazel,
// guest_margin_test).
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "test/qemu/gzip_unpacked_size.h"
#include "test/qemu/tmpfs_pages.h"

namespace {

// The command line: the program, the archive and the output.
constexpr int kArgumentCount = 3;

int Fail(std::string_view archive, const absl::Status &status) {
  absl::FPrintF(stderr, "gzip_unpacked_size: %s: %s\n", archive,
                status.ToString());
  return 1;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != kArgumentCount) {
    absl::FPrintF(stderr, "usage: gzip_unpacked_size ARCHIVE OUTPUT\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  bool opened = in.is_open();
  std::string archive((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  if (!opened || in.bad()) {
    absl::FPrintF(stderr, "gzip_unpacked_size: cannot read %s\n", argv[1]);
    return 1;
  }
  absl::StatusOr<std::string> unpacked = dcfs::guest_margin::Gunzip(archive);
  if (!unpacked.ok()) return Fail(argv[1], unpacked.status());
  absl::StatusOr<uint64_t> pages = dcfs::guest_margin::TmpfsPages(*unpacked);
  if (!pages.ok()) return Fail(argv[1], pages.status());
  std::ofstream out(argv[2]);
  out << unpacked->size() << " " << archive.size() << " " << *pages << "\n";
  out.close();
  if (!out) {
    absl::FPrintF(stderr, "gzip_unpacked_size: cannot write %s\n", argv[2]);
    return 1;
  }
  return 0;
}
