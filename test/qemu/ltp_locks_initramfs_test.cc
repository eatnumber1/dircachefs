// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host-side check of the initramfs of //test/qemu:ltp_locks_test_ext4 (F1131).
// Before a guest is booted it walks the built cpio archives -- the genrule
// :ltp_locks_initramfs_cpio unwraps the two cpio.gz files, because nothing on
// this host decompresses one -- and checks what guest/ltp_locks_test.cc would
// otherwise fail on only in the guest: every lock case of the MAP table of
// @fsgauntlet//third_party/ltp:README.md shipped at /test/data, no out-of-scope
// case, the dcfs binary beside them, the runner at /test/run. It also holds the
// guest's allowance to the initramfs boot floor (test/qemu/README.md, "Guest
// memory": 2 x unpacked + compressed + the kernel's reservation), which the
// BUILD names per configuration as LTP_ALLOWANCE_MIB. Nothing here needs root
// or a kernel (docs/rules/style/tests-in-qemu.md).

#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/ltp_case_name.h"

namespace dcfs {
namespace {

// The guest's allowance in MiB: the BUILD defines it from the same constants
// its mem= (plain) and asan_mem= (sanitizers) come from.
#ifndef LTP_ALLOWANCE_MIB
#error "LTP_ALLOWANCE_MIB: the BUILD defines the target's allowance"
#endif

// The kernel's own reservation at 512 MiB of guest RAM (test/qemu/README.md,
// "Guest memory": "42 MiB at 384 and 44 MiB at 512"). The floor below holds
// it from 512 MiB up, where the headroom grows faster than the reservation
// does.
constexpr int64_t kReservationMib = 44;

constexpr int64_t kMib = 1 << 20;

// The guest paths the guest test reads (guest/ltp_locks_test.cc), as the
// cpio entries name them, without the leading '/'.
constexpr std::string_view kDataDir = "test/data";
constexpr std::string_view kRunner = "test/run";
constexpr std::string_view kDaemon = "test/data/dcfs";

// The 29 lock cases F1131 ships, in LTP's name order (the MAP table of
// @fsgauntlet//third_party/ltp:README.md, one row per candidate, read from each
// case's source at the pin's tag 20260930): the POSIX
// (F_SETLK/F_SETLKW/F_GETLK), OFD (F_OFD_*) and flock lock tests, and the lease
// cases (F_SETLEASE/F_GETLEASE): leases are locks -- a conflicting open or a
// truncation breaks one (Linux 6.18.65 fs/locks.c:fcntl_setlease,
// fs/locks.c:__break_lease, fs/open.c:do_dentry_open, fs/open.c:vfs_truncate;
// third_party/linux/BUILD.bazel:vmlinuz is the guest kernel, whose release the
// retained guest capture records).
constexpr std::string_view kLockCases[] = {
    "fcntl05", "fcntl09", "fcntl10", "fcntl11", "fcntl13", "fcntl14",
    "fcntl15", "fcntl16", "fcntl17", "fcntl18", "fcntl19", "fcntl20",
    "fcntl21", "fcntl22", "fcntl23", "fcntl24", "fcntl25", "fcntl26",
    "fcntl27", "fcntl32", "fcntl33", "fcntl34", "fcntl36", "flock01",
    "flock02", "flock03", "flock04", "flock06", "flock07",
};

// The 15 candidates out of scope (the same table): a fcntl case whose
// asserts are not about lock calls (F_DUPFD, F_GETFD/F_SETFD,
// F_GETFL/F_SETFL, F_GETOWN/F_SETOWN, F_SETPIPE_SZ/F_GETPIPE_SZ, F_NOTIFY,
// F_CREATED_QUERY).
constexpr std::string_view kOutOfScopeCases[] = {
    "fcntl01", "fcntl02", "fcntl03", "fcntl04", "fcntl07",
    "fcntl08", "fcntl12", "fcntl29", "fcntl30", "fcntl31",
    "fcntl35", "fcntl37", "fcntl38", "fcntl39", "fcntl40",
};

// The unpacked archive is held twice at boot (README.md, "Guest memory").
constexpr uint64_t kUnpackedCopies = 2;

// The value of the environment variable `name`, which the BUILD's env= sets
// to an input of this target.
std::string Env(std::string_view name) {
  absl::StatusOr<Environment> environment = EnvironmentOfThisProcess();
  if (!environment.ok()) {
    ADD_FAILURE() << environment.status();
    return "";
  }
  std::optional<std::string> value = environment->Get(name);
  if (!value.has_value()) {
    ADD_FAILURE() << name << ": the BUILD must set it in the target's env=";
    return "";
  }
  return *value;
}

// One entry of a newc cpio archive (busybox cpio -o -H newc, what
// make_guest_image writes and the guest's kernel unpacks): its path and the
// size of its contents.
struct Entry {
  std::string name;
  uint64_t size = 0;
};

// What walking an archive found: its entries and the bytes it writes into
// the guest's rootfs tmpfs once unpacked (per entry the 110-byte header, the
// NUL-terminated name and the contents, each padded as the format pads
// them).
struct Archive {
  std::vector<Entry> entries;
  uint64_t unpacked = 0;
};

// Whether the archive holds an entry named `name`.
bool HasEntry(const Archive &archive, std::string_view name) {
  return absl::c_any_of(archive.entries, [&name](const Entry &entry) {
    return entry.name == name;
  });
}

// The newc header: a magic of 6 bytes, then 13 fields of 8 hex digits.
constexpr std::string_view kMagic = "070701";
constexpr size_t kFieldDigits = 8;
constexpr size_t kFields = 13;
constexpr uint64_t kHexBase = 16;
constexpr int kDigitsBeforeLetters = 10;
// Names and contents are padded to 4 bytes.
constexpr uint64_t kPadTo = 4;

// `bytes` in MiB.
double Mib(uint64_t bytes) {
  return static_cast<double>(bytes) / static_cast<double>(kMib);
}

// The 8-hex-digit field at the start of `field`.
uint64_t Hex8(std::string_view field) {
  uint64_t value = 0;
  for (char character : field.substr(0, kFieldDigits)) {
    auto c = static_cast<unsigned char>(character);
    uint64_t digit =
        absl::ascii_isdigit(c)
            ? uint64_t{c} - '0'
            : (uint64_t{static_cast<unsigned char>(absl::ascii_tolower(c))} -
               'a') +
                  kDigitsBeforeLetters;
    value = (value * kHexBase) + digit;
  }
  return value;
}

// Walks the newc archive at `path`, header by header, skipping every entry's
// contents: the check needs the names and the sizes, not the bytes. A byte
// that is not an entry fails the test and ends the walk: a half-parsed
// archive would otherwise silently miss files.
Archive WalkArchive(std::string_view path) {
  Archive archive;
  std::ifstream in(std::string(path), std::ios::binary);
  if (!in) {
    ADD_FAILURE() << path << ": cannot read it";
    return archive;
  }
  // The 6-byte magic, then 13 fields of 8 hex digits; the name follows, then
  // the contents.
  constexpr size_t kHeaderBytes = kMagic.size() + (kFieldDigits * kFields);
  constexpr size_t kNamesizeField = 11;
  constexpr size_t kSizeField = 6;
  uint64_t offset = 0;
  while (true) {
    char header[kHeaderBytes];
    in.read(header, sizeof(header));
    if (in.gcount() == 0) break;  // the end of the archive, trailer passed
    if (in.gcount() != sizeof(header) ||
        std::string_view(header, kMagic.size()) != kMagic) {
      ADD_FAILURE() << path << ": no cpio entry at byte " << offset;
      return archive;
    }
    uint64_t namesize =
        Hex8(std::string_view(header, sizeof(header))
                 .substr(kMagic.size() + (kFieldDigits * kNamesizeField)));
    uint64_t size =
        Hex8(std::string_view(header, sizeof(header))
                 .substr(kMagic.size() + (kFieldDigits * kSizeField)));
    std::string name(namesize - 1, '\0');
    in.read(name.data(), static_cast<std::streamsize>(namesize));
    if (in.gcount() != static_cast<std::streamsize>(namesize)) {
      ADD_FAILURE() << path << ": the name of the entry at byte " << offset
                    << " is cut off";
      return archive;
    }
    // The 4-byte padding the format puts after the name and after the
    // contents: the next entry starts after both, and the entry's own bytes
    // are what it costs the guest's rootfs tmpfs. The stream is at the name's
    // end; the seek skips its padding, the contents and theirs.
    uint64_t name_start = offset + kHeaderBytes;
    uint64_t name_end = name_start + namesize;
    uint64_t data_start = name_end + (-name_end % kPadTo);
    uint64_t next = data_start + size + (-(data_start + size) % kPadTo);
    archive.entries.push_back({.name = name, .size = size});
    archive.unpacked += next - offset;
    in.seekg(static_cast<std::streamoff>(next - name_end), std::ios::cur);
    offset = next;
  }
  return archive;
}

// The size of the file at `path` (the compressed size of a cpio.gz).
uint64_t FileSize(std::string_view path) {
  struct stat st = {};
  if (::stat(std::string(path).c_str(), &st) != 0) {
    ADD_FAILURE() << path << ": cannot stat it";
    return 0;
  }
  return static_cast<uint64_t>(st.st_size);
}

TEST(LtpLocksInitramfs, OnlyLockCasesShipBesideTheDaemon) {
  Archive initramfs = WalkArchive(Env("LTP_INITRAMFS_CPIO"));
  std::vector<std::string> missing;
  for (std::string_view case_name : kLockCases) {
    if (!HasEntry(initramfs, absl::StrCat(kDataDir, "/", case_name))) {
      missing.emplace_back(case_name);
    }
  }
  EXPECT_EQ(missing, std::vector<std::string>())
      << "not shipped into " << kDataDir
      << "; the BUILD must put every lock case of the MAP table in the "
         "qemu_cc_test data=";
  std::vector<std::string> out_of_scope;
  for (std::string_view case_name : kOutOfScopeCases) {
    if (HasEntry(initramfs, absl::StrCat(kDataDir, "/", case_name))) {
      out_of_scope.emplace_back(case_name);
    }
  }
  EXPECT_EQ(out_of_scope, std::vector<std::string>())
      << "shipped into " << kDataDir
      << " although out of scope (the MAP table of third_party/ltp/README.md): "
         "a fcntl case whose asserts are not about lock calls";
  std::vector<std::string> stray;
  for (const Entry &entry : initramfs.entries) {
    std::string_view name = entry.name;
    if (absl::ConsumePrefix(&name, absl::StrCat(kDataDir, "/")) &&
        IsLtpCaseName(name) && !absl::c_contains(kLockCases, name) &&
        !absl::c_contains(kOutOfScopeCases, name)) {
      stray.push_back(entry.name);
    }
  }
  EXPECT_EQ(stray, std::vector<std::string>())
      << "shipped into " << kDataDir
      << " but neither a lock case nor a listed out-of-scope case of the MAP "
         "table";
  EXPECT_TRUE(HasEntry(initramfs, kDaemon))
      << "the daemon is not at " << kDaemon;
}

TEST(LtpLocksInitramfs, TheRunnerIsTheTestBinary) {
  EXPECT_TRUE(HasEntry(WalkArchive(Env("LTP_INITRAMFS_CPIO")), kRunner))
      << "no " << kRunner << " in the initramfs";
}

TEST(LtpLocksInitramfs, TheBootFloorFitsTheAllowance) {
  // test/qemu/README.md, "Guest memory": 2 x unpacked + compressed + the
  // kernel's reservation must fit in -m before the guest has run a command;
  // the unpacked size is the initramfs's and the modules archive's together,
  // the compressed size the size of their cpio.gz files.
  Archive initramfs = WalkArchive(Env("LTP_INITRAMFS_CPIO"));
  Archive modules = WalkArchive(Env("LTP_MODULES_CPIO"));
  uint64_t unpacked = initramfs.unpacked + modules.unpacked;
  uint64_t compressed =
      FileSize(Env("LTP_INITRAMFS_GZ")) + FileSize(Env("LTP_MODULES_GZ"));
  double floor_mib =
      Mib((kUnpackedCopies * unpacked) + compressed) + kReservationMib;
  absl::PrintF(
      "ltp-initramfs: unpacked=%.1fMiB (initramfs %.1f + modules %.1f) "
      "compressed=%.1fMiB floor=%.1fMiB allowance=%dMiB\n",
      Mib(unpacked), Mib(initramfs.unpacked), Mib(modules.unpacked),
      Mib(compressed), floor_mib, LTP_ALLOWANCE_MIB);
  EXPECT_LE(floor_mib, static_cast<double>(LTP_ALLOWANCE_MIB))
      << "the initramfs boot floor of the LTP locks guest is above its mem= "
         "allowance (test/qemu/README.md, \"Guest memory\"); raise "
         "LTP_LOCKS_MEM (or LTP_LOCKS_ASAN_MEM under the sanitizers)";
}

}  // namespace
}  // namespace dcfs
