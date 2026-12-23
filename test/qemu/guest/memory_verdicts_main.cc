// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdicts of guest/memory.sh (guest/memory_verdicts.h):
//   memory_verdicts ASAN ENTRIES GREW_KIB LIMIT FRESH FIRST DROPPED SECOND
// ASAN is 1 for a sanitized dcfs. The numbers are the script's measurements
// (MemoryMeasures). It prints the bytes per entry and the TEST lines of
// guest/lib.sh; exit status 1 if one is a FAIL, 2 for a wrong command line.
// Plain stdio: this runs in every guest image.
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/numbers.h"
#include "dcfs/span_of.h"
#include "test/qemu/guest/memory_verdicts.h"

namespace {

constexpr int kUsage = 2;
constexpr int kFailed = 1;
// The program name, then the eight numbers.
constexpr size_t kArgc = 9;
// The places of the numbers, after the program name.
constexpr size_t kAsan = 0;
constexpr size_t kEntries = 1;
constexpr size_t kGrewKib = 2;
constexpr size_t kLimit = 3;
constexpr size_t kFresh = 4;
constexpr size_t kFirst = 5;
constexpr size_t kDropped = 6;
constexpr size_t kSecond = 7;

}  // namespace

int main(int argc, char *argv[]) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  std::vector<int64_t> numbers;
  for (size_t i = 1; i < args.size(); ++i) {
    int64_t number = 0;
    if (!absl::SimpleAtoi(args[i], &number)) break;
    numbers.push_back(number);
  }
  if (args.size() != kArgc || numbers.size() != kArgc - 1 ||
      numbers[kEntries] <= 0) {
    static_cast<void>(std::fprintf(
        stderr,
        "usage: memory_verdicts ASAN ENTRIES GREW_KIB LIMIT FRESH FIRST "
        "DROPPED SECOND\n"));
    return kUsage;
  }
  dcfs::MemoryMeasures measures;
  measures.asan = numbers[kAsan] == 1;
  measures.entries = numbers[kEntries];
  measures.grew_kib = numbers[kGrewKib];
  measures.bytes_per_inode_limit = numbers[kLimit];
  measures.rss_fresh = numbers[kFresh];
  measures.rss_first_half = numbers[kFirst];
  measures.rss_first_dropped = numbers[kDropped];
  measures.rss_second_dropped = numbers[kSecond];
  std::printf(
      "memory.sh: bytes per referenced inode: %lld (find added %lld KiB for "
      "%lld entries)\n",
      static_cast<long long>(dcfs::BytesPerInode(measures)),
      static_cast<long long>(measures.grew_kib),
      static_cast<long long>(measures.entries));
  int status = 0;
  for (const dcfs::MemoryVerdict &verdict : dcfs::MemoryVerdicts(measures)) {
    std::printf("%s", dcfs::FormatVerdict(verdict).c_str());
    if (verdict.kind == dcfs::MemoryVerdict::Kind::kFail) {
      status = kFailed;
    }
  }
  if (std::fflush(stdout) == EOF) return kFailed;
  return status;
}
