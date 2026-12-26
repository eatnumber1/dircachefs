// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// gzip_unpacked_size ARCHIVE OUTPUT: writes to OUTPUT one line for ARCHIVE, a
// file of gzip members holding newc cpio archives: its size unpacked, its
// size packed (the bytes the kernel is handed) and the pages the kernel's
// unpacking takes of the root file system, in decimal (BUILD.bazel,
// guest_margin_test).
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "test/qemu/gzip_unpacked_size.h"
#include "test/qemu/tmpfs_pages.h"

namespace {

// The command line: the program, the archive and the output.
constexpr size_t kArgumentCount = 3;

int Fail(std::string_view archive, const absl::Status &status) {
  absl::FPrintF(stderr, "gzip_unpacked_size: %s: %s\n", archive,
                status.ToString());
  return 1;
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != kArgumentCount) {
    absl::FPrintF(stderr, "usage: gzip_unpacked_size ARCHIVE OUTPUT\n");
    return 2;
  }
  std::ifstream in(args[1], std::ios::binary);
  bool opened = in.is_open();
  std::string archive((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  if (!opened || in.bad()) {
    absl::FPrintF(stderr, "gzip_unpacked_size: cannot read %s\n", args[1]);
    return 1;
  }
  absl::StatusOr<std::string> unpacked = dcfs::MarginGunzip(archive);
  if (!unpacked.ok()) return Fail(args[1], unpacked.status());
  absl::StatusOr<uint64_t> pages = dcfs::TmpfsPages(*unpacked);
  if (!pages.ok()) return Fail(args[1], pages.status());
  std::ofstream out(args[2]);
  out << unpacked->size() << " " << archive.size() << " " << *pages << "\n";
  out.close();
  if (!out) {
    absl::FPrintF(stderr, "gzip_unpacked_size: cannot write %s\n", args[2]);
    return 1;
  }
  return 0;
}
