// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cpio_newc.h"

#include <map>
#include <string>
#include <string_view>


namespace dcfs::cpio {

void AddEntry(std::string *, std::string_view, unsigned, std::string_view) {}

void AddTrailer(std::string *) {}

std::string ScriptsArchive(const std::map<std::string, std::string> &) {
  return "";
}

}  // namespace dcfs::cpio
