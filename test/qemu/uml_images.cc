// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_images.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {
namespace {

// The mode of an image: read and write to the owner, read to everyone else
// (what 0644 spells).
constexpr mode_t kImageMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;

// How much of a data range is copied at once.
constexpr std::size_t kCopyChunkBytes = std::size_t{1} << 20;

// FNV-1a's parameters (the 64-bit prime of the algorithm's specification),
// and the two bases of the halves of a UUID: the specification's offset basis
// and its halves swapped.
constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;
constexpr std::uint64_t kBasisHigh = 0xcbf29ce484222325ULL;
constexpr std::uint64_t kBasisLow = 0x84222325cbf29ce4ULL;

// A UUID's text: 32 hex digits in groups of these sizes, joined by dashes
// (RFC 9562, section 4). The digit that holds the version, and the one whose
// top two bits are the variant.
constexpr std::array<std::size_t, 5> kUuidGroups = {8, 4, 4, 4, 12};
constexpr std::size_t kVersionDigit = 12;
constexpr std::size_t kVariantDigit = 16;
constexpr char kVersion4 = '4';
// The variant digits 8, 9, a and b: binary 10xx.
constexpr std::string_view kVariantDigits = "89ab";
constexpr std::uint64_t kVariantMask = 3;

// FNV-1a over `text` from `basis`: the same on every run and machine, unlike
// absl::Hash, which is salted per process.
std::uint64_t Fnv1a(std::string_view text, std::uint64_t basis) {
  std::uint64_t hash = basis;
  for (char byte : text) {
    hash ^= static_cast<unsigned char>(byte);
    hash *= kFnvPrime;
  }
  return hash;
}

// The environment's "NAME=value" entries as (name, value) pairs, `extra`
// set over them.
std::vector<std::pair<std::string, std::string>> Variables(
    const UmlEnvironment &environment,
    const std::vector<std::pair<std::string, std::string>> &extra) {
  std::vector<std::pair<std::string, std::string>> variables;
  for (const std::string &entry : environment) {
    std::size_t equals = entry.find('=');
    if (equals == std::string::npos) continue;
    variables.emplace_back(entry.substr(0, equals), entry.substr(equals + 1));
  }
  for (const auto &[name, value] : extra) {
    auto existing = absl::c_find_if(variables, [&name](const auto &variable) {
      return variable.first == name;
    });
    if (existing != variables.end()) {
      existing->second = value;
    } else {
      variables.emplace_back(name, value);
    }
  }
  return variables;
}

// Runs `argv` with `extra` set in `environment`; "" for exit 0, else why not.
std::string Run(const std::vector<std::string> &argv,
                const UmlEnvironment &environment,
                const std::vector<std::pair<std::string, std::string>> &extra) {
  std::vector<std::pair<std::string, std::string>> variables =
      Variables(environment, extra);
  absl::StatusOr<ProgramRun> run =
      RunProgram(argv[0], argv, Capture::kNothing,
                 {.environment = variables, .replace_environment = true});
  if (!run.ok()) {
    return absl::StrCat("cannot run ", argv[0], ": ", run.status().ToString());
  }
  if (!WIFEXITED(run->wait_status) || WEXITSTATUS(run->wait_status) != 0) {
    return absl::StrCat(argv[0], " failed (wait status ", run->wait_status,
                        ")");
  }
  return "";
}

// Makes `path` a sparse file of `bytes`; "" or why not.
std::string MakeSparseFile(const std::string &path, std::uint64_t bytes) {
  absl::StatusOr<FileDescriptor> file = BackingOpenat(
      DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, kImageMode);
  absl::Status sized = file.ok()
                           ? BackingFtruncate(*file, static_cast<off_t>(bytes))
                           : file.status();
  if (!sized.ok()) {
    return absl::StrCat("cannot make ", path, ": ", sized.ToString());
  }
  return "";
}

// Copies [begin, end) of `in` to the same place in `out`.
absl::Status CopyRange(const FileDescriptor &in, const FileDescriptor &out,
                       off_t begin, off_t end) {
  for (off_t position = begin; position < end;) {
    size_t length =
        std::min<size_t>(kCopyChunkBytes, static_cast<size_t>(end - position));
    absl::StatusOr<size_t> copied =
        BackingCopyFileRange(in, position, out, position, length, 0);
    if (!copied.ok()) return copied.status();
    if (*copied == 0) break;
    position += static_cast<off_t>(*copied);
  }
  return absl::OkStatus();
}

// The next range of data of `in` at or after `at` as {begin, end}, or the
// status ENXIO maps to when there is none.
absl::StatusOr<std::pair<off_t, off_t>> NextData(const FileDescriptor &in,
                                                 off_t at) {
  absl::StatusOr<off_t> data = BackingLseek(in, at, kSeekData);
  if (!data.ok()) return data.status();
  absl::StatusOr<off_t> hole = BackingLseek(in, *data, kSeekHole);
  if (!hole.ok()) return hole.status();
  return std::make_pair(*data, *hole);
}

}  // namespace

void UmlSetEnvironment(UmlEnvironment *environment, std::string_view name,
                       std::string_view value) {
  std::string prefix = absl::StrCat(name, "=");
  std::string entry = absl::StrCat(prefix, value);
  for (std::string &existing : *environment) {
    if (existing.starts_with(prefix)) {
      existing = entry;
      return;
    }
  }
  environment->push_back(entry);
}

std::string UmlSeededUuid(std::string_view seed, char disk_letter,
                          std::string_view purpose) {
  std::string text =
      absl::StrCat(seed, "/", std::string(1, disk_letter), "/", purpose);
  std::uint64_t low = Fnv1a(text, kBasisLow);
  std::string digits =
      absl::StrFormat("%016x%016x", Fnv1a(text, kBasisHigh), low);
  digits[kVersionDigit] = kVersion4;
  digits[kVariantDigit] = kVariantDigits[low & kVariantMask];
  std::string uuid;
  std::size_t at = 0;
  for (std::size_t size : kUuidGroups) {
    absl::StrAppend(&uuid, uuid.empty() ? "" : "-", digits.substr(at, size));
    at += size;
  }
  return uuid;
}

std::vector<std::string> UmlExt4Pins(std::string_view seed, char disk_letter) {
  if (seed.empty()) return {};
  return {"-U", UmlSeededUuid(seed, disk_letter, "uuid"), "-E",
          absl::StrCat("hash_seed=",
                       UmlSeededUuid(seed, disk_letter, "hash_seed"))};
}

std::string UmlMakeImage(const UmlMkfsTools &tools,
                         const UmlEnvironment &environment, const UmlDisk &disk,
                         const std::string &path, std::string_view seed) {
  std::string made = MakeSparseFile(path, disk.bytes);
  if (!made.empty()) return made;
  // "raw": the sparse file as it is, which no init mounts.
  if (disk.fstype == "raw") return "";
  if (disk.fstype == "ext4") {
    std::vector<std::string> argv = {tools.mke2fs, "-q", "-F", "-t", "ext4"};
    std::vector<std::string> pins = UmlExt4Pins(seed, disk.letter);
    argv.insert(argv.end(), pins.begin(), pins.end());
    argv.insert(argv.end(), disk.mkfs_options.begin(), disk.mkfs_options.end());
    argv.push_back(path);
    std::vector<std::pair<std::string, std::string>> extra = {
        {"MKE2FS_CONFIG", tools.mke2fs_conf}};
    if (!seed.empty()) {
      extra.emplace_back("E2FSPROGS_FAKE_TIME", std::string(kUmlExt4FakeTime));
    }
    return Run(argv, environment, extra);
  }
  if (disk.fstype == "btrfs") {
    return Run({tools.mkfs_btrfs, "-q", "-f", path}, environment, {});
  }
  if (std::string refusal = XfsOptionsRefusal(disk, tools.mkfs_xfs_options);
      !refusal.empty()) {
    return refusal;
  }
  if (disk.fstype == "xfs") {
    // --mkfs-xfs-options (xfs_mkfs_options.bzl): the features xfsprogs 7.0
    // made by default and 6.13 (trixie) does not (run-qemu.sh makes the same
    // file system).
    std::vector<std::string> argv = {tools.mkfs_xfs, "-q", "-f"};
    for (std::string_view word :
         absl::StrSplit(tools.mkfs_xfs_options, ',', absl::SkipEmpty())) {
      argv.emplace_back(word);
    }
    argv.push_back(path);
    return Run(argv, environment, {});
  }
  return absl::StrCat("unknown fstype '", disk.fstype, "'");
}

std::string UmlCopySparseImage(const std::string &from, const std::string &to) {
  auto fail = [&](std::string_view what, const absl::Status &status) {
    return absl::StrCat("cannot copy the image ", from, " to ", to, ": ", what,
                        ": ", status.ToString());
  };
  absl::StatusOr<FileDescriptor> in =
      BackingOpenat(DirFd::Cwd(), from, O_RDONLY);
  if (!in.ok()) return fail("open the source", in.status());
  absl::StatusOr<FileDescriptor> out =
      BackingOpenat(DirFd::Cwd(), to, O_WRONLY | O_CREAT | O_TRUNC, kImageMode);
  if (!out.ok()) return fail("create the copy", out.status());
  absl::StatusOr<struct stat> info = BackingFstat(*in);
  if (!info.ok()) return fail("stat the source", info.status());
  if (absl::Status sized = BackingFtruncate(*out, info->st_size); !sized.ok()) {
    return fail("size the copy", sized);
  }
  off_t at = 0;
  for (;;) {
    absl::StatusOr<std::pair<off_t, off_t>> range = NextData(*in, at);
    // ENXIO: no data at or after `at`, the end of the walk.
    if (!range.ok() && StatusToErrno(range.status()) == ENXIO) break;
    if (!range.ok()) return fail("find data", range.status());
    if (absl::Status copied = CopyRange(*in, *out, range->first, range->second);
        !copied.ok()) {
      return fail("copy a range", copied);
    }
    at = range->second;
  }
  if (absl::Status closed = out->Close(); !closed.ok()) {
    return fail("close the copy", closed);
  }
  return "";
}

}  // namespace dcfs
