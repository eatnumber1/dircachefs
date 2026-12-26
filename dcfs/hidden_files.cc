// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_files.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sqlite.h"

namespace dcfs {

absl::Status HiddenFiles::Note(const FileHandle &directory,
                               sqlite3::Durability durability) {
  return notes_.Note(
      {.directory = directory, .boot_id = boot_id_, .connection = connection_},
      durability);
}

std::string HiddenFiles::Make(const HiddenNameFile &file, int64_t directory,
                              uint64_t random) {
  std::string name = MakeHiddenName(key(), file, random);
  Add(file.ino, {.directory = directory, .name = name});
  return name;
}

void HiddenFiles::Add(uint64_t ino, NameInDirectory name) {
  files_[ino].insert(std::move(name));
}

void HiddenFiles::Remove(uint64_t ino, const NameInDirectory &name) {
  auto names = files_.find(ino);
  if (names == files_.end()) return;
  names->second.erase(name);
  if (names->second.empty()) files_.erase(names);
}

std::vector<NameInDirectory> HiddenFiles::NamesOf(uint64_t ino) const {
  auto names = files_.find(ino);
  if (names == files_.end()) return {};
  return {names->second.begin(), names->second.end()};
}

uint64_t HiddenFiles::LinksOf(uint64_t ino) const {
  auto names = files_.find(ino);
  return names == files_.end() ? 0 : names->second.size();
}

void HiddenFiles::Opened(int64_t id, NameInDirectory name) {
  opens_[id].names.insert(std::move(name));
}

void HiddenFiles::OpenedByAny(int64_t id) { opens_[id].any = true; }

bool HiddenFiles::MayBeOpenBy(int64_t id, const NameInDirectory &name) const {
  auto opens = opens_.find(id);
  return opens != opens_.end() &&
         (opens->second.any || opens->second.names.contains(name));
}

void HiddenFiles::Renamed(int64_t id, const NameInDirectory &from,
                          NameInDirectory to) {
  auto opens = opens_.find(id);
  if (opens == opens_.end() || opens->second.names.erase(from) == 0) return;
  opens->second.names.insert(std::move(to));
}

void HiddenFiles::Forgotten(int64_t id) { opens_.erase(id); }

}  // namespace dcfs
