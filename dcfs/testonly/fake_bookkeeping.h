// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_FAKE_BOOKKEEPING_H_
#define DCFS_TESTONLY_FAKE_BOOKKEEPING_H_

// A plain-data Bookkeeping (dcfs/protocol_events.h): a copy of what
// a real view reported, which a test then edits to show the runtime
// invariant checks (dcfs/testonly/invariant_checker.h) a state DirCacheFS
// never reaches, such as a lookup count of 0 or a removed record beside a
// written entry. The checker's tests give it to the checks directly
// (InvariantChecker::CheckAll and the others) or install it for the hooks
// (InvariantChecker::TamperBookkeeping).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "dcfs/protocol_events.h"

namespace dcfs {

struct FakeBookkeeping final : Bookkeeping {
  absl::flat_hash_map<Ino, uint64_t> lookups;
  // Each entry of written_: whether it holds a descriptor.
  absl::flat_hash_map<Ino, bool> written;
  size_t held_fds = 0;
  size_t max_held_fds = 0;
  // How many entries ForEachWritten has handed out (a test counts the work
  // a check does over written).
  mutable size_t written_visits = 0;
  absl::flat_hash_set<Ino> open_for_write;
  // What OpenForWriteSet() returns: the real set's identity, so that the
  // check of Context::open_for_write still compares the right pointer.
  const void *open_for_write_set = nullptr;
  absl::flat_hash_set<Ino> removed;
  absl::flat_hash_map<Ino, Bookkeeping::SharedFile> shared;
  // Each open file: its inode, and whether it may write.
  std::vector<std::pair<Ino, bool>> open_files;
  // How many open files ForEachOpenFile has handed out (a test counts the
  // work the open-count check does over them).
  mutable size_t open_file_visits = 0;
  // How many times SharedFileOf has been called (a test counts the lookups
  // a check makes), and the inodes it denies having though ForEachSharedFile
  // still yields them (a view whose two ways of reading the shared backing
  // files disagree).
  mutable size_t shared_file_lookups = 0;
  absl::flat_hash_set<Ino> shared_hidden_from_lookup;

  // A copy of `real`, entry by entry.
  static FakeBookkeeping CopyOf(const Bookkeeping &real) {
    FakeBookkeeping copy;
    real.ForEachLookup(
        [&](Ino id, uint64_t count) { copy.lookups[id] = count; });
    real.ForEachWritten([&](Ino id, bool holds) { copy.written[id] = holds; });
    copy.held_fds = real.HeldFdCount();
    copy.max_held_fds = real.HeldFdLimit();
    real.ForEachOpenForWrite([&](Ino id) { copy.open_for_write.insert(id); });
    copy.open_for_write_set = real.OpenForWriteSet();
    real.ForEachRemoved([&](Ino id) { copy.removed.insert(id); });
    real.ForEachSharedFile([&](Ino id, const Bookkeeping::SharedFile &file) {
      copy.shared[id] = file;
    });
    real.ForEachOpenFile([&](Ino id, bool writable) {
      copy.open_files.emplace_back(id, writable);
    });
    return copy;
  }

  std::optional<uint64_t> Lookups(Ino id) const override {
    auto it = lookups.find(id);
    if (it == lookups.end()) return std::nullopt;
    return it->second;
  }
  size_t LookupEntries() const override { return lookups.size(); }
  void ForEachLookup(
      absl::FunctionRef<void(Ino, uint64_t)> each) const override {
    for (const auto &[id, count] : lookups) each(id, count);
  }
  bool IsWritten(Ino id) const override { return written.contains(id); }
  size_t WrittenEntries() const override { return written.size(); }
  void ForEachWritten(absl::FunctionRef<void(Ino, bool)> each) const override {
    for (const auto &[id, holds] : written) {
      ++written_visits;
      each(id, holds);
    }
  }
  size_t HeldFdCount() const override { return held_fds; }
  size_t HeldFdLimit() const override { return max_held_fds; }
  bool IsOpenForWrite(Ino id) const override {
    return open_for_write.contains(id);
  }
  size_t OpenForWriteEntries() const override { return open_for_write.size(); }
  void ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const override {
    for (Ino id : open_for_write) each(id);
  }
  const void *OpenForWriteSet() const override { return open_for_write_set; }
  bool IsRemoved(Ino id) const override { return removed.contains(id); }
  size_t RemovedEntries() const override { return removed.size(); }
  void ForEachRemoved(absl::FunctionRef<void(Ino)> each) const override {
    for (Ino id : removed) each(id);
  }
  std::optional<Bookkeeping::SharedFile> SharedFileOf(Ino id) const override {
    ++shared_file_lookups;
    auto it = shared.find(id);
    if (it == shared.end() || shared_hidden_from_lookup.contains(id)) {
      return std::nullopt;
    }
    return it->second;
  }
  void ForEachSharedFile(
      absl::FunctionRef<void(Ino, const Bookkeeping::SharedFile &)> each)
      const override {
    for (const auto &[id, file] : shared) each(id, file);
  }
  void ForEachOpenFile(absl::FunctionRef<void(Ino, bool)> each) const override {
    for (const auto &[id, writable] : open_files) {
      ++open_file_visits;
      each(id, writable);
    }
  }
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FAKE_BOOKKEEPING_H_
