// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the pinned Google style guides by section, from the files of the
// google/styleguide archive (third_party/google_styleguide).
//
// The address of a section is `<guide>#<anchor>`, with the anchor that the live
// guide links to. In the C++ guide, which is HTML, a section is an <h2> or <h3>
// with an id. In the other two, which are Markdown, it is a heading of level 2
// or deeper with `<a id="...">` lines above it: its anchor is the first
// numbered one of them (`s2.1-lint`), else the first. Their headings
// Definition, Pros, Cons and Decision are parts of the section above.

#ifndef DCFS_TOOLS_PINNED_GUIDES_H_
#define DCFS_TOOLS_PINNED_GUIDES_H_

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"

namespace dcfs {

struct PinnedGuide {
  std::string_view key;   // in an address
  std::string_view file;  // in the archive
  std::string_view title;
  std::string_view page;  // of the live guide
  bool html = false;
};

inline constexpr std::array<PinnedGuide, 3> kPinnedGuides = {{
    {.key = "cpp",
     .file = "cppguide.html",
     .title = "Google C++ Style Guide",
     .page = "https://google.github.io/styleguide/cppguide.html",
     .html = true},
    {.key = "python",
     .file = "pyguide.md",
     .title = "Google Python Style Guide",
     .page = "https://google.github.io/styleguide/pyguide.html"},
    {.key = "shell",
     .file = "shellguide.md",
     .title = "Google Shell Style Guide",
     .page = "https://google.github.io/styleguide/shellguide.html"},
}};

// The guide with this key, or null.
const PinnedGuide *absl_nullable FindPinnedGuide(std::string_view key);

struct GuideSection {
  std::string anchor;
  std::string title;  // plain text
};

// The sections of `guide`, whose file holds `text`, in the order of the text.
std::vector<GuideSection> GuideSections(const PinnedGuide &guide,
                                        std::string_view text);

// The text of the section at `anchor` with those below it, as the guide's file
// has it, or nothing if the guide has no such section.
std::optional<std::string> GuideSectionText(const PinnedGuide &guide,
                                            std::string_view text,
                                            std::string_view anchor);

}  // namespace dcfs

#endif  // DCFS_TOOLS_PINNED_GUIDES_H_
