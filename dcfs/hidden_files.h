// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HIDDEN_FILES_H_
#define DCFS_HIDDEN_FILES_H_
// The removed files that dcfs keeps by hidden names (dcfs/hidden_names.h), as
// far as this run knows them: in memory alone, since a later run finds the
// names by listing (formal/nfs_removal.tla, rule 8: `mine`).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/cache.h"
#include "dcfs/change_clock.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/silly_renames.h"

namespace dcfs {

// A name in a directory, by the directory's nodeid (metadata_cache.h).
struct NameInDirectory {
  int64_t directory = 0;
  std::string name;

  friend bool operator==(const NameInDirectory &,
                         const NameInDirectory &) = default;
  // Not a defaulted <=>: llvm-cov derives negative branch counts for one.
  friend bool operator<(const NameInDirectory &a, const NameInDirectory &b) {
    return std::tie(a.directory, a.name) < std::tie(b.directory, b.name);
  }
};

// An answer from the cache looks at which inodes are suspect or late, and by
// which names of the client's (IsSuspect, IsLate, ClientsNamesIn): what changes
// that takes the AnswerMark of them, and logs an error if it does not name
// them. No answer from a row looks at the rest: the hidden names, doubts and
// kept times correct a statx that was just made, and what a change records of
// that is for the fill guards (CanFill) to refuse.
class HiddenFiles {
 public:
  // Those of a start on `boot_id`: the notes are in `cache`, with the key of
  // `new_key` if they have none (HiddenNameNotes::Open). `mountstats` is
  // OpenMountStats's, of SOURCE.
  static absl::StatusOr<HiddenFiles> Open(
      Cache &cache, std::string_view boot_id, FileDescriptor mountstats,
      absl::FunctionRef<absl::StatusOr<HiddenNameKey>()> new_key)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Of a run on `boot_id`, on the client that counts its silly renames in
  // `silly_renames`.
  HiddenFiles(HiddenNameNotes notes, std::string_view boot_id,
              SillyRenames silly_renames)
      : notes_(notes),
        boot_id_(boot_id),
        silly_renames_(std::move(silly_renames)) {}

  // Never logged.
  const HiddenNameKey &key() const { return notes_.key(); }

  // A start's, before the cache takes this run for its last
  // (HiddenNameNotes::BeginRun).
  absl::Status BeginRun() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  const HiddenNameNotes::Before &before() const { return before_; }

  // The run's FUSE connection, once it is mounted: before that no program has a
  // file by it.
  void SetConnection(uint32_t connection) { connection_ = connection; }

  // Notes `directory` for a later run (HiddenNameNotes::Note), before a hidden
  // name is made in it.
  absl::Status Note(const FileHandle &directory, sqlite3::Durability durability)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Those noted, by every run.
  absl::StatusOr<std::vector<NotedDirectory>> Directories()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return notes_.Directories();
  }
  // There is no hidden name in `directory` any more, or in any.
  absl::Status ForgetDirectory(const FileHandle &directory)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return notes_.Forget(directory);
  }
  absl::Status ForgetDirectories()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // A name that is taken from its file for a moment (HiddenNameNotes::Take):
  // `name` of the file `ino`, which has `hidden_name` until it gets it back. An
  // error leaves it as it was.
  struct Unreturned {
    NameInDirectory name;
    std::string hidden_name;
    uint64_t ino = 0;

    friend bool operator==(const Unreturned &, const Unreturned &) = default;
  };
  absl::Status Take(Unreturned taken, const FileHandle &directory)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status GiveBack() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  const std::optional<Unreturned> &unreturned() const { return unreturned_; }
  // The note of one that a run before this one took, and that name again.
  absl::StatusOr<std::optional<TakenName>> TakenBefore()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return notes_.Taken();
  }
  void Resume(Unreturned taken) { unreturned_ = std::move(taken); }

  // A hidden name for `file`, whose nodeid is `id`, in the directory whose
  // nodeid is `directory`, known from here on: before the server is asked for
  // it.
  std::string Make(const HiddenNameFile &file, int64_t id, int64_t directory,
                   uint64_t random);

  // Neither does anything if it is so already.
  void Add(uint64_t ino, NameInDirectory name);
  void Remove(uint64_t ino, const NameInDirectory &name);
  // The server has `to`, a hidden name that was added, in place of `from`:
  // whoever has the file by the one has it by the other.
  void Move(uint64_t ino, const NameInDirectory &from,
            const NameInDirectory &to);
  // The server has the hidden name. If this run does not know it, a run before
  // it made it, and it waits (Wait). Whether that is so.
  bool Found(uint64_t ino, const NameInDirectory &name);

  // The hidden names of the file `ino`: links that the server counts, and that
  // no program is told of.
  std::vector<NameInDirectory> NamesOf(uint64_t ino) const;
  uint64_t LinksOf(uint64_t ino) const;

  // The server may not have the hidden name, or has it after all.
  void Doubt(uint64_t ino, NameInDirectory name);
  void EndDoubt(uint64_t ino, const NameInDirectory &name);
  std::vector<NameInDirectory> DoubtedOf(uint64_t ino) const;

  // No program needs the hidden name. It waits for the next change that a
  // program makes in its directory, whose times its removal moves (rule 5).
  void Wait(uint64_t ino, const NameInDirectory &name);
  struct HiddenName {
    uint64_t ino = 0;
    NameInDirectory name;

    friend bool operator==(const HiddenName &, const HiddenName &) = default;
    friend bool operator<(const HiddenName &a, const HiddenName &b) {
      return std::tie(a.ino, a.name) < std::tie(b.ino, b.name);
    }
  };
  std::vector<HiddenName> WaitingIn(int64_t directory) const;

  // What a killed run's last request may still change (LateObject): nothing is
  // recorded of it on this boot, nor kept by the kernel. Those of the runs
  // before this one, with BeginRun; and more, noted for the next ones.
  struct ByHandle {
    bool operator()(const FileHandle &a, const FileHandle &b) const {
      return std::tie(a.handle_type, a.bytes) <
             std::tie(b.handle_type, b.bytes);
    }
  };
  const absl::btree_map<FileHandle, LateObject, ByHandle> &late() const {
    return late_;
  }
  // (Without a mark: of late() an answer asks only whether it is empty, and
  // while there are requests this adds only to what is not, MayGetLateName.)
  absl::Status AddLate(sqlite3::Connection &db,
                       std::span<const LateObject> objects);
  // The nodeid `id` is of the object with `handle`: if that is one of them,
  // IsLate(id) from here on.
  void NoteHandle(const AnswerMark &mark, int64_t id, const FileHandle &handle);
  bool IsLate(int64_t id) const { return late_ids_.contains(id); }
  // Whether an object that is first found in the directory `id`, or gets a name
  // there, is one too.
  bool MayGetLateName(int64_t id) const {
    auto late = late_ids_.find(id);
    return late != late_ids_.end() && late->second;
  }

  // The hidden names of runs before this one, whose programs may have the files
  // for as long as the FUSE connections of those live. None of them waits.
  void KeepPrior(const HiddenName &hidden);
  bool HasPrior() const { return !prior_.empty(); }
  bool IsPrior(const HiddenName &hidden) const;
  // Those connections are gone. Returns the names that no program of this run
  // needs either: a file that this one hid too keeps them until the kernel
  // forgets it.
  absl::btree_set<HiddenName> EndPrior();

  // Whether the client may have kept a removed file by a name of its own since
  // the last call (SillyRenames::MayHaveMadeOne).
  bool ClientMayHaveKeptOne() { return silly_renames_.MayHaveMadeOne(); }
  // The directory whose nodeid is `directory` may have such a name, of one of
  // `files`, nodeids too: the client removes it when it will, which moves the
  // directory's times and the file's, and takes one off its links. So nothing
  // is recorded of them (rule 10), until a listing has none.
  void Suspect(const AnswerMark &mark, int64_t directory,
               std::span<const int64_t> files);
  // Whether `id` is such a directory, or a file of one, or IsLate.
  bool IsSuspect(int64_t id) const;
  bool MayHaveClientsName(int64_t directory) const {
    return suspects_.contains(directory);
  }
  // The mark for EndSuspicion, in `answers`: of `directory` and its files.
  AnswerMark MarkSuspected(ChangeClock &answers, int64_t directory) const;
  // It has none any more. Returns its files.
  std::vector<int64_t> EndSuspicion(const AnswerMark &mark, int64_t directory);
  // The names of the client's that were found in `directory`, which is suspect:
  // each is there until it is asked for again.
  void FoundClientsName(const AnswerMark &mark, int64_t directory,
                        std::string_view name) {
    mark.ExpectNames(directory);
    suspects_[directory].names.emplace(name);
  }
  std::vector<std::string> ClientsNamesIn(int64_t directory) const;

  // Every hidden name, and whether there is one.
  std::vector<HiddenName> Names() const;
  bool HasNames() const { return !files_.empty(); }
  // The nodeids of the directories that have one, of the files that this run
  // gave one, and of what is suspect: a crash would leave what is recorded of
  // them wrong, so their rows stay dirty (rule 8).
  absl::btree_set<int64_t> Marked() const;
  bool IsMarked(int64_t id) const;

  // The modification time of a directory from before a change of dcfs's own,
  // which it is to get back (rule 7), and is given only if none is kept: the
  // directory's number is `ino`, its nodeid `directory`. None is kept once a
  // program has made a change, whose time is the right one. Whether none was.
  void KeepTime(uint64_t ino, int64_t directory, absl::Time modified);
  std::optional<absl::Time> KeptTime(uint64_t ino) const;
  // The nodeid of the directory whose time that is. Requires one.
  int64_t DirectoryOfTime(uint64_t ino) const {
    return times_.at(ino).directory;
  }
  void DropTime(int64_t directory);
  void DropTimeOf(uint64_t ino) { times_.erase(ino); }
  // None is given back from the one to the other, while dcfs makes a change
  // that is to move it. They nest.
  void BeginChange() { ++changes_; }
  void EndChange() { --changes_; }
  bool Changing() const { return changes_ > 0; }
  // The directories that are to get theirs back, by nodeid.
  std::vector<int64_t> DirectoriesWithTimes() const;

  // The names by which dcfs has opened a file since the kernel last forgot it:
  // a program may have it open or mapped on what the client knows by that name
  // (rule 3, `used`). Files are given by nodeid.
  void Opened(int64_t id, NameInDirectory name);
  // It was opened, but by which name is not known: as if by each.
  void OpenedByAny(int64_t id);
  bool MayBeOpenBy(int64_t id, const NameInDirectory &name) const;
  void Renamed(int64_t id, const NameInDirectory &from, NameInDirectory to);
  // The kernel forgot it. Its hidden names wait from here on, but for those of
  // earlier runs whose connections live.
  void Forgotten(int64_t id);

 private:
  struct Opens {
    absl::btree_set<NameInDirectory> names;
    bool any = false;
  };

  // Whether it was not known.
  bool Insert(uint64_t ino, NameInDirectory name);
  void EndWait(const HiddenName &hidden);
  bool IsWaiting(const HiddenName &hidden) const;

  HiddenNameNotes notes_;
  std::string boot_id_;
  uint32_t connection_ = 0;
  SillyRenames silly_renames_;
  HiddenNameNotes::Before before_;
  absl::btree_map<FileHandle, LateObject, ByHandle> late_;
  // The nodeids of those with one, and LateObject::changed.
  absl::btree_map<int64_t, bool> late_ids_;
  struct Suspected {
    absl::btree_set<int64_t> files;
    absl::btree_set<std::string> names;
  };
  // By the directory's nodeid.
  absl::btree_map<int64_t, Suspected> suspects_;
  struct File {
    absl::btree_set<NameInDirectory> names;  // not empty
    // Its nodeid, if this run gave it a hidden name.
    std::optional<int64_t> id;
  };
  // By inode number.
  absl::btree_map<uint64_t, File> files_;
  // How many hidden names each directory has, by nodeid: no count is 0.
  absl::btree_map<int64_t, int64_t> directories_;
  absl::btree_map<int64_t, Opens> opens_;
  // The files of files_ with a nodeid, by that.
  absl::btree_map<int64_t, uint64_t> inos_;
  // By inode number.
  absl::btree_map<uint64_t, absl::btree_set<NameInDirectory>> doubted_;
  // By the directory's nodeid.
  absl::btree_map<int64_t, absl::btree_set<HiddenName>> waiting_;
  absl::btree_set<HiddenName> prior_;
  struct Time {
    int64_t directory = 0;
    absl::Time modified;
  };
  // By the directory's inode number.
  absl::btree_map<uint64_t, Time> times_;
  int changes_ = 0;
  std::optional<Unreturned> unreturned_;
};

}  // namespace dcfs

#endif  // DCFS_HIDDEN_FILES_H_
