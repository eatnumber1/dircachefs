// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/open_files.h"

#include <cstdint>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/ret_check.h"
#include "dcfs/held.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sorted_keys.h"

namespace dcfs {

Held<BackingFile> OpenFiles::FileOf(InodeId id) {
  auto it = files_.find(id);
  return it == files_.end() ? Held<BackingFile>() : it->second;
}

Held<const BackingFile> OpenFiles::FileOf(InodeId id) const {
  auto it = files_.find(id);
  return it == files_.end() ? Held<BackingFile>() : it->second;
}

Held<BackingFile> OpenFiles::Add(InodeId id, BackingFile file) {
  return files_.emplace(id, Held<BackingFile>(std::move(file))).first->second;
}

void OpenFiles::Erase(InodeId id) { files_.erase(id); }

std::vector<InodeId> OpenFiles::Ids() const { return SortedKeys(files_); }

uint64_t OpenFiles::Open(OpenFile open) {
  uint64_t handle = NewHandle();
  opens_.emplace(handle, std::move(open));
  return handle;
}

absl::StatusOr<OpenFiles::Found> OpenFiles::Find(uint64_t handle) {
  auto open = opens_.find(handle);
  RET_CHECK(open != opens_.end()) << "unknown handle " << handle;
  const OpenFile &is = open->second;
  auto file = files_.find(is.ino);
  RET_CHECK(file != files_.end())
      << "inode " << is.ino << " with no BackingFile";
  return Found{.handle = handle,
               .open = {.ino = is.ino,
                        .writable = is.writable,
                        .sync_flags = is.sync_flags},
               .file = file->second};
}

HeldFd OpenFiles::OwnFdOf(uint64_t handle, int flags) const {
  auto open = opens_.find(handle);
  if (open == opens_.end() || open->second.own_fd_flags != flags) return {};
  return open->second.own_fd;
}

void OpenFiles::KeepOwnFd(uint64_t handle, int flags, HeldFd fd) {
  auto open = opens_.find(handle);
  if (open == opens_.end()) return;
  open->second.own_fd = std::move(fd);
  open->second.own_fd_flags = flags;
}

uint64_t *absl_nullable OpenFiles::WriteErrorsSeenOf(uint64_t handle) {
  auto open = opens_.find(handle);
  return open == opens_.end() ? nullptr : &open->second.write_errors_seen;
}

absl::Status OpenFiles::Close(uint64_t handle) {
  ASSIGN_OR_RETURN(Found found, Find(handle));
  InodeId ino = found.open.ino;
  bool writable = found.open.writable;
  BackingFile &file = *found.file;
  opens_.erase(handle);
  RET_CHECK_GT(file.refs, 0) << "refs underflow for inode " << ino;
  RET_CHECK(!writable || file.writable_refs > 0)
      << "writable_refs underflow for inode " << ino;
  --file.refs;
  ++file.changes;
  file.was_closed = true;
  // No writer of this run is left to write through it (review L-a); a
  // readers' shared fd stays.
  if (writable && --file.writable_refs == 0) file.DropWriterState();
  return absl::OkStatus();
}

void OpenFiles::ForEachOpen(
    absl::FunctionRef<void(const OpenFile &)> each) const {
  for (uint64_t handle : SortedKeys(opens_)) each(opens_.at(handle));
}

uint64_t OpenFiles::Open(OpenDirectory open) {
  uint64_t handle = NewHandle();
  directories_.emplace(handle, std::move(open));
  return handle;
}

OpenDirectory *absl_nullable OpenFiles::DirectoryOf(uint64_t handle) {
  auto it = directories_.find(handle);
  return it == directories_.end() ? nullptr : &it->second;
}

void OpenFiles::CloseDirectory(uint64_t handle) { directories_.erase(handle); }

bool OpenFiles::IsDirectoryOpen(InodeId id) const {
  return absl::c_any_of(
      directories_, [id](const auto &open) { return open.second.ino == id; });
}

void OpenFiles::EndPassthrough() {
  for (InodeId id : Ids()) {
    BackingFile &file = *files_.at(id);
    if (!file.backing_id.has_value()) continue;
    file.backing_id.reset();
    file.passthrough_ended = true;
  }
}

void OpenFiles::DropOpensOfNoFile() {
  for (uint64_t handle : SortedKeys(opens_)) {
    if (!files_.contains(opens_.at(handle).ino)) opens_.erase(handle);
  }
}

void OpenFiles::Clear() {
  EraseInOrder(opens_);
  EraseInOrder(files_);
}

}  // namespace dcfs
