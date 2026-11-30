// SPDX-License-Identifier: MIT
// Host-side check of the initramfs of //test/qemu:ltp_locks_test_ext4
// (F1131). Before a guest is booted it walks the built cpio archives -- the
// genrule :ltp_locks_initramfs_cpio unwraps the two cpio.gz files, because
// nothing on this host decompresses one -- and checks what
// guest/ltp_locks_test.cc would otherwise fail on only in the guest: every
// case of the BUILD's LTP_LOCK_TESTS shipped at /test/data, the dcfs binary
// beside it, the runner at /test/run. It also holds the guest's allowance to
// the initramfs boot floor (test/qemu/README.md, "Guest memory": 2 x
// unpacked + compressed + the kernel's reservation), which the BUILD names
// per configuration as LTP_ALLOWANCE_MIB. Nothing here needs root or a
// kernel (docs/rules/style/tests-in-qemu.md).

#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "gtest/gtest.h"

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

// A case binary's name, as guest/ltp_locks_test.cc IsCaseName reads it and
// third_party/ltp/BUILD.ltp names the candidates: "fcntl" or "flock" and two
// digits.
bool IsCaseName(std::string_view name) {
  std::string_view rest = name;
  if (!(absl::ConsumePrefix(&rest, "fcntl") ||
        absl::ConsumePrefix(&rest, "flock"))) {
    return false;
  }
  return rest.size() == 2 && absl::ascii_isdigit(rest[0]) &&
         absl::ascii_isdigit(rest[1]);
}

// The value of the environment variable `name`, which the BUILD's env= sets
// to an input of this target or to the case list.
std::string Env(std::string_view name) {
  const char *value = getenv(std::string(name).c_str());
  if (value == nullptr) {
    ADD_FAILURE() << name << ": the BUILD must set it in the target's env=";
    return "";
  }
  return value;
}

// One entry of a newc cpio archive (busybox cpio -o -H newc, what
// mkinitramfs.sh writes and the guest's kernel unpacks): its path and the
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
  return std::any_of(archive.entries.begin(), archive.entries.end(),
                     [&name](const Entry &entry) { return entry.name == name; });
}

// The 8-hex-digit field at `field`.
uint64_t Hex8(const char *field) {
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    const char c = field[i];
    const uint64_t digit = absl::ascii_isdigit(c)
                               ? c - '0'
                               : (absl::ascii_tolower(c) - 'a') + 10;
    value = (value * 16) + digit;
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
  constexpr int kHeaderBytes = 6 + 8 * 13;
  constexpr int kNamesizeField = 11;
  constexpr int kSizeField = 6;
  uint64_t offset = 0;
  while (true) {
    char header[kHeaderBytes];
    in.read(header, sizeof(header));
    if (in.gcount() == 0) break;  // the end of the archive, trailer passed
    if (in.gcount() != sizeof(header) ||
        std::string_view(header, 6) != "070701") {
      ADD_FAILURE() << path << ": no cpio entry at byte " << offset;
      return archive;
    }
    const uint64_t namesize = Hex8(header + (6 + 8 * kNamesizeField));
    const uint64_t size = Hex8(header + (6 + 8 * kSizeField));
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
    const uint64_t name_start = offset + kHeaderBytes;
    const uint64_t name_end = name_start + namesize;
    const uint64_t data_start = name_end + (-name_end % 4);
    const uint64_t next = data_start + size + (-(data_start + size) % 4);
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

// The case names the BUILD lists, in its LTP_CASES.
std::vector<std::string> Cases() {
  return absl::StrSplit(Env("LTP_CASES"), ' ', absl::SkipEmpty());
}

TEST(LtpLocksInitramfs, EveryCaseIsInTheGuestBesideTheDaemon) {
  const std::vector<std::string> cases = Cases();
  ASSERT_FALSE(cases.empty()) << "the BUILD's LTP_CASES is empty";
  const Archive initramfs = WalkArchive(Env("LTP_INITRAMFS_CPIO"));
  std::vector<std::string> missing;
  for (const std::string &case_name : cases) {
    if (!HasEntry(initramfs, absl::StrCat(kDataDir, "/", case_name))) {
      missing.push_back(case_name);
    }
  }
  EXPECT_EQ(missing, std::vector<std::string>())
      << "not shipped into " << kDataDir
      << "; the BUILD must put every LTP_LOCK_TESTS name in the qemu_cc_test "
         "data=";
  std::vector<std::string> stray;
  for (const Entry &entry : initramfs.entries) {
    std::string_view name = entry.name;
    if (absl::ConsumePrefix(&name, absl::StrCat(kDataDir, "/")) &&
        IsCaseName(name) &&
        std::find(cases.begin(), cases.end(), name) == cases.end()) {
      stray.push_back(entry.name);
    }
  }
  EXPECT_EQ(stray, std::vector<std::string>())
      << "shipped into " << kDataDir << " but not a case of LTP_LOCK_TESTS";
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
  const Archive initramfs = WalkArchive(Env("LTP_INITRAMFS_CPIO"));
  const Archive modules = WalkArchive(Env("LTP_MODULES_CPIO"));
  const uint64_t unpacked = initramfs.unpacked + modules.unpacked;
  const uint64_t compressed =
      FileSize(Env("LTP_INITRAMFS_GZ")) + FileSize(Env("LTP_MODULES_GZ"));
  const double floor_mib =
      (2.0 * unpacked + compressed) / static_cast<double>(kMib) +
      kReservationMib;
  absl::PrintF(
      "ltp-initramfs: unpacked=%.1fMiB (initramfs %.1f + modules %.1f) "
      "compressed=%.1fMiB floor=%.1fMiB allowance=%dMiB\n",
      unpacked / static_cast<double>(kMib),
      initramfs.unpacked / static_cast<double>(kMib),
      modules.unpacked / static_cast<double>(kMib),
      compressed / static_cast<double>(kMib), floor_mib,
      static_cast<int>(LTP_ALLOWANCE_MIB));
  EXPECT_LE(floor_mib, static_cast<double>(LTP_ALLOWANCE_MIB))
      << "the initramfs boot floor of the LTP locks guest is above its mem= "
         "allowance (test/qemu/README.md, \"Guest memory\"); raise "
         "LTP_LOCKS_MEM (or LTP_LOCKS_ASAN_MEM under the sanitizers)";
}

}  // namespace
}  // namespace dcfs
