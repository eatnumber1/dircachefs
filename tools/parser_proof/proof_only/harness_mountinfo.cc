// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the mount helpers read in /proc/self/mountinfo: TopmostMountEntry,
// MountDeviceOfFuseDcfs, RemountFlags, MountReadOnly and SuperblockReadOnly
// (dcfs/mount_dcfs.cc, as they are), for crux-llvm, over the texts of kCases,
// in which each `?` is any byte. One run is of one PART of PARTS of them.
//
// Proved:
// - each answers from the last line that ParseMountinfoLine takes apart
//   (harness_mountinfo_line.cc proves how) and whose mount point is the one
//   asked for; if there is none, they say so;
// - the id, the device and the type are that line's, whole; the device is told
//   only for a mount of the type fuse.dcfs, and so are a remount's flags;
// - a remount keeps each per-mount flag that the line shows and sets no other
//   but MS_REMOUNT, MS_RDONLY where it is asked for, and MS_STRICTATIME where
//   the line shows no other mode of access times;
// - the mount, and the superblock, are read-only exactly if the first of the
//   options of each is `ro`;
// - no text makes them read outside it.
//
// Not covered: longer fields and more lines than those of kCases (from one line
// to the next the last one found is all that is kept); how an escaped mount
// point is read (harness_mount_path.cc); DaemonLockPath; that no byte is read
// before it is written (any_heap_stub.cc and ANY_STACK_REWRITE give such a byte
// any value).

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "bedrock/mountinfo.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/mounts_below.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/words_harness.h"

namespace dcfs {
namespace {

// Read byte by byte.
std::optional<MountinfoLine> LastAt(std::string_view text,
                                    std::string_view mountpoint) {
  std::optional<MountinfoLine> last;
  size_t start = 0;
  for (size_t i = 0; i <= text.size(); ++i) {
    if (i < text.size() && text[i] != '\n') continue;
    std::optional<MountinfoLine> line =
        ParseMountinfoLine(text.substr(start, i - start));
    if (line.has_value() &&
        SameText(UnescapeMountinfoPath(line->mount_point), mountpoint)) {
      last = line;
    }
    start = i + 1;
  }
  return last;
}

// The options in a list, between its commas.
std::vector<std::string> OptionsOf(std::string_view list) {
  std::vector<std::string> options;
  options.emplace_back();
  for (char c : list) {
    if (c == ',') {
      options.emplace_back();
    } else {
      options.back().push_back(c);
    }
  }
  return options;
}

struct Flag {
  std::string_view name;
  uint64_t flag;
};
constexpr auto kFlags = std::to_array<Flag>({
    {.name = "nosuid", .flag = MS_NOSUID},
    {.name = "nodev", .flag = MS_NODEV},
    {.name = "noexec", .flag = MS_NOEXEC},
    {.name = "nosymfollow", .flag = MS_NOSYMFOLLOW},
    {.name = "nodiratime", .flag = MS_NODIRATIME},
    {.name = "noatime", .flag = MS_NOATIME},
    {.name = "relatime", .flag = MS_RELATIME},
});

uint64_t FlagsOf(std::string_view list, bool read_only) {
  uint64_t flags = MS_REMOUNT;
  if (read_only) flags |= MS_RDONLY;
  bool has_mode = false;
  for (const std::string &option : OptionsOf(list)) {
    for (const Flag &flag : kFlags) {
      if (SameText(option, flag.name)) flags |= flag.flag;
    }
    has_mode |= SameText(option, "noatime") || SameText(option, "relatime");
  }
  if (!has_mode) flags |= MS_STRICTATIME;
  return flags;
}

bool StartsReadOnly(std::string_view list) {
  return SameText(OptionsOf(list)[0], "ro");
}

void CheckNothing(std::string_view text, std::string_view mountpoint) {
  CheckText(!TopmostMountEntry(text, mountpoint).has_value(), "none");
  CheckText(!MountDeviceOfFuseDcfs(text, mountpoint).has_value(),
            "device-of-none");
  CheckText(!RemountFlags(text, mountpoint, false).has_value(),
            "flags-of-none");
  CheckText(!MountReadOnly(text, mountpoint), "none-read-only");
  CheckText(!SuperblockReadOnly(text, mountpoint), "superblock-of-none");
}

void CheckLine(std::string_view text, std::string_view mountpoint,
               const MountinfoLine &line) {
  std::optional<MountEntry> entry = TopmostMountEntry(text, mountpoint);
  CheckText(entry.has_value(), "found");
  if (!entry.has_value()) return;
  CheckText(SameText(entry->mount_id, line.mount_id), "id");
  CheckText(SameText(entry->device, line.device), "device");
  CheckText(SameText(entry->fstype, line.type), "type");

  bool ours = SameText(line.type, "fuse.dcfs");
  std::optional<std::string> device = MountDeviceOfFuseDcfs(text, mountpoint);
  CheckText(device.has_value() == ours, "device-of-ours");
  if (device.has_value()) {
    CheckText(SameText(*device, line.device), "device-of-ours");
  }
  for (bool read_only : {false, true}) {
    std::optional flags = RemountFlags(text, mountpoint, read_only);
    CheckText(flags.has_value() == ours, "flags-of-ours");
    if (!flags.has_value()) continue;
    CheckText(*flags == FlagsOf(line.mount_options, read_only), "flags");
  }

  CheckText(
      MountReadOnly(text, mountpoint) == StartsReadOnly(line.mount_options),
      "mount-read-only");
  CheckText(SuperblockReadOnly(text, mountpoint) ==
                StartsReadOnly(line.superblock_options),
            "superblock-read-only");
}

// `form` with any byte for each `?`.
std::string Filled(std::string_view form) {
  std::string text;
  text.reserve(form.size());
  for (char c : form) {
    text.push_back(c == '?' ? static_cast<char>(CrucibleInt8("byte")) : c);
  }
  return text;
}

void Prove(std::string_view text_form, std::string_view mountpoint_form) {
  std::string text = Filled(text_form);
  std::string mountpoint = Filled(mountpoint_form);
  std::optional<MountinfoLine> line = LastAt(text, mountpoint);
  if (line.has_value()) {
    CheckLine(text, mountpoint, *line);
#ifdef VACUITY_ACCEPT
    CheckText(false, "vacuity-accept");
#endif
  } else {
    CheckNothing(text, mountpoint);
#ifdef VACUITY_REFUSE
    CheckText(false, "vacuity-refuse");
#endif
  }
}

struct Case {
  std::string_view text;
  std::string_view mountpoint = "/m";
};
constexpr auto kCases = std::to_array<Case>({
    // Any text, and none.
    {.text = ""},
    {.text = "????"},
    // Any mount point.
    {.text = "7 1 0:4 / /? rw - fuse.dcfs s rw", .mountpoint = "/?"},
    {.text = "7 1 0:4 / ?? rw - fuse.dcfs s rw"},
    // The fields that are told.
    {.text = "?? 1 0:? / /m rw - ext? s rw"},
    {.text = "7 1 0:4 / /m rw - fuse.dcf? s ro"},
    {.text = "7 1 0:4 / /m rw - fuse.dcfs? s rw"},
    // Between the fixed fields and the `-`.
    {.text = "7 1 0:4 / /m rw ? - fuse.dcfs s rw"},
    {.text = "7 1 0:4 / /m rw a:1 ? ? - ? rw"},
    {.text = "7 1 0:4 / /m rw ?? fuse.dcfs s rw"},
    {.text = "7 1 0:4 / /m rw -???"},
    // The options of the mount and of the superblock.
    {.text = "7 1 0:4 / /m ??? - fuse.dcfs s rw"},
    {.text = "7 1 0:4 / /m r?,ro - fuse.dcfs s r?,ro"},
    {.text = "7 1 0:4 / /m rw - ext4 s ???"},
    {.text = "7 1 0:4 / /m rw - ext4 s?ro"},
    {.text = "7 1 0:4 / /m ro,nosuid,nodev,noexec,relatim? - fuse.dcfs s ro"},
    {.text = "7 1 0:4 / /m rw,noatim?,nodiratim? - fuse.dcfs s rw"},
    {.text = "7 1 0:4 / /m rw,nosymfollo?,relatime - fuse.dcfs s rw"},
    {.text = "7 1 0:4 / /m rw,nosui?,node?,noexe? - fuse.dcfs s rw"},
    // Two lines: the last one there.
    {.text = "7 1 0:4 / /? ro - fuse.dcfs s ro\n8 7 0:5 / /? rw - ext4 t rw\n"},
    {.text = "7 1 0:4 / /m ro - ext4 s ro\n8 7 0:5 / /m rw ? fuse.dcfs t rw\n"},
    {.text = "7 1 0:4 / /m ro - ext4 s ro?8 7 0:5 / /m rw - fuse.dcfs t rw"},
    // An escaped mount point.
    {.text = "7 1 0:4 / /\\04? rw - fuse.dcfs s rw", .mountpoint = "/?"},
    // A line that ends before its mount point.
    {.text = "7 1 0:4 /?"},
    // A mount from an empty source.
    {.text = "7 1 0:4 / /m rw - fuse.dcfs  r?"},
});

void ProveAll() {
  for (size_t i = PART; i < kCases.size(); i += PARTS) {
    if (!Either()) continue;
    Prove(kCases[i].text, kCases[i].mountpoint);
    return;
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAll();
  return 0;
}
