// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/memory_verdicts.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"

namespace dcfs::testonly {
namespace {

using Kind = MemoryVerdict::Kind;

// chosen: a find over N entries must add more than N/100 KiB (about ten
// bytes an entry), or the test measures nothing.
constexpr int64_t kEntriesPerGrowthKib = 100;
constexpr int64_t kBytesPerKib = 1024;

MemoryVerdict Pass(std::string_view name) {
  return {.name = std::string(name), .kind = Kind::kPass, .reason = ""};
}
MemoryVerdict Fail(std::string_view name, std::string reason) {
  return {.name = std::string(name),
          .kind = Kind::kFail,
          .reason = std::move(reason)};
}
MemoryVerdict Skip(std::string_view name, std::string reason) {
  return {.name = std::string(name),
          .kind = Kind::kSkip,
          .reason = std::move(reason)};
}

MemoryVerdict FindGrowsRss(const MemoryMeasures &m) {
  if (m.grew_kib > m.entries / kEntriesPerGrowthKib) {
    return Pass("find-grows-rss");
  }
  return Fail("find-grows-rss",
              absl::StrCat("RSS grew only ", m.grew_kib, " KiB over ",
                           m.entries, " entries"));
}

MemoryVerdict BytesPerInodeVerdict(const MemoryMeasures &m) {
  int64_t bytes = BytesPerInode(m);
  if (m.asan) {
    return Skip("bytes-per-inode",
                absl::StrCat("ASan: ", bytes,
                             " bytes per entry depends on the sanitizer's "
                             "allocator, not asserted"));
  }
  if (bytes <= m.bytes_per_inode_limit) return Pass("bytes-per-inode");
  return Fail("bytes-per-inode", absl::StrCat(bytes, " bytes per entry (limit ",
                                              m.bytes_per_inode_limit, ")"));
}

// Everything the second half adds on top of the first drop is sqlite page
// cache and allocator noise; if FORGET left entries in the map the second
// half would add its own, about what the first half added. Half of that
// growth is the limit.
//
// Under ASan the bound is not asserted. The allocator hands memory back in
// steps, so the two growths are artifacts of its size classes: in about
// twenty ASan runs the first half added 5968 to 6288 KiB and the second
// half 608 to 3852 KiB, and the half bound (about 3000) failed three of
// them; ten plain runs added 544 or 548 KiB every time.
MemoryVerdict SecondTree(const MemoryMeasures &m) {
  int64_t first_growth = m.rss_first_half - m.rss_fresh;
  int64_t second_growth = m.rss_second_dropped - m.rss_first_dropped;
  if (m.asan) {
    return Skip("second-tree",
                absl::StrCat("ASan: the first half added ", first_growth,
                             " KiB and the second ", second_growth,
                             " KiB, in the allocator's steps, not asserted"));
  }
  if (second_growth * 2 <= first_growth) return Pass("second-tree");
  return Fail("second-tree",
              absl::StrCat("second half added ", second_growth,
                           " KiB after the first drop; the first half added ",
                           first_growth,
                           " KiB (limit: half): FORGET does not release "
                           "per-inode state"));
}

}  // namespace

int64_t BytesPerInode(const MemoryMeasures &measures) {
  return measures.grew_kib * kBytesPerKib / measures.entries;
}

std::vector<MemoryVerdict> MemoryVerdicts(const MemoryMeasures &measures) {
  return {FindGrowsRss(measures), BytesPerInodeVerdict(measures),
          SecondTree(measures)};
}

std::string FormatVerdict(const MemoryVerdict &verdict) {
  switch (verdict.kind) {
    case Kind::kPass:
      return absl::StrCat("TEST ", verdict.name, " PASS\n");
    case Kind::kFail:
      return absl::StrCat("TEST ", verdict.name, " FAIL (", verdict.reason,
                          ")\n");
    case Kind::kSkip:
      return absl::StrCat("TEST ", verdict.name, " SKIP (", verdict.reason,
                          ")\n");
  }
  return "";
}

}  // namespace dcfs::testonly
