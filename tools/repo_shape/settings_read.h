// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The settings that a C or C++ source reads, found in its text.
#ifndef DCFS_TOOLS_REPO_SHAPE_SETTINGS_READ_H_
#define DCFS_TOOLS_REPO_SHAPE_SETTINGS_READ_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The product's own directories, without bench/ and the tools.
inline constexpr std::string_view kProductTops[] = {"bedrock/", "dcfs/",
                                                    "fusewire/"};

// What begins the setting of a read whose name the text does not say.
inline constexpr std::string_view kComputedName = "env * ";

// A setting as tools/approved_settings.txt writes it:
//
// - `flag NAME`: an ABSL_FLAG, or a global FLAGS_NAME, as Abseil's own are.
// - `env NAME`: a getenv, or a wrapper or a macro that stands for it, of a
//   literal or of a name that the file defines as one.
// - `env * PATH`: a getenv of another name, its address, `environ`, the third
//   parameter of main, or /proc/PID/environ.
// - `option NAME`: a mount option that dcfs reads.
// - `arg PROGRAM -X`: an argument of a helper of mount(8), umount(8) or
//   fsck(8).
struct SettingRead {
  std::string setting;
  int line = 0;  // from 1
};

// The settings that `source` reads. With `hands_on_environment`, it may name
// `environ` once, to pass the environment to a program that it runs.
//
// Options and arguments are those of the product's parsers and of the functions
// that a parser calls in its own file. Not seen: a part of a parser in another
// file, and a name compared in another way than the parsers do today.
std::vector<SettingRead> SettingsReadBy(const SourceFile &source,
                                        bool hands_on_environment);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_SETTINGS_READ_H_
