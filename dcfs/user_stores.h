// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_USER_STORES_H_
#define DCFS_USER_STORES_H_

#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "bedrock/credentials.h"

namespace dcfs {

// Whether users have stored in a file of an NFS server since dcfs last looked.
// The server takes setuid and setgid at a write of anybody's but root's, and
// each that the kernel makes through passthrough is root's: so dcfs takes them.
//
// A store shows by the size or the mtime alone, as a chmod, whose bits have to
// stay, moves the ctime. (One that leaves the size in the clock tick of the
// mtime that was last seen is missed.)
//
// Not thread-safe.
class UserStores {
 public:
  // Takes setuid and setgid as a write by one with these groups, and with no
  // capability, would.
  using Remove = absl::FunctionRef<absl::Status(const Credentials &)>;

  // `opener`, who is not root, is about to have the file open for writing.
  // `now` was read before that.
  UserStores(const Credentials &opener, const struct statx &now)
      : seen_(Content::Of(now)), groups_(GroupsOf(opener)) {}

  // Another user is about to. What was stored before stays owed.
  void AlsoOpenedBy(const Credentials &opener) {
    std::vector<gid_t> theirs = GroupsOf(opener);
    for (gid_t &group : groups_) {
      if (!absl::c_linear_search(theirs, group)) group = kNoGroup;
    }
  }

  // Runs `remove` if the file, which is as `now`, was stored in since the last
  // look. If it fails, the next look runs it again. A store after `now` was
  // read is the next look's.
  absl::Status Look(const struct statx &now, Remove remove) {
    Content content = Content::Of(now);
    if (content == seen_) return absl::OkStatus();
    absl::Status removed = remove(Credentials{.uid = static_cast<uid_t>(-1),
                                              .gid = kNoGroup,
                                              .groups = groups_,
                                              .capabilities = {}});
    if (!removed.ok()) return removed;
    seen_ = content;
    return absl::OkStatus();
  }

  // dcfs set the mode, or the size or the times, for a program, after a Look.
  // `now` is, for a mode, what that Look was given: a removal that failed then
  // is owed no more, and a store since is. For a size or a time it was read
  // after the set.
  void SetByDcfs(const struct statx &now) { seen_ = Content::Of(now); }

  // Whether to ask the kernel if anyone may still store in the file, which is
  // as `now`: then root's next store would take bits that the server leaves.
  // The question keeps programs from opening the file for writing while it
  // lasts, so it is for a file that has such bits and that nobody has open for
  // writing (`open_for_writing`), as a mapping may live on.
  static bool ShouldAskForWriters(const struct statx &now,
                                  bool open_for_writing) {
    return !open_for_writing && (now.stx_mode & (S_ISUID | S_ISGID)) != 0;
  }

  // Whether this is over, the answer being that nobody may. `now` was read
  // after the answer: who stored last may have gone just before it.
  bool IsOver(const struct statx &now) const {
    return Content::Of(now) == seen_;
  }

 private:
  // No file's.
  static constexpr gid_t kNoGroup = static_cast<gid_t>(-1);

  struct Content {
    uint64_t size;
    int64_t mtime_sec;
    uint32_t mtime_nsec;

    static Content Of(const struct statx &stx) {
      return {.size = stx.stx_size,
              .mtime_sec = stx.stx_mtime.tv_sec,
              .mtime_nsec = stx.stx_mtime.tv_nsec};
    }
    friend bool operator==(const Content &, const Content &) = default;
  };

  // None of one whose groups may be another's.
  static std::vector<gid_t> GroupsOf(const Credentials &who) {
    if (who.groups_unknown) return {};
    std::vector<gid_t> groups = who.groups;
    groups.push_back(who.gid);
    return groups;
  }

  Content seen_;
  // Those that each opener is in, and kNoGroup: setgid stays on a file that its
  // group may not execute only for a writer in the group
  // (fs/attr.c:setattr_should_drop_sgid, Linux v6.18).
  // Pinned: SetidFactsTest.ARootChownOfNothingClearsSetuidAndSetgidByTheGroupRule
  std::vector<gid_t> groups_;
};

}  // namespace dcfs

#endif  // DCFS_USER_STORES_H_
