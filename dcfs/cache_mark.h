// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file beside the cache database that says: every open of a file through
// dcfs that the next start must know of has its record in the database. An open
// for reading that the full disk of the cache does not let dcfs record is
// answered all the same, once this file is gone, and gone durably: that takes
// no space (kernel_facts_full_disk_unlink_test). A start that does not find it
// trusts no file's attributes (formal/full_cache.tla; row F3122).
#ifndef DCFS_CACHE_MARK_H_
#define DCFS_CACHE_MARK_H_

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

class CacheMark {
 public:
  // What the mark's name has after the database's.
  static constexpr std::string_view kSuffix = "-recorded";

  // The mark of the database `database`, a file of the directory `dir`.
  CacheMark(FileDescriptor dir, std::string_view database);

  // Looks whether it is there now, durably or not: the start's look, which
  // IsMissing goes by until a change.
  absl::StatusOr<bool> IsThere();

  // Makes it, unless it is there, durably. If that fails it may be there.
  absl::Status Make();

  // Removes it, if it is there, durably. The first call of a run syncs the
  // directory even if the mark is not there: a run that crashed may have
  // removed it in memory alone (formal/known_bugs/full_cache_mark_not_synced).
  absl::Status Remove();

  // Whether this run knows that it is gone, durably.
  bool IsGone() const { return is_gone_; }

  // Whether it is not known to be there: the start did not find it, or this run
  // took it away, or tried to, and has not made it since.
  bool IsMissing() const { return is_missing_; }

 private:
  FileDescriptor dir_;
  std::string name_;
  bool is_gone_ = false;
  bool is_missing_ = false;
};

}  // namespace dcfs

#endif  // DCFS_CACHE_MARK_H_
