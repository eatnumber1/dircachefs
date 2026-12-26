// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/vhost_user_blk_io.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "test/qemu/request_schedule.h"
#include "test/qemu/vhost_user_blk_wire.h"

namespace dcfs {

absl::StatusOr<std::vector<FileBlockStore::ByteRange>>
FileBlockStore::EntryBytes(const CutKeep &entry, const ByteRange &extent) {
  if (!entry.sectors.has_value()) return std::vector<ByteRange>{extent};
  std::uint64_t bytes = extent.to - extent.from;
  // Sector s is there when s * 512 < bytes, spelled so that no `last`
  // overflows.
  std::uint64_t sectors = (bytes + kBlkSectorBytes - 1) / kBlkSectorBytes;
  std::vector<ByteRange> ranges;
  for (const SectorRange &range : *entry.sectors) {
    if (range.last >= sectors) {
      return absl::InvalidArgumentError(
          absl::StrCat(entry.name, " has no sector ", range.last, ": it wrote ",
                       bytes, " bytes"));
    }
    ranges.push_back(
        {.from = extent.from + (range.first * kBlkSectorBytes),
         .to = std::min(extent.to,
                        extent.from + ((range.last + 1) * kBlkSectorBytes))});
  }
  return ranges;
}

MappedGuestMemory::~MappedGuestMemory() {
  for (std::span<std::byte> mapping : mappings_) {
    syscalls::munmap(mapping.data(), mapping.size()).IgnoreError();
  }
}

absl::StatusOr<std::span<std::byte>> MappedGuestMemory::Map(
    int fd, std::uint64_t offset, std::uint64_t size) {
  if (size == 0) return absl::InvalidArgumentError("an empty region");
  BorrowedFd region(fd);
  // A shared mapping past the end of the file maps but faults (SIGBUS) on
  // first access, so it is refused here.
  ASSIGN_OR_RETURN(struct stat info, BackingFstat(region.get()));
  auto file_bytes = static_cast<std::uint64_t>(info.st_size);
  if (offset > file_bytes || size > file_bytes - offset) {
    return absl::InvalidArgumentError(
        absl::StrCat("region [", offset, ", +", size,
                     ") is past the end of the ", file_bytes, "-byte file"));
  }
  ASSIGN_OR_RETURN(
      void *address,
      syscalls::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED,
                     region.get(), static_cast<off_t>(offset)));
  std::span<std::byte> mapping =
      SpanOf(static_cast<std::byte *>(address), size);
  mappings_.push_back(mapping);
  return mapping;
}

absl::StatusOr<std::unique_ptr<FileBlockStore>> FileBlockStore::Create(
    FileDescriptor image, WriteCache cache) {
  if (!image.valid()) return absl::InvalidArgumentError("no image");
  ASSIGN_OR_RETURN(struct stat info, BackingFstat(image));
  return std::unique_ptr<FileBlockStore>(new FileBlockStore(
      std::move(image), static_cast<std::uint64_t>(info.st_size), cache));
}

FileBlockStore::FileBlockStore(FileDescriptor image, std::uint64_t size_bytes,
                               WriteCache cache)
    : image_(std::move(image)), size_bytes_(size_bytes), write_cache_(cache) {}

absl::Status FileBlockStore::Read(std::uint64_t offset,
                                  std::span<std::byte> out) {
  std::size_t have = 0;
  while (have < out.size()) {
    ASSIGN_OR_RETURN(std::size_t count,
                     BackingPread(image_, &out[have], out.size() - have,
                                  static_cast<off_t>(offset + have)));
    if (count == 0) {
      return absl::OutOfRangeError(
          absl::StrCat("the image ends ", out.size() - have,
                       " bytes short of the read at ", offset));
    }
    have += count;
  }
  // Then the cached writes over it, in the order taken: the latest wins.
  std::uint64_t end = offset + out.size();
  for (const Cached &piece : cache_) {
    std::uint64_t from = std::max(offset, piece.offset);
    std::uint64_t to = std::min(end, piece.offset + piece.data.size());
    if (from >= to) continue;
    absl::c_copy(std::span(piece.data).subspan(from - piece.offset, to - from),
                 out.begin() + static_cast<std::ptrdiff_t>(from - offset));
  }
  return absl::OkStatus();
}

absl::Status FileBlockStore::Write(std::uint64_t request, std::uint64_t offset,
                                   std::span<const std::byte> data) {
  if (write_cache_ == WriteCache::kNone) return WriteImage(offset, data);
  cache_.push_back({.taken = taken_++,
                    .request = request,
                    .offset = offset,
                    .data = {data.begin(), data.end()}});
  return absl::OkStatus();
}

absl::Status FileBlockStore::WriteOut(std::uint64_t point) {
  // The cache is in the order taken, so what is written out is a prefix.
  while (!cache_.empty() && cache_.front().taken < point) {
    RETURN_IF_ERROR(WriteImage(cache_.front().offset, cache_.front().data));
    cache_.pop_front();
  }
  return absl::OkStatus();
}

absl::Status FileBlockStore::Flush(std::uint64_t point) {
  RETURN_IF_ERROR(WriteOut(point));
  return BackingFsync(image_);
}

absl::flat_hash_map<std::uint64_t, FileBlockStore::ByteRange>
FileBlockStore::Extents() const {
  absl::flat_hash_map<std::uint64_t, ByteRange> extents;
  for (const Cached &piece : cache_) {
    auto extent =
        extents
            .try_emplace(piece.request,
                         ByteRange{.from = piece.offset, .to = piece.offset})
            .first;
    extent->second.to += piece.data.size();
  }
  return extents;
}

absl::StatusOr<
    absl::flat_hash_map<std::uint64_t, std::vector<FileBlockStore::ByteRange>>>
FileBlockStore::KeptBytes(std::span<const CutKeep> keep) const {
  absl::flat_hash_map<std::uint64_t, ByteRange> extents = Extents();
  absl::flat_hash_map<std::uint64_t, std::vector<ByteRange>> kept;
  for (const CutKeep &entry : keep) {
    auto extent = extents.find(entry.request);
    if (extent == extents.end()) {
      return absl::FailedPreconditionError(
          absl::StrCat(entry.name,
                       " is not in the write cache at the cut: a flush had "
                       "made it stable, or it never reached the device"));
    }
    ASSIGN_OR_RETURN(kept[entry.request], EntryBytes(entry, extent->second));
  }
  return kept;
}

absl::Status FileBlockStore::CheckCut(std::span<const CutKeep> keep) const {
  return KeptBytes(keep).status();
}

absl::Status FileBlockStore::Cut(std::span<const CutKeep> keep) {
  // Every entry is checked before the image is touched.
  ASSIGN_OR_RETURN(auto kept, KeptBytes(keep));
  for (const Cached &piece : cache_) {
    auto ranges = kept.find(piece.request);
    if (ranges == kept.end()) continue;
    // The kept bytes that fall in this piece.
    for (const ByteRange &range : ranges->second) {
      std::uint64_t from = std::max(piece.offset, range.from);
      std::uint64_t to = std::min(piece.offset + piece.data.size(), range.to);
      if (from >= to) continue;
      RETURN_IF_ERROR(WriteImage(
          from, std::span(piece.data).subspan(from - piece.offset, to - from)));
    }
  }
  cache_.clear();
  return BackingFsync(image_);
}

absl::Status FileBlockStore::WriteImage(std::uint64_t offset,
                                        std::span<const std::byte> data) {
  std::size_t done = 0;
  while (done < data.size()) {
    ASSIGN_OR_RETURN(std::size_t count,
                     BackingPwrite(image_, &data[done], data.size() - done,
                                   static_cast<off_t>(offset + done)));
    if (count == 0) return absl::DataLossError("the image took no bytes");
    done += count;
  }
  return absl::OkStatus();
}

}  // namespace dcfs
