// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_files.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/cache.h"
#include "dcfs/change_clock.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/silly_renames.h"

namespace dcfs {

absl::StatusOr<HiddenFiles> HiddenFiles::Open(
    Cache &cache, std::string_view boot_id, FileDescriptor mountstats,
    absl::FunctionRef<absl::StatusOr<HiddenNameKey>()> new_key) {
  ASSIGN_OR_RETURN(HiddenNameNotes opened,
                   HiddenNameNotes::Open(cache, new_key));
  ASSIGN_OR_RETURN(SillyRenames renames,
                   SillyRenames::Make(std::move(mountstats)));
  return HiddenFiles(opened, boot_id, std::move(renames));
}

absl::Status HiddenFiles::BeginRun() {
  ASSIGN_OR_RETURN(before_, notes_.BeginRun(boot_id_));
  ASSIGN_OR_RETURN(std::vector<LateObject> late, notes_.Late());
  for (LateObject &object : late) {
    FileHandle handle = object.object;
    late_.insert_or_assign(std::move(handle), std::move(object));
  }
  return absl::OkStatus();
}

absl::Status HiddenFiles::AddLate(sqlite3::Connection &db,
                                  std::span<const LateObject> objects) {
  RETURN_IF_ERROR(HiddenNameNotes::NoteLate(db, objects, boot_id_));
  for (const LateObject &object : objects) {
    late_.try_emplace(object.object, object).first->second.changed |=
        object.changed;
  }
  return absl::OkStatus();
}

void HiddenFiles::NoteHandle(const AnswerMark &mark, int64_t id,
                             const FileHandle &handle) {
  auto late = late_.find(handle);
  if (late == late_.end()) return;
  mark.ExpectNames(id);
  late_ids_[id] = late->second.changed;
}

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
  Add(file.ino, {.directory = directory, .name = name});
  files_[file.ino].id = id;
  inos_[id] = file.ino;
  return name;
}

bool HiddenFiles::Insert(uint64_t ino, NameInDirectory name) {
  int64_t directory = name.directory;
  if (!files_[ino].names.insert(std::move(name)).second) return false;
  ++directories_[directory];
  return true;
}

void HiddenFiles::Add(uint64_t ino, NameInDirectory name) {
  Insert(ino, std::move(name));
}

void HiddenFiles::Remove(uint64_t ino, const NameInDirectory &name) {
  EndDoubt(ino, name);
  prior_.erase({.ino = ino, .name = name});
  EndWait({.ino = ino, .name = name});
  auto file = files_.find(ino);
  if (file == files_.end() || file->second.names.erase(name) == 0) return;
  auto directory = directories_.find(name.directory);
  if (--directory->second == 0) directories_.erase(directory);
  if (!file->second.names.empty()) return;
  if (file->second.id.has_value()) inos_.erase(*file->second.id);
  files_.erase(file);
}

void HiddenFiles::Move(uint64_t ino, const NameInDirectory &from,
                       const NameInDirectory &to) {
  if (prior_.contains({.ino = ino, .name = from})) {
    prior_.insert({.ino = ino, .name = to});
  }
  if (IsWaiting({.ino = ino, .name = from})) Wait(ino, to);
  Remove(ino, from);
}

bool HiddenFiles::Found(uint64_t ino, const NameInDirectory &name) {
  if (!Insert(ino, name)) return false;
  Wait(ino, name);
  return true;
}

absl::btree_set<int64_t> HiddenFiles::Marked() const {
  absl::btree_set<int64_t> marked;
  for (const auto &[directory, names] : directories_) marked.insert(directory);
  for (const auto &[ino, file] : files_) {
    if (file.id.has_value()) marked.insert(*file.id);
  }
  for (const auto &[directory, suspected] : suspects_) {
    marked.insert(directory);
    marked.insert(suspected.files.begin(), suspected.files.end());
  }
  for (const auto &[id, changed] : late_ids_) marked.insert(id);
  return marked;
}

bool HiddenFiles::IsMarked(int64_t id) const {
  return directories_.contains(id) || inos_.contains(id) || IsSuspect(id);
}

void HiddenFiles::Suspect(const AnswerMark &mark, int64_t directory,
                          std::span<const int64_t> files) {
  mark.ExpectNames(directory);
  for (int64_t file : files) mark.ExpectNames(file);
  suspects_[directory].files.insert(files.begin(), files.end());
}

std::vector<std::string> HiddenFiles::ClientsNamesIn(int64_t directory) const {
  auto suspected = suspects_.find(directory);
  if (suspected == suspects_.end()) return {};
  return {suspected->second.names.begin(), suspected->second.names.end()};
}

AnswerMark HiddenFiles::MarkSuspected(ChangeClock &answers,
                                      int64_t directory) const {
  std::vector<int64_t> ids = {directory};
  auto suspected = suspects_.find(directory);
  if (suspected != suspects_.end()) {
    const absl::btree_set<int64_t> &files = suspected->second.files;
    ids.insert(ids.end(), files.begin(), files.end());
  }
  return {answers, ids};
}

std::vector<int64_t> HiddenFiles::EndSuspicion(const AnswerMark &mark,
                                               int64_t directory) {
  auto suspected = suspects_.find(directory);
  if (suspected == suspects_.end()) return {};
  mark.ExpectNames(directory);
  for (int64_t file : suspected->second.files) mark.ExpectNames(file);
  std::vector<int64_t> files(suspected->second.files.begin(),
                             suspected->second.files.end());
  suspects_.erase(suspected);
  return files;
}

bool HiddenFiles::IsSuspect(int64_t id) const {
  return IsLate(id) || absl::c_any_of(suspects_, [id](const auto &suspect) {
           return suspect.first == id || suspect.second.files.contains(id);
         });
}

std::vector<NameInDirectory> HiddenFiles::NamesOf(uint64_t ino) const {
  auto file = files_.find(ino);
  if (file == files_.end()) return {};
  return {file->second.names.begin(), file->second.names.end()};
}

uint64_t HiddenFiles::LinksOf(uint64_t ino) const {
  auto file = files_.find(ino);
  return file == files_.end() ? 0 : file->second.names.size();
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

absl::btree_set<HiddenFiles::HiddenName> HiddenFiles::EndPrior() {
  absl::btree_set<HiddenName> ended = std::exchange(prior_, {});
  absl::erase_if(ended, [&](const HiddenName &prior) {
    return absl::c_any_of(NamesOf(prior.ino), [&](const NameInDirectory &name) {
      HiddenName hidden = {.ino = prior.ino, .name = name};
      return !ended.contains(hidden) && !IsWaiting(hidden);
    });
  });
  return ended;
}

bool HiddenFiles::IsPrior(const HiddenName &hidden) const {
  return prior_.contains(hidden);
}

bool HiddenFiles::IsWaiting(const HiddenName &hidden) const {
  auto waiting = waiting_.find(hidden.name.directory);
  return waiting != waiting_.end() && waiting->second.contains(hidden);
}

std::vector<HiddenFiles::HiddenName> HiddenFiles::WaitingIn(
    int64_t directory) const {
  auto names = waiting_.find(directory);
  if (names == waiting_.end()) return {};
  return {names->second.begin(), names->second.end()};
}

std::vector<HiddenFiles::HiddenName> HiddenFiles::Names() const {
  std::vector<HiddenName> all;
  for (const auto &[ino, file] : files_) {
    for (const NameInDirectory &name : file.names) {
      all.push_back({.ino = ino, .name = name});
    }
  }
  return all;
}

std::vector<int64_t> HiddenFiles::DirectoriesWithTimes() const {
  absl::btree_set<int64_t> directories;
  for (const auto &[ino, time] : times_) directories.insert(time.directory);
  return {directories.begin(), directories.end()};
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
    if (!IsPrior({.ino = ino->second, .name = name})) Wait(ino->second, name);
  }
}

}  // namespace dcfs
