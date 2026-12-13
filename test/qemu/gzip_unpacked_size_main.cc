// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// gzip_unpacked_size ARCHIVE OUTPUT: writes to OUTPUT one line for ARCHIVE, a
// file of gzip members holding newc cpio archives: its size unpacked, its
// size packed (the bytes the kernel is handed) and the pages the kernel's
// unpacking takes of the root file system, in decimal (BUILD.bazel,
// guest_margin_test).
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "absl/status/statusor.h"
#include "test/qemu/gzip_unpacked_size.h"
#include "test/qemu/tmpfs_pages.h"

namespace {

int Fail(const char *archive, const absl::Status &status) {
  std::fprintf(stderr, "gzip_unpacked_size: %s: %s\n", archive,
               status.ToString().c_str());
  return 1;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: gzip_unpacked_size ARCHIVE OUTPUT\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  const bool opened = in.is_open();
  const std::string archive((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
  if (!opened || in.bad()) {
    std::fprintf(stderr, "gzip_unpacked_size: cannot read %s\n", argv[1]);
    return 1;
  }
  const absl::StatusOr<std::string> unpacked =
      dcfs::guest_margin::Gunzip(archive);
  if (!unpacked.ok()) return Fail(argv[1], unpacked.status());
  const absl::StatusOr<uint64_t> pages =
      dcfs::guest_margin::TmpfsPages(*unpacked);
  if (!pages.ok()) return Fail(argv[1], pages.status());
  std::ofstream out(argv[2]);
  out << unpacked->size() << " " << archive.size() << " " << *pages << "\n";
  out.close();
  if (!out) {
    std::fprintf(stderr, "gzip_unpacked_size: cannot write %s\n", argv[2]);
    return 1;
  }
  return 0;
}
