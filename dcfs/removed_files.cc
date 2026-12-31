// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/removed_files.h"

#include <optional>
#include <utility>
#include <vector>

#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sorted_keys.h"

namespace dcfs {

RemovedFiles::RemovedFiles(Context &ctx) : ctx_(ctx) {
  ctx_.removed = &identities_;
}

RemovedFiles::~RemovedFiles() {
  if (ctx_.removed == &identities_) ctx_.removed = nullptr;
}

void RemovedFiles::Keep(const AnswerMark &mark, InodeId id,
                        RemovedFile removed) {
  Erase(mark, id);
  identities_.Add(removed.row.backing_ino,
                  {.id = id, .fuse_gen = removed.row.fuse_gen});
  table_.emplace(id, std::move(removed));
}

void RemovedFiles::Erase(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  Drop(id);
}

void RemovedFiles::Drop(InodeId id) {
  auto it = table_.find(id);
  if (it == table_.end()) return;
  const CachedAttr &row = it->second.row;
  // Another record kept later may hold the same object (two nodeids for
  // it, which only a change behind dcfs's back, unsupported, can make):
  // its holder stays.
  if (std::optional<RemovedIdentities::Holder> holder =
          identities_.Holding(row.backing_ino);
      holder.has_value() && holder->id == id) {
    identities_.Remove(row.backing_ino);
  }
  table_.erase(it);
}

std::vector<InodeId> RemovedFiles::Ids() const { return SortedKeys(table_); }

void RemovedFiles::EraseInOrder() {
  for (InodeId id : Ids()) Drop(id);
}

}  // namespace dcfs
