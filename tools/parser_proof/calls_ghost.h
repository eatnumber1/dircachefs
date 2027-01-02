// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of one system call on an open file (calls_stubs.cc) keep for
// the harness of the functions that make it: who asks, what is to be asked, and
// what was answered.
#ifndef TOOLS_PARSER_PROOF_CALLS_GHOST_H_
#define TOOLS_PARSER_PROOF_CALLS_GHOST_H_

#include <linux/fs.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "dcfs/as_caller.h"

namespace dcfs {

inline constexpr int kFirstFd = 1;
inline constexpr int kSecondFd = 2;

// The bytes of an ioctl's buffer that are looked at, for all of them (an index
// that is any at all is more than crux can follow): the first, the last, and
// those beside the end of each input and output of the allowlist's requests.
inline constexpr std::array<size_t, 8> kWatched = {0,  7,  8,  23,
                                                   24, 27, 28, FSLABEL_MAX - 1};

// The most that a read here asks for.
inline constexpr size_t kMostRead = 3;

// The room of a get of the label here: as many bytes as a string of libc++
// holds in itself. Of fewer, some of those are unset, and crux cannot read a
// word of the string once it was cut at a length that is not known.
inline constexpr size_t kLabelRoom = sizeof(std::string) - 2;
// What one call wrote of a label: how many bytes, and of those the first that
// there is room for.
struct WrittenLabel {
  size_t size = 0;
  std::array<char, kLabelRoom> bytes = {};
};

struct CallsGhost {
  // The switch: whose, with what, whether one is asked for at all, whether it
  // was refused, and whether the calls are its body's.
  bool switches = false;
  uid_t caller = 0;
  uint64_t required = 0;
  RootCapabilities root = RootCapabilities::kTheDaemons;
  bool refused = false;
  bool as_caller = false;

  // The calls made, and the errno that one of them ended with.
  int calls = 0;
  int error = 0;

  // The file that is read, and how much of what is asked for was.
  std::array<char, kMostRead> bytes = {};
  size_t file_size = 0;
  size_t size = 0;
  off_t offset = 0;
  size_t taken = 0;
  bool at_end = false;

  // The request that is made: for a copy both offsets; for an ioctl its number,
  // whether its argument is a flag, or no address for one, and what
  // the watched bytes of its buffer are to be.
  off_t offset_out = 0;
  uint64_t request = 0;
  uint32_t flags = 0;
  bool on_flag = false;
  bool null_argument = false;
  std::array<char, kWatched.size()> in = {};
  // Those bytes after an ioctl, and a count of a copy.
  std::array<char, kWatched.size()> out = {};
  uint64_t count = 0;

  // Whether the ioctl gets the label; what each of the two calls wrote, and
  // whether the label is the same at both.
  bool on_label = false;
  bool label_stays = false;
  std::array<WrittenLabel, 2> labels = {};
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern CallsGhost g_calls __asm__("proof_calls_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_CALLS_GHOST_H_
