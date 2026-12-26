// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_files.h"

#include <cstdint>
#include <utility>

namespace dcfs {

void HiddenFiles::Add(HiddenFile file) {
  uint64_t ino = file.ino;
  if (files_.insert(std::move(file)).second) ++links_[ino];
}

void HiddenFiles::Remove(const HiddenFile &file) {
  if (files_.erase(file) == 0) return;
  auto links = links_.find(file.ino);
  if (--links->second == 0) links_.erase(links);
}

uint64_t HiddenFiles::LinksOf(uint64_t ino) const {
  auto links = links_.find(ino);
  return links == links_.end() ? 0 : links->second;
}

}  // namespace dcfs
