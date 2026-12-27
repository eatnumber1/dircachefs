// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/trim_disk_cache.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "tools/directories.h"

namespace dcfs {
namespace {

constexpr int64_t kBlockBytes = 512;
// Protocol buffer wire types (the two this file reads) and the field numbers
// of the remote execution API's messages it follows.
constexpr uint32_t kVarint = 0;
constexpr uint32_t kLengthDelimited = 2;
constexpr uint32_t kWireTypeMask = 7;
constexpr uint32_t kWireTypeBits = 3;
constexpr uint32_t kVarintPayloadBits = 7;
constexpr uint8_t kVarintMore = 0x80;
constexpr uint8_t kVarintPayload = 0x7f;
constexpr int kMaxVarintBytes = 10;
constexpr uint32_t kFixed64Bytes = 8;
constexpr uint32_t kFixed32Bytes = 4;
constexpr uint32_t kFixed64Type = 1;
constexpr uint32_t kFixed32Type = 5;
// ActionResult: output_files, output_directories, stdout_digest,
// stderr_digest.
constexpr uint32_t kActionOutputFiles = 2;
constexpr uint32_t kActionOutputDirectories = 3;
constexpr uint32_t kActionStdoutDigest = 6;
constexpr uint32_t kActionStderrDigest = 8;
// OutputFile.path, OutputFile.digest, OutputDirectory.tree_digest, Digest.hash.
constexpr uint32_t kOutputFilePath = 1;
constexpr uint32_t kOutputFileDigest = 2;
constexpr uint32_t kOutputDirectoryTreeDigest = 3;
constexpr uint32_t kDigestHash = 1;
// Tree.root and Tree.children (Directory), Directory.files (FileNode),
// FileNode.digest.
constexpr uint32_t kTreeRoot = 1;
constexpr uint32_t kTreeChildren = 2;
// The SHA-256 of no bytes: Bazel stores no blob for it.
constexpr std::string_view kEmptyDigestHash =
    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
constexpr uint32_t kDirectoryFiles = 1;
constexpr uint32_t kFileNodeDigest = 2;

struct WireField {
  uint32_t number = 0;
  // The payload of a length-delimited field; empty otherwise.
  std::string_view bytes = {};
  bool length_delimited = false;
};

std::optional<uint64_t> ReadVarint(std::string_view &data) {
  uint64_t value = 0;
  for (int i = 0; i < kMaxVarintBytes && !data.empty(); ++i) {
    auto byte = static_cast<uint8_t>(data.front());
    data.remove_prefix(1);
    value |= static_cast<uint64_t>(byte & kVarintPayload)
             << (static_cast<unsigned>(i) * kVarintPayloadBits);
    if ((byte & kVarintMore) == 0) return value;
  }
  return std::nullopt;
}

// Reads the field after `tag` from `data`: false if it is malformed.
bool ReadField(uint64_t tag, std::string_view &data,
               std::vector<WireField> &fields) {
  auto type = static_cast<uint32_t>(tag & kWireTypeMask);
  auto number = static_cast<uint32_t>(tag >> kWireTypeBits);
  if (type == kVarint) {
    fields.push_back({.number = number});
    return ReadVarint(data).has_value();
  }
  if (type == kLengthDelimited) {
    std::optional<uint64_t> length = ReadVarint(data);
    if (!length || *length > data.size()) return false;
    fields.push_back({.number = number,
                      .bytes = data.substr(0, *length),
                      .length_delimited = true});
    data.remove_prefix(*length);
    return true;
  }
  if (type != kFixed64Type && type != kFixed32Type) return false;
  size_t skip = type == kFixed64Type ? kFixed64Bytes : kFixed32Bytes;
  if (skip > data.size()) return false;
  data.remove_prefix(skip);
  return true;
}

// The fields of a protocol buffer message; none, and `complete` false, if it
// is malformed (what it names cannot be known).
std::vector<WireField> ParseMessage(std::string_view data, bool &complete) {
  std::vector<WireField> fields;
  while (!data.empty()) {
    std::optional<uint64_t> tag = ReadVarint(data);
    if (!tag || !ReadField(*tag, data, fields)) {
      complete = false;
      fields.clear();
      return fields;
    }
  }
  return fields;
}

// The hash of the Digest in the length-delimited field `number` of `message`
// fields, for each such field.
std::vector<std::string> DigestHashes(std::string_view message,
                                      uint32_t digest_field, bool &complete) {
  std::vector<std::string> hashes;
  for (const WireField &field : ParseMessage(message, complete)) {
    if (field.number != digest_field || !field.length_delimited) continue;
    for (const WireField &part : ParseMessage(field.bytes, complete)) {
      if (part.number == kDigestHash && part.length_delimited) {
        hashes.emplace_back(part.bytes);
      }
    }
  }
  return hashes;
}

struct DiskFile {
  std::string path;
  int64_t bytes = 0;
  // Seconds and nanoseconds of the modification time.
  int64_t seconds = 0;
  int64_t nanoseconds = 0;
};

// Every regular file under `root`, with the blocks it occupies.
absl::Status Scan(const std::string &root, std::vector<DiskFile> &files) {
  std::vector<std::string> pending = {root};
  while (!pending.empty()) {
    std::string directory = std::move(pending.back());
    pending.pop_back();
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(directory));
    for (const std::string &name : names) {
      std::string path = absl::StrCat(directory, "/", name);
      ASSIGN_OR_RETURN(struct stat info,
                       BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
      if (S_ISDIR(info.st_mode)) {
        pending.push_back(std::move(path));
      } else if (S_ISREG(info.st_mode)) {
        files.push_back(
            {.path = std::move(path),
             .bytes = static_cast<int64_t>(info.st_blocks) * kBlockBytes,
             .seconds = info.st_mtim.tv_sec,
             .nanoseconds = info.st_mtim.tv_nsec});
      }
    }
  }
  return absl::OkStatus();
}

// A blob's name is its hash, and a suffix after a dot (a compressed copy) is
// not part of it.
std::string HashOfName(const std::string &path) {
  std::string_view name = path;
  name = name.substr(name.rfind('/') + 1);
  return std::string(name.substr(0, name.find('.')));
}

absl::StatusOr<std::string> ReadFileAt(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  // chosen: 64 KiB per read; the contents read do not depend on it.
  constexpr size_t kChunkBytes = 65536;
  std::string contents;
  absl::FixedArray<char> chunk(kChunkBytes);
  while (true) {
    ASSIGN_OR_RETURN(size_t count, BackingRead(fd, chunk.data(), chunk.size()));
    if (count == 0) return contents;
    contents.append(chunk.data(), count);
  }
}

struct Action {
  DiskFile entry;
  // The hashes of the blobs it names, each once.
  std::vector<std::string> hashes = {};
  int64_t weight = 0;
  // Whether the run read or wrote it.
  bool used = true;
  // False if its result or a tree it names could not be read in full: its
  // blobs are not known, so it must not stay to hit with outputs missing.
  bool complete = true;
  // Whether it ran a test.
  bool is_test = false;
};

class Cache {
 public:
  explicit Cache(std::vector<DiskFile> blobs) {
    for (DiskFile &blob : blobs) {
      std::string hash = HashOfName(blob.path);
      blobs_[hash].push_back(std::move(blob));
    }
  }

  bool Holds(const std::string &hash) const { return blobs_.contains(hash); }

  // Bytes on disk of the files holding blob `hash`, 0 if it is absent.
  int64_t BytesOf(const std::string &hash) const {
    auto found = blobs_.find(hash);
    if (found == blobs_.end()) return 0;
    int64_t bytes = 0;
    for (const DiskFile &file : found->second) bytes += file.bytes;
    return bytes;
  }

  // Adds to `hashes` the files of the output directory tree held in blob
  // `tree`; `complete` goes false if the blob is missing or not a tree.
  absl::Status AddTreeFiles(const std::string &tree,
                            absl::flat_hash_set<std::string> &hashes,
                            bool &complete) const {
    auto found = blobs_.find(tree);
    if (found == blobs_.end()) {
      complete = false;
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(std::string content,
                     ReadFileAt(found->second.front().path));
    for (const WireField &directory : ParseMessage(content, complete)) {
      if (!directory.length_delimited || (directory.number != kTreeRoot &&
                                          directory.number != kTreeChildren)) {
        continue;
      }
      for (const WireField &node : ParseMessage(directory.bytes, complete)) {
        if (node.number != kDirectoryFiles || !node.length_delimited) continue;
        for (std::string &hash :
             DigestHashes(node.bytes, kFileNodeDigest, complete)) {
          hashes.insert(std::move(hash));
        }
      }
    }
    return absl::OkStatus();
  }

  const absl::flat_hash_map<std::string, std::vector<DiskFile>> &blobs() const {
    return blobs_;
  }

 private:
  absl::flat_hash_map<std::string, std::vector<DiskFile>> blobs_;
};

// The hash of each Digest message in `message`.
void AddDigest(std::string_view message,
               absl::flat_hash_set<std::string> &hashes, bool &complete) {
  for (const WireField &part : ParseMessage(message, complete)) {
    if (part.number == kDigestHash && part.length_delimited) {
      hashes.emplace(part.bytes);
    }
  }
}

// Whether every blob of `hashes` is in the cache. One that is gone (an earlier
// trim deleted the files of ac/ and cas/ independently) would make its action
// hit with the output missing.
bool AllHeld(const absl::flat_hash_set<std::string> &hashes,
             const Cache &cache) {
  return absl::c_all_of(hashes, [&cache](const std::string &hash) {
    return hash == kEmptyDigestHash || cache.Holds(hash);
  });
}

// The hashes of the blobs the ActionResult `content` names; `complete` goes
// false if any part could not be read.
absl::StatusOr<absl::flat_hash_set<std::string>> NamedHashes(
    std::string_view content, const Cache &cache, bool &complete) {
  absl::flat_hash_set<std::string> hashes;
  for (const WireField &field : ParseMessage(content, complete)) {
    if (!field.length_delimited) continue;
    if (field.number == kActionOutputFiles) {
      for (std::string &hash :
           DigestHashes(field.bytes, kOutputFileDigest, complete)) {
        hashes.insert(std::move(hash));
      }
    } else if (field.number == kActionOutputDirectories) {
      for (std::string &hash :
           DigestHashes(field.bytes, kOutputDirectoryTreeDigest, complete)) {
        RETURN_IF_ERROR(cache.AddTreeFiles(hash, hashes, complete));
        hashes.insert(std::move(hash));
      }
    } else if (field.number == kActionStdoutDigest ||
               field.number == kActionStderrDigest) {
      AddDigest(field.bytes, hashes, complete);
    }
  }
  if (!AllHeld(hashes, cache)) complete = false;
  return hashes;
}

// Whether `path`, an action's output, is bazel-out/CONFIGURATION/testlogs/...
bool IsTestLog(std::string_view path) {
  if (!absl::ConsumePrefix(&path, "bazel-out/")) return false;
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(path, absl::MaxSplits('/', 1));
  return absl::StartsWith(parts.second, "testlogs/");
}

// Whether the ActionResult `content` is a test's.
bool HasATestLog(std::string_view content) {
  bool complete = true;
  std::vector<WireField> result = ParseMessage(content, complete);
  return absl::c_any_of(result, [&complete](const WireField &output) {
    if (output.number != kActionOutputFiles) return false;
    std::vector<WireField> file = ParseMessage(output.bytes, complete);
    return absl::c_any_of(file, [](const WireField &part) {
      return part.number == kOutputFilePath && IsTestLog(part.bytes);
    });
  });
}

absl::StatusOr<Action> ReadAction(DiskFile entry, const Cache &cache) {
  ASSIGN_OR_RETURN(std::string content, ReadFileAt(entry.path));
  bool complete = true;
  ASSIGN_OR_RETURN(absl::flat_hash_set<std::string> hashes,
                   NamedHashes(content, cache, complete));
  Action action{.entry = std::move(entry),
                .complete = complete,
                .is_test = HasATestLog(content)};
  action.weight = action.entry.bytes;
  for (const std::string &hash : hashes) {
    action.weight += cache.BytesOf(hash);
    action.hashes.push_back(hash);
  }
  absl::c_sort(action.hashes);
  return action;
}

// What the run used first, then lightest first; among equal weights the newest
// first; then by path.
bool KeptBefore(const Action &a, const Action &b) {
  return std::make_tuple(!a.used, a.weight, -a.entry.seconds,
                         -a.entry.nanoseconds, a.entry.path) <
         std::make_tuple(!b.used, b.weight, -b.entry.seconds,
                         -b.entry.nanoseconds, b.entry.path);
}

// What `actions` (sorted by KeptBefore) keep within `max_bytes`: the
// hashes of the kept blobs go in `kept_hashes` and the actions that do not
// fit in `dropped`.
void Select(const std::vector<Action> &actions, const Cache &cache,
            int64_t max_bytes, TrimDiskCacheReport &report,
            absl::flat_hash_set<std::string> &kept_hashes,
            std::vector<const Action *> &dropped) {
  for (const Action &action : actions) {
    if (!action.complete) {
      dropped.push_back(&action);
      continue;
    }
    int64_t added = action.entry.bytes;
    for (const std::string &hash : action.hashes) {
      if (!kept_hashes.contains(hash)) added += cache.BytesOf(hash);
    }
    if (report.kept_bytes + added > max_bytes) {
      dropped.push_back(&action);
      continue;
    }
    report.kept_bytes += added;
    ++report.kept_actions;
    for (const std::string &hash : action.hashes) kept_hashes.insert(hash);
  }
}

}  // namespace

absl::StatusOr<TrimDiskCacheReport> TrimDiskCache(std::string_view directory,
                                                  int64_t max_bytes,
                                                  int64_t used_since,
                                                  TrimDiskCacheKeeps keeps) {
  std::string root(directory);
  std::vector<DiskFile> entries;
  RETURN_IF_ERROR(Scan(absl::StrCat(root, "/ac"), entries));
  std::vector<DiskFile> blob_files;
  RETURN_IF_ERROR(Scan(absl::StrCat(root, "/cas"), blob_files));
  Cache cache(std::move(blob_files));
  std::vector<Action> actions;
  for (DiskFile &entry : entries) {
    ASSIGN_OR_RETURN(Action action, ReadAction(std::move(entry), cache));
    action.used = action.entry.seconds >= used_since;
    actions.push_back(std::move(action));
  }
  absl::c_sort(actions, KeptBefore);

  TrimDiskCacheReport report;
  absl::flat_hash_set<std::string> kept_hashes;
  std::vector<const Action *> dropped;
  if (keeps == TrimDiskCacheKeeps::kTestResults) {
    // The others go as those that cannot be kept.
    for (Action &action : actions) action.complete &= action.is_test;
  }
  Select(actions, cache, max_bytes, report, kept_hashes, dropped);

  for (const Action *action : dropped) {
    RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, action->entry.path, 0));
    ++report.removed_actions;
    ++report.removed_files;
  }
  for (const auto &[hash, files] : cache.blobs()) {
    if (kept_hashes.contains(hash)) continue;
    for (const DiskFile &file : files) {
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, file.path, 0));
      ++report.removed_files;
    }
  }
  return report;
}

namespace {

// Keeps the entries used since `epoch_seconds` that are complete, and deletes
// the others; the hashes the kept ones name go in `kept_hashes`.
absl::Status DropUnusedEntries(std::vector<DiskFile> &entries,
                               const Cache &cache, int64_t epoch_seconds,
                               TrimDiskCacheReport &report,
                               absl::flat_hash_set<std::string> &kept_hashes) {
  for (DiskFile &entry : entries) {
    std::string path = entry.path;
    int64_t entry_bytes = entry.bytes;
    bool keep = false;
    std::vector<std::string> hashes;
    if (entry.seconds >= epoch_seconds) {
      ASSIGN_OR_RETURN(Action action, ReadAction(std::move(entry), cache));
      keep = action.complete;
      hashes = std::move(action.hashes);
    }
    if (!keep) {
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, path, 0));
      ++report.removed_actions;
      ++report.removed_files;
      continue;
    }
    ++report.kept_actions;
    report.kept_bytes += entry_bytes;
    for (const std::string &hash : hashes) {
      if (kept_hashes.insert(hash).second) {
        report.kept_bytes += cache.BytesOf(hash);
      }
    }
  }
  return absl::OkStatus();
}

// Deletes the blobs older than `epoch_seconds` that no kept entry names.
absl::Status DropUnusedBlobs(const Cache &cache, int64_t epoch_seconds,
                             const absl::flat_hash_set<std::string> &kept,
                             TrimDiskCacheReport &report) {
  for (const auto &[hash, files] : cache.blobs()) {
    if (kept.contains(hash)) continue;
    for (const DiskFile &file : files) {
      if (file.seconds >= epoch_seconds) {
        report.kept_bytes += file.bytes;
        continue;
      }
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, file.path, 0));
      ++report.removed_files;
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<TrimDiskCacheReport> TrimDiskCacheOlderThan(
    std::string_view directory, int64_t epoch_seconds) {
  std::string root(directory);
  std::vector<DiskFile> entries;
  RETURN_IF_ERROR(Scan(absl::StrCat(root, "/ac"), entries));
  std::vector<DiskFile> blob_files;
  RETURN_IF_ERROR(Scan(absl::StrCat(root, "/cas"), blob_files));
  Cache cache(std::move(blob_files));
  TrimDiskCacheReport report;
  absl::flat_hash_set<std::string> kept_hashes;
  RETURN_IF_ERROR(
      DropUnusedEntries(entries, cache, epoch_seconds, report, kept_hashes));
  RETURN_IF_ERROR(DropUnusedBlobs(cache, epoch_seconds, kept_hashes, report));
  return report;
}

}  // namespace dcfs
