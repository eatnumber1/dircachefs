// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/flags.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// Removes `--name=value` flags this file owns from argv; true if `name`
// matched.
bool TakeFlag(std::string_view arg, std::string_view name, std::string *value) {
  if (!absl::ConsumePrefix(&arg, "--") || !absl::ConsumePrefix(&arg, name)) {
    return false;
  }
  // `arg` is what follows "--name".
  if (absl::ConsumePrefix(&arg, "=")) {
    *value = arg;
    return true;
  }
  if (arg.empty()) {
    value->clear();
    return true;
  }
  return false;
}

// The `--name=value` flags that hold text.
bool TakeTextFlag(BenchConfig &config, std::string_view arg) {
  std::string v;
  if (TakeFlag(arg, "dcfs", &v)) {
    config.dcfs = v;
  } else if (TakeFlag(arg, "src", &v)) {
    config.src = v;
  } else if (TakeFlag(arg, "slow_src", &v)) {
    config.slow_src = v;
  } else if (TakeFlag(arg, "mnt_dir", &v)) {
    config.mnt_dir = v;
  } else if (TakeFlag(arg, "cache_dir", &v)) {
    config.cache_dir = v;
  } else if (TakeFlag(arg, "dcfs_flags", &v)) {
    config.dcfs_flags = absl::StrSplit(v, ',', absl::SkipEmpty());
  } else if (TakeFlag(arg, "smoke", &v)) {
    config.smoke = true;
  } else {
    return false;
  }
  return true;
}

// The `--name=N` flags that hold a number.
BenchFlag TakeNumberFlag(BenchConfig &config, std::string_view arg) {
  struct NumberFlag {
    std::string_view name;
    uint64_t *field;
  };
  NumberFlag flags[] = {{.name = "entries", .field = &config.entries},
                        {.name = "slow_entries", .field = &config.slow_entries},
                        {.name = "big", .field = &config.big},
                        {.name = "dirty", .field = &config.dirty}};
  for (const NumberFlag &flag : flags) {
    std::string v;
    if (!TakeFlag(arg, flag.name, &v)) continue;
    return ReadNumber(absl::StrCat("--", flag.name), v, flag.field)
               ? BenchFlag::kTaken
               : BenchFlag::kBad;
  }
  return BenchFlag::kNotOurs;
}

}  // namespace

BenchFlag TakeBenchFlag(BenchConfig &config, std::string_view arg) {
  if (TakeTextFlag(config, arg)) return BenchFlag::kTaken;
  return TakeNumberFlag(config, arg);
}

}  // namespace dcfs
