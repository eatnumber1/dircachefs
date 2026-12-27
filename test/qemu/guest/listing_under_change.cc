// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/listing_under_change.h"

#include <fcntl.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Names of one length, so that a buffer holds a known number of them.
std::string Kept(int i) { return absl::StrFormat("kept-%06d", i); }
std::string Going(int i) { return absl::StrFormat("gone-%06d", i); }
std::string Made(int i) { return absl::StrFormat("made-%06d", i); }
std::string Moved(int i) { return absl::StrFormat("move-%06d", i); }

// The changes of a shape, in the directory at `directory`.
class Changes {
 public:
  Changes(const ListingShape &shape, std::string directory)
      : shape_(shape), directory_(std::move(directory)) {}

  // Those that follow one call.
  absl::Status Step() {
    for (int i = 0; i < shape_.made_a_step; ++i) {
      RETURN_IF_ERROR(WriteFile(Path(Made(made_++))));
    }
    // From both ends of the order they were made in: some of the names are
    // behind the reader and some ahead of it.
    for (int i = 0; i < shape_.gone_a_step && first_ < end_; ++i) {
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, Path(Going(Next())), 0));
    }
    for (int i = 0; i < shape_.moved_a_step && first_ < end_; ++i) {
      int moved = Next();
      RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, Path(Going(moved)),
                                       DirFd::kCwd, Path(Moved(moved)), 0));
    }
    // From the front, where the reader may have been.
    for (int i = 0; i < shape_.remade_a_step && first_ < end_; ++i) {
      std::string path = Path(Going(first_++));
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, path, 0));
      RETURN_IF_ERROR(WriteFile(path));
    }
    return absl::OkStatus();
  }

 private:
  std::string Path(const std::string &name) const {
    return absl::StrCat(directory_, "/", name);
  }
  int Next() {
    from_the_end_ = !from_the_end_;
    return from_the_end_ ? --end_ : first_++;
  }

  const ListingShape &shape_;
  std::string directory_;
  int made_ = 0;
  int first_ = 0;
  int end_ = shape_.going;
  bool from_the_end_ = false;
};

absl::StatusOr<size_t> SizeOf(const std::string &directory) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(DirFd::kCwd, directory, 0, STATX_BASIC_STATS));
  return stx.stx_size;
}

// Makes the directory of `shape` at `directory`, with the names in turn, so
// that each block of it has names of both kinds.
absl::Status MakeNames(const ListingShape &shape,
                       const std::string &directory) {
  RETURN_IF_ERROR(Mkdir(directory));
  for (int i = 0; i < std::max(shape.kept, shape.going); ++i) {
    if (i < shape.kept) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(directory, "/", Kept(i))));
    }
    if (i < shape.going) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(directory, "/", Going(i))));
    }
  }
  return absl::OkStatus();
}

struct Listing {
  absl::btree_map<std::string, int> times;  // how often each name came
  int calls = 0;                            // those that gave names
};

// Reads the open directory `dir`, which is at `directory`, to its end, with the
// changes of `shape` in `change_in` after its first calls.
absl::StatusOr<Listing> ListAmidChanges(const ListingShape &shape,
                                        const FileDescriptor &dir,
                                        const std::string &directory,
                                        const std::string &change_in) {
  Changes changes(shape, change_in);
  Listing listing;
  std::vector<char> buffer(shape.buffer);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t bytes,
                     BackingGetdents64(dir, buffer.data(), buffer.size()));
    if (bytes == 0) return listing;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buffer).first(static_cast<size_t>(bytes)),
        [&](std::string_view name) { ++listing.times[std::string(name)]; }));
    if (++listing.calls > shape.steps) continue;
    RETURN_IF_ERROR(changes.Step());
    if (shape.drop_caches) RETURN_IF_ERROR(DropCaches(directory));
  }
}

}  // namespace

void ExpectKeptNamesOnce(const ListingShape &shape, const std::string &make_in,
                         const std::string &list_in,
                         const std::string &change_in) {
  SCOPED_TRACE(shape.name);
  std::string made = absl::StrCat(make_in, "/", shape.name);
  std::string listed = absl::StrCat(list_in, "/", shape.name);
  ASSERT_THAT(MakeNames(shape, made), IsOk());
  ASSERT_OK_AND_ASSIGN(size_t size_before, SizeOf(made));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::kCwd, listed, O_RDONLY | O_DIRECTORY));
  // The smallest form of xfs is inside the inode, with no block. A shape that
  // is meant to start there must: one of at most this many names.
  constexpr int kInsideTheInode = 8;
  ASSERT_OK_AND_ASSIGN(struct statfs file_system, BackingFstatfs(dir));
  if (file_system.f_type == XFS_SUPER_MAGIC &&
      shape.kept + shape.going <= kInsideTheInode) {
    EXPECT_LT(size_before, static_cast<size_t>(file_system.f_bsize));
  }

  ASSERT_OK_AND_ASSIGN(
      Listing listing,
      ListAmidChanges(shape, dir, listed,
                      absl::StrCat(change_in, "/", shape.name)));
  // Else no change came between two calls.
  EXPECT_GT(listing.calls, 2);

  std::vector<std::string> missed;
  std::vector<std::string> repeated;
  for (int i = 0; i < shape.kept; ++i) {
    auto it = listing.times.find(Kept(i));
    if (it == listing.times.end()) {
      missed.push_back(Kept(i));
    } else if (it->second > 1) {
      repeated.push_back(Kept(i));
    }
  }
  EXPECT_THAT(missed, testing::IsEmpty());
  EXPECT_THAT(repeated, testing::IsEmpty());

  ASSERT_OK_AND_ASSIGN(size_t size_after, SizeOf(made));
  LOG(INFO) << "FACT listing_under_change." << shape.name
            << " calls=" << listing.calls << " size_before=" << size_before
            << " size_after=" << size_after << " names_seen_twice="
            << absl::c_count_if(listing.times, [](const auto &name) {
                 return name.second > 1;
               });
}

void ExpectKeptNamesOnceInEachShape(const std::string &make_in,
                                    const std::string &list_in,
                                    const std::string &change_in) {
  // chosen: buffers of a few names, so that changes come at many places; the
  // small directories fit an inode (xfs's short form) or a block (ext4), and
  // the large ones have many blocks.
  constexpr size_t kFewNames = 96;
  constexpr size_t kSomeNames = 1024;
  constexpr ListingShape kShapes[] = {
      {.name = "stays_small",
       .kept = 4,
       .going = 4,
       .buffer = kFewNames,
       .steps = 4,
       .gone_a_step = 1,
       .moved_a_step = 1},
      {.name = "grows",
       .kept = 4,
       .going = 4,
       .buffer = kFewNames,
       .steps = 3,
       .made_a_step = 200,
       .gone_a_step = 1,
       .moved_a_step = 1},
      {.name = "grows_slowly",
       .kept = 4,
       .going = 4,
       .buffer = kFewNames,
       .steps = 20,
       .made_a_step = 15,
       .moved_a_step = 1},
      {.name = "grows_cold",
       .kept = 4,
       .going = 4,
       .buffer = kFewNames,
       .steps = 20,
       .made_a_step = 15,
       .moved_a_step = 1,
       .drop_caches = true},
      {.name = "shrinks",
       .kept = 60,
       .going = 1500,
       .buffer = kFewNames,
       .steps = 15,
       .gone_a_step = 100},
      {.name = "shrinks_to_smallest",
       .kept = 6,
       .going = 400,
       .buffer = kFewNames,
       .steps = 8,
       .gone_a_step = 50},
      {.name = "remade",
       .kept = 500,
       .going = 500,
       .buffer = kSomeNames,
       .steps = 30,
       .remade_a_step = 5},
      {.name = "large",
       .kept = 2000,
       .going = 2000,
       .buffer = kSomeNames,
       .steps = 30,
       .made_a_step = 10,
       .gone_a_step = 10,
       .moved_a_step = 10},
      {.name = "large_cold",
       .kept = 1000,
       .going = 1000,
       .buffer = kSomeNames,
       .steps = 25,
       .made_a_step = 10,
       .gone_a_step = 10,
       .moved_a_step = 10,
       .drop_caches = true},
  };
  for (const ListingShape &shape : kShapes) {
    ExpectKeptNamesOnce(shape, make_in, list_in, change_in);
    if (testing::Test::HasFatalFailure()) return;
  }
}

}  // namespace dcfs
