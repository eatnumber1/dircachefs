// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/alpine/busybox_check.h"

#include <elf.h>

#include <cstddef>
#include <cstring>
#include <fstream>
#include <ios>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"

namespace dcfs::busybox {

const std::vector<std::string> &RequiredApplets() {
  static const std::vector<std::string> kApplets = absl::StrSplit(
      "[ ash awk basename cat chgrp chmod chown chroot cmp cp cpio cut date dd "
      "diff dirname dmesg echo fallocate false find free grep head id insmod "
      "ip "
      "kill ln ls md5sum mdev mkdir mkfifo mknod more mount mountpoint mv "
      "printf pwd readlink reboot rm rmdir sed sh sleep sort stat sync tail "
      "test timeout touch tr true truncate umount uname uniq wc which "
      "blockdev df env losetup od",
      ' ');
  return kApplets;
}

std::vector<std::string> MissingApplets(std::string_view list) {
  std::set<std::string_view> actual = absl::StrSplit(list, '\n');
  std::vector<std::string> missing;
  for (const std::string &applet : RequiredApplets()) {
    if (!actual.contains(applet)) missing.push_back(applet);
  }
  return missing;
}

std::string MissingAppletsMessage(std::string_view list) {
  std::vector<std::string> missing = MissingApplets(list);
  if (missing.empty()) return "";
  return "busybox --list is missing required applets: " +
         absl::StrJoin(missing, " ");
}

absl::StatusOr<bool> IsStaticallyLinked(std::string_view path) {
  std::ifstream in{std::string(path), std::ios::binary};
  if (!in) return absl::NotFoundError(absl::StrCat("cannot read ", path));
  std::string contents{std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>()};
  Elf64_Ehdr header;
  if (contents.size() < sizeof(header)) {
    return absl::InvalidArgumentError("not an ELF file: too short");
  }
  std::memcpy(&header, contents.data(), sizeof(header));
  if (std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
      header.e_ident[EI_CLASS] != ELFCLASS64) {
    return absl::InvalidArgumentError("not a 64-bit ELF file");
  }
  for (size_t i = 0; i < header.e_phnum; ++i) {
    Elf64_Phdr program;
    size_t at = header.e_phoff + (i * header.e_phentsize);
    if (contents.size() < at + sizeof(program)) {
      return absl::InvalidArgumentError("program headers past the file's end");
    }
    std::memcpy(&program, contents.data() + at, sizeof(program));
    if (program.p_type == PT_INTERP) return false;
  }
  return true;
}

}  // namespace dcfs::busybox
