// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The device's real guest memory and image (row F1540, step 7a): the guest's
// memfd mapped shared, and the image as a file.
#ifndef TEST_QEMU_VHOST_USER_BLK_IO_H_
#define TEST_QEMU_VHOST_USER_BLK_IO_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/container/chunked_queue.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "test/qemu/request_schedule.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {

// Each Map is an mmap(MAP_SHARED) of the region's descriptor, so the guest's
// writes and the device's are one memory; all are unmapped when this is
// destroyed.
class MappedGuestMemory : public GuestMemory {
 public:
  MappedGuestMemory() = default;
  MappedGuestMemory(const MappedGuestMemory &) = delete;
  MappedGuestMemory &operator=(const MappedGuestMemory &) = delete;
  MappedGuestMemory(MappedGuestMemory &&) = delete;
  MappedGuestMemory &operator=(MappedGuestMemory &&) = delete;
  ~MappedGuestMemory() override;

  // InvalidArgument for a zero `size`; the kernel's error for an `offset`
  // that is not a page multiple or a descriptor that cannot be mapped.
  absl::StatusOr<std::span<std::byte>> Map(int fd, std::uint64_t offset,
                                           std::uint64_t size) override;

 private:
  std::vector<std::span<std::byte>> mappings_;
};

// A write a cut keeps, for FileBlockStore::Cut: the request's number, what
// to call it in an error, and its sectors that reached the media (nullopt:
// all of them).
struct CutKeep {
  std::uint64_t request;
  std::string name;
  std::optional<std::vector<SectorRange>> sectors;
};

// Whether a FileBlockStore holds completed writes off the image.
enum class WriteCache {
  // Each write goes to the image as it completes: a run with no cut, whose
  // images end the same either way, pays nothing for a cache.
  kNone,
  // A volatile cache (the BlockStore's comment), for a run with a cut.
  kVolatile,
};

// An image file, behind a volatile write cache when it has one: a write is
// then held in memory, in the order the writes completed, until a flush
// persists it or a cut decides its fate. Memory grows with the writes
// between two flushes; reads scan them.
class FileBlockStore : public BlockStore {
 public:
  // `image` is open for reading and writing.
  static absl::StatusOr<std::unique_ptr<FileBlockStore>> Create(
      FileDescriptor image, WriteCache cache = WriteCache::kNone);

  std::uint64_t size_bytes() const override { return size_bytes_; }
  // OutOfRange for a read that reaches past the end of the file.
  absl::Status Read(std::uint64_t offset, std::span<std::byte> out) override;
  absl::Status Write(std::uint64_t request, std::uint64_t offset,
                     std::span<const std::byte> data) override;
  std::uint64_t FlushPoint() const override { return taken_; }
  // Writes the cached writes taken before `point` to the image, in the
  // order they were taken, and drops them from the cache; no fsync.
  // WriteOut(FlushPoint()) is the end of a run that has a cut rule but did
  // not reach it. With no cache, nothing to do.
  absl::Status WriteOut(std::uint64_t point);
  // WriteOut(point), then fsync(2) of the image.
  absl::Status Flush(std::uint64_t point) override;

  // Whether Cut(keep) can be applied: FailedPrecondition for a kept request
  // with nothing in the cache (a flush had made it stable, or it never
  // reached the cache), InvalidArgument for a sector past the end of its
  // write. Changes nothing.
  absl::Status CheckCut(std::span<const CutKeep> keep) const;

  // The power fails: the image gets exactly the cached writes of `keep`,
  // in the order they were taken (so of two kept writes to one sector the
  // later is what the media holds), each in its listed sectors only; every
  // other cached write is dropped. CheckCut's errors, before the image is
  // touched.
  absl::Status Cut(std::span<const CutKeep> keep);

 private:
  // A piece of a completed write that no flush has persisted.
  struct Cached {
    std::uint64_t taken;
    std::uint64_t request;
    std::uint64_t offset;
    std::vector<std::byte> data;
  };

  // [from, to) of the image.
  struct ByteRange {
    std::uint64_t from;
    std::uint64_t to;
  };

  FileBlockStore(FileDescriptor image, std::uint64_t size_bytes,
                 WriteCache cache);

  absl::Status WriteImage(std::uint64_t offset,
                          std::span<const std::byte> data);
  // Each cached write's bytes, by request: its pieces come in order.
  absl::flat_hash_map<std::uint64_t, ByteRange> Extents() const;
  // The bytes of `entry`'s write, which covers `extent`, that reached the
  // media: all of them, or its listed sectors. InvalidArgument for a sector
  // past the write's end.
  static absl::StatusOr<std::vector<ByteRange>> EntryBytes(
      const CutKeep &entry, const ByteRange &extent);
  // The bytes of each kept write that reached the media, by request, or
  // CheckCut's error.
  absl::StatusOr<absl::flat_hash_map<std::uint64_t, std::vector<ByteRange>>>
  KeptBytes(std::span<const CutKeep> keep) const;

  FileDescriptor image_;
  std::uint64_t size_bytes_;
  WriteCache write_cache_;
  // In the order taken; a flush persists a prefix, so the image and these,
  // applied in order over it, are the latest data.
  absl::chunked_queue<Cached> cache_;
  std::uint64_t taken_ = 0;
};

}  // namespace dcfs

#endif  // TEST_QEMU_VHOST_USER_BLK_IO_H_
