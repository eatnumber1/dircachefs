// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/io_counts.h"

#include <sys/types.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_format.h"
#include "dcfs/testonly/io_counts_internal.h"

namespace dcfs {
namespace {

struct Atomic {
  std::atomic<int64_t> read_calls{0};
  std::atomic<int64_t> read_bytes{0};
  std::atomic<int64_t> write_calls{0};
  std::atomic<int64_t> write_bytes{0};
  std::atomic<int64_t> sync_calls{0};
  std::atomic<int64_t> resize_calls{0};
};

Atomic g_cache;
Atomic g_backing;
thread_local int g_muted = 0;

void Add(Atomic &counts, std::atomic<int64_t> Atomic::*calls,
         std::atomic<int64_t> Atomic::*bytes, int64_t n) {
  (counts.*calls).fetch_add(1, std::memory_order_relaxed);
  if (bytes != nullptr) {
    (counts.*bytes).fetch_add(n, std::memory_order_relaxed);
  }
}

IoClassCounts Load(const Atomic &counts) {
  return {.read_calls = counts.read_calls.load(),
          .read_bytes = counts.read_bytes.load(),
          .write_calls = counts.write_calls.load(),
          .write_bytes = counts.write_bytes.load(),
          .sync_calls = counts.sync_calls.load(),
          .resize_calls = counts.resize_calls.load()};
}

void Append(std::string *text, std::string_view name, const IoClassCounts &c) {
  absl::StrAppendFormat(text,
                        "io.%s.read_calls %d\nio.%s.read_bytes %d\n"
                        "io.%s.write_calls %d\nio.%s.write_bytes %d\n"
                        "io.%s.sync_calls %d\nio.%s.resize_calls %d\n",
                        name, c.read_calls, name, c.read_bytes, name,
                        c.write_calls, name, c.write_bytes, name, c.sync_calls,
                        name, c.resize_calls);
}

}  // namespace

void IoCountBackingRead(ssize_t n) {
  if (n >= 0 && g_muted == 0) {
    Add(g_backing, &Atomic::read_calls, &Atomic::read_bytes, n);
  }
}

void IoCountBackingWrite(ssize_t n) {
  if (n >= 0 && g_muted == 0) {
    Add(g_backing, &Atomic::write_calls, &Atomic::write_bytes, n);
  }
}

void IoCountBackingSync(int result) {
  if (result == 0 && g_muted == 0) {
    Add(g_backing, &Atomic::sync_calls, nullptr, 0);
  }
}

void IoCountBackingResize(int result) {
  if (result == 0 && g_muted == 0) {
    Add(g_backing, &Atomic::resize_calls, nullptr, 0);
  }
}

void IoCountCacheRead(int64_t bytes) {
  Add(g_cache, &Atomic::read_calls, &Atomic::read_bytes, bytes);
}

void IoCountCacheWrite(int64_t bytes) {
  Add(g_cache, &Atomic::write_calls, &Atomic::write_bytes, bytes);
}

void IoCountCacheSync() { Add(g_cache, &Atomic::sync_calls, nullptr, 0); }

void IoCountCacheResize() { Add(g_cache, &Atomic::resize_calls, nullptr, 0); }

IoCounts IoCountsNow() {
  return {.cache = Load(g_cache), .backing = Load(g_backing)};
}

std::string IoCountsText() {
  IoCounts now = IoCountsNow();
  std::string text;
  Append(&text, "cache", now.cache);
  Append(&text, "backing", now.backing);
  return text;
}

IoCountsMute::IoCountsMute() { ++g_muted; }
IoCountsMute::~IoCountsMute() { --g_muted; }

}  // namespace dcfs
