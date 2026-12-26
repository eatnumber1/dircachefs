// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// crux-llvm harness for the answer to READDIR, and with PLUS to READDIRPLUS: an
// entry appended by DirentWriter to a buffer of any size up to what two entries
// take, first or after another. Its name has up to NAME_MAX_LEN bytes: every
// length of the padding, and none. (With names of up to 255 bytes, their length
// a formula and a check for each byte, crux did not finish in its 900 s.) An
// entry is appended exactly where it fits;
// what is appended is a record as fs/fuse/readdir.c:parse_dirfile and
// parse_dirplusfile step over it (Linux v6.12, v6.18 and v7.3-rc7), the name
// whole and what pads it zero; and no byte after the last record is touched.
// What is trusted, main() says.
#include <linux/fuse.h>
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <span>
#include <string_view>

#include "bedrock/span_of.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/harness_common.h"
#ifdef PLUS
#include <sys/types.h>

#include <utility>

#include "absl/time/time.h"
#endif

namespace dcfs {
namespace {

constexpr int kTypeShift = 12;  // of S_IFMT, to a DT_ value
constexpr uint32_t kTypes = 15;
#ifdef PLUS
constexpr size_t kBeforeDirent = sizeof(fuse_entry_out);
#else
constexpr size_t kBeforeDirent = 0;
#endif
constexpr size_t kBeforeName = kBeforeDirent + FUSE_NAME_OFFSET;
constexpr size_t kLongestRecord = FUSE_DIRENT_ALIGN(kBeforeName + NAME_MAX_LEN);
constexpr size_t kBuffer = 2 * kLongestRecord;
// Of the entry before it: one byte, so that its record is mostly padding.
constexpr size_t kFirstLength = 1;

// Any value from 0 to `most`.
size_t AnySize(std::string_view what, size_t most) {
  auto size = static_cast<size_t>(CrucibleInt64(what.data()));
  Assume(size <= most);
  return size;
}

// Any length up to `most`, each on a path of the proof of its own, on which it
// is a number: the tool would take long over a record whose length is a
// formula.
size_t EachLength(size_t most) {
  size_t length = 0;
  while (length < most && (CrucibleInt8("longer") & 1) != 0) ++length;
  return length;
}

#ifdef PLUS
uint32_t Any32(std::string_view what) {
  return static_cast<uint32_t>(CrucibleInt64(what.data()));
}

constexpr size_t kLargestNanoseconds = 999'999'999;

timespec AnyTime() {
  return {.tv_sec = CrucibleInt64("seconds"),
          .tv_nsec = static_cast<int64_t>(
              AnySize("nanoseconds", kLargestNanoseconds))};
}

// All that the wire has of an object's attributes, each of any value its field
// there takes: a device number, a link count and a block size of 32 bits.
struct stat AnyAttributes() {
  struct stat st = {};
  st.st_ino = static_cast<ino_t>(CrucibleInt64("ino"));
  st.st_mode = Any32("mode");
  st.st_nlink = Any32("nlink");
  st.st_uid = Any32("uid");
  st.st_gid = Any32("gid");
  st.st_rdev = Any32("rdev");
  st.st_size = CrucibleInt64("size");
  st.st_blksize = Any32("blksize");
  st.st_blocks = CrucibleInt64("blocks");
  st.st_atim = AnyTime();
  st.st_mtim = AnyTime();
  st.st_ctim = AnyTime();
  return st;
}

// Two timeouts, which differ in their seconds and in their nanoseconds. What
// the wire has of any is ToWireTimeout's.
constexpr absl::Duration kEntryTimeout = absl::Nanoseconds(2'000'000'003);
constexpr absl::Duration kAttrTimeout = absl::Nanoseconds(5'000'000'007);

void CheckTimeout(uint64_t seconds, uint32_t nanoseconds, absl::Duration want) {
  Check(absl::Seconds(static_cast<int64_t>(seconds)) +
                absl::Nanoseconds(static_cast<int64_t>(nanoseconds)) ==
            want,
        "timeout");
}

void CheckTime(uint64_t seconds, uint32_t nanoseconds, const timespec &want) {
  Check(seconds == static_cast<uint64_t>(want.tv_sec), "seconds");
  Check(std::cmp_equal(nanoseconds, want.tv_nsec), "nanoseconds");
}

// (A check for each field: the tool takes both ways of each && of one.)
void CheckAttributes(const fuse_attr &attr, const struct stat &want) {
  Check(attr.ino == want.st_ino, "attr-ino");
  Check(attr.mode == want.st_mode, "mode");
  Check(attr.nlink == want.st_nlink, "nlink");
  Check(attr.uid == want.st_uid, "uid");
  Check(attr.gid == want.st_gid, "gid");
  Check(attr.rdev == want.st_rdev, "rdev");
  Check(attr.size == static_cast<uint64_t>(want.st_size), "size");
  Check(std::cmp_equal(attr.blksize, want.st_blksize), "blksize");
  Check(attr.blocks == static_cast<uint64_t>(want.st_blocks), "blocks");
  Check(attr.flags == 0, "flags");
  CheckTime(attr.atime, attr.atimensec, want.st_atim);
  CheckTime(attr.mtime, attr.mtimensec, want.st_mtim);
  CheckTime(attr.ctime, attr.ctimensec, want.st_ctim);
}
#endif

struct Entry {
  size_t length = 0;
  Symbolic<NAME_MAX_LEN> bytes;
  uint64_t next = static_cast<uint64_t>(CrucibleInt64("next"));
#ifdef PLUS
  uint64_t nodeid = static_cast<uint64_t>(CrucibleInt64("nodeid"));
  uint64_t generation = static_cast<uint64_t>(CrucibleInt64("generation"));
  struct stat attributes = AnyAttributes();
  uint64_t ino = attributes.st_ino;
  mode_t mode = attributes.st_mode;
#else
  uint64_t ino = static_cast<uint64_t>(CrucibleInt64("ino"));
  mode_t mode = static_cast<mode_t>(CrucibleInt64("mode"));
#endif

  std::string_view name() const { return {bytes.bytes.data(), length}; }
  size_t record() const { return FUSE_DIRENT_ALIGN(kBeforeName + length); }

  bool AppendTo(DirentWriter &writer) const {
#ifdef PLUS
    return writer.AddPlus(name(),
                          {.nodeid = nodeid,
                           .generation = generation,
                           .attr = attributes,
                           .entry_timeout = kEntryTimeout,
                           .attr_timeout = kAttrTimeout},
                          next);
#else
    return writer.Add(name(), ino, mode, next);
#endif
  }

  // `record` is this entry, as the kernel reads one.
  void CheckRecord(std::span<const char> record) const {
#ifdef PLUS
    auto entry = Load<fuse_entry_out>(record);
    Check(entry.nodeid == nodeid, "nodeid");
    Check(entry.generation == generation, "generation");
    CheckTimeout(entry.entry_valid, entry.entry_valid_nsec, kEntryTimeout);
    CheckTimeout(entry.attr_valid, entry.attr_valid_nsec, kAttrTimeout);
    CheckAttributes(entry.attr, attributes);
#endif
    auto dirent = Load<fuse_dirent>(record.subspan(kBeforeDirent));
    Check(dirent.ino == ino, "ino");
    Check(dirent.off == next, "off");
    Check(dirent.namelen == length, "namelen");
    Check(dirent.type == ((mode >> kTypeShift) & kTypes), "type");
    std::span<const char> after = record.subspan(kBeforeName);
    bool whole = true;
    for (size_t i = 0; i < after.size(); ++i) {
      whole &= after[i] == (i < length ? name()[i] : '\0');
    }
    Check(whole, "name-and-padding");
  }
};

}  // namespace
}  // namespace dcfs

int main() {
  using dcfs::kBuffer;
  // Trusted, not proved: that the names are the backing's (none empty, with a
  // slash or a NUL in it), and that FuseRequest sends the first size() bytes.
  dcfs::Entry first{
      .length = dcfs::kFirstLength,
      .bytes = {},
#ifdef PLUS
      .attributes = {},  // for the tool's time
#endif
  };
  dcfs::Entry second{.length = dcfs::EachLength(NAME_MAX_LEN), .bytes = {}};
  dcfs::Symbolic<kBuffer> buffer;
  std::array<char, kBuffer> before = buffer.bytes;
  size_t room = dcfs::AnySize("room", kBuffer);
  std::span<char> out = std::span<char>(buffer.bytes).first(room);
  dcfs::DirentWriter writer(out);

  bool wants_first = (dcfs::CrucibleInt8("wants_first") & 1) != 0;
  bool has_first = wants_first && first.AppendTo(writer);
  dcfs::Check(has_first == (wants_first && first.record() <= room),
              "first-fits");
  size_t used = has_first ? first.record() : 0;
  dcfs::Check(writer.size() == used, "first-size");
  bool has_second = second.AppendTo(writer);
  dcfs::Check(has_second == (second.record() <= room - used), "second-fits");

  if (has_first) first.CheckRecord(out.first(first.record()));
  if (has_second) second.CheckRecord(out.subspan(used, second.record()));
  used += has_second ? second.record() : 0;
  dcfs::Check(writer.size() == used, "size");
  bool untouched = true;
  for (size_t i = used; i < kBuffer; ++i) {
    untouched &= buffer.bytes[i] == before[i];
  }
  dcfs::Check(untouched, "beyond-the-last");
  // The longest name after another entry: a find on one path, since the tool
  // takes long over each.
  [[maybe_unused]] bool longest_second =
      has_first && second.length == NAME_MAX_LEN;
#ifdef VACUITY_ACCEPT
  dcfs::Check(!longest_second || !has_second, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  dcfs::Check(!longest_second || has_second, "vacuity-refuse");
#endif
  return 0;
}
