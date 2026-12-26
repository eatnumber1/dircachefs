// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_files.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/time/time.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sqlite.h"

namespace dcfs {

absl::Status HiddenFiles::Note(const FileHandle &directory,
                               sqlite3::Durability durability) {
  return notes_.Note(
      {.directory = directory, .boot_id = boot_id_, .connection = connection_},
      durability);
}

absl::Status HiddenFiles::ForgetDirectories() {
  ASSIGN_OR_RETURN(std::vector<NotedDirectory> noted, notes_.Directories());
  for (const NotedDirectory &note : noted) {
    RETURN_IF_ERROR(notes_.Forget(note.directory));
  }
  return absl::OkStatus();
}

absl::Status HiddenFiles::Take(Unreturned taken, const FileHandle &directory) {
  RETURN_IF_ERROR(notes_.Take({.directory = directory,
                               .name = taken.name.name,
                               .hidden_name = taken.hidden_name}));
  unreturned_ = std::move(taken);
  return absl::OkStatus();
}

absl::Status HiddenFiles::GiveBack() {
  RETURN_IF_ERROR(notes_.GiveBack());
  unreturned_.reset();
  return absl::OkStatus();
}

std::string HiddenFiles::Make(const HiddenNameFile &file, int64_t id,
                              int64_t directory, uint64_t random) {
  std::string name = MakeHiddenName(key(), file, random);
  inos_[id] = file.ino;
  Add(file.ino, {.directory = directory, .name = name});
  return name;
}

void HiddenFiles::Add(uint64_t ino, NameInDirectory name) {
  files_[ino].insert(std::move(name));
}

void HiddenFiles::Remove(uint64_t ino, const NameInDirectory &name) {
  EndDoubt(ino, name);
  prior_.erase({.ino = ino, .name = name});
  EndWait({.ino = ino, .name = name});
  auto names = files_.find(ino);
  if (names == files_.end()) return;
  names->second.erase(name);
  if (names->second.empty()) files_.erase(names);
}

void HiddenFiles::Move(uint64_t ino, const NameInDirectory &from,
                       const NameInDirectory &to) {
  if (prior_.contains({.ino = ino, .name = from})) {
    prior_.insert({.ino = ino, .name = to});
  }
  Remove(ino, from);
}

void HiddenFiles::Found(uint64_t ino, const NameInDirectory &name) {
  if (files_[ino].insert(name).second) Wait(ino, name);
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

void HiddenFiles::Doubt(uint64_t ino, NameInDirectory name) {
  doubted_[ino].insert(std::move(name));
}

void HiddenFiles::EndDoubt(uint64_t ino, const NameInDirectory &name) {
  auto names = doubted_.find(ino);
  if (names == doubted_.end()) return;
  names->second.erase(name);
  if (names->second.empty()) doubted_.erase(names);
}

std::vector<NameInDirectory> HiddenFiles::DoubtedOf(uint64_t ino) const {
  auto names = doubted_.find(ino);
  if (names == doubted_.end()) return {};
  return {names->second.begin(), names->second.end()};
}

void HiddenFiles::Wait(uint64_t ino, const NameInDirectory &name) {
  waiting_[name.directory].insert({.ino = ino, .name = name});
}

void HiddenFiles::EndWait(const HiddenName &hidden) {
  auto waiting = waiting_.find(hidden.name.directory);
  if (waiting == waiting_.end()) return;
  waiting->second.erase(hidden);
  if (waiting->second.empty()) waiting_.erase(waiting);
}

void HiddenFiles::KeepPrior(const HiddenName &hidden) {
  EndWait(hidden);
  prior_.insert(hidden);
}

std::vector<HiddenFiles::HiddenName> HiddenFiles::WaitingIn(
    int64_t directory) const {
  auto names = waiting_.find(directory);
  if (names == waiting_.end()) return {};
  return {names->second.begin(), names->second.end()};
}

std::vector<HiddenFiles::HiddenName> HiddenFiles::Names() const {
  std::vector<HiddenName> all;
  for (const auto &[ino, names] : files_) {
    for (const NameInDirectory &name : names) {
      all.push_back({.ino = ino, .name = name});
    }
  }
  return all;
}

std::vector<int64_t> HiddenFiles::DirectoriesWithTimes() const {
  std::vector<int64_t> directories;
  directories.reserve(times_.size());
  for (const auto &[ino, time] : times_) directories.push_back(time.directory);
  absl::c_sort(directories);
  return directories;
}

void HiddenFiles::KeepTime(uint64_t ino, int64_t directory,
                           absl::Time modified) {
  times_.try_emplace(ino, Time{.directory = directory, .modified = modified});
}

std::optional<absl::Time> HiddenFiles::KeptTime(uint64_t ino) const {
  auto time = times_.find(ino);
  if (time == times_.end()) return std::nullopt;
  return time->second.modified;
}

void HiddenFiles::DropTime(int64_t directory) {
  absl::erase_if(times_, [directory](const auto &time) {
    return time.second.directory == directory;
  });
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

void HiddenFiles::Forgotten(int64_t id) {
  opens_.erase(id);
  auto ino = inos_.find(id);
  if (ino == inos_.end()) return;
  for (const NameInDirectory &name : NamesOf(ino->second)) {
    Wait(ino->second, name);
  }
  inos_.erase(ino);
}

}  // namespace dcfs
