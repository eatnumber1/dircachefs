// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_TRACE_LINES_H_
#define DCFS_TOOLS_TRACE_LINES_H_

#include <array>
#include <string>
#include <string_view>

// The recorder's lines in the serial log of a guest (formal/README.md, "Trace
// validation"): each from its tag to the end of its line.
namespace dcfs {

// The first word of a recorder line and the space after it, by the kind of
// trace that the line is of: a directory's, a file's, a nodeid's lifetime and
// a nodeid's identity.
inline constexpr std::string_view kDirectoryTag = "DCFS-TRACE ";
inline constexpr std::string_view kFileTag = "DCFS-REVAL ";
inline constexpr std::string_view kNodeIdTag = "DCFS-LIFE ";
inline constexpr std::string_view kIdentityTag = "DCFS-IDENT ";
inline constexpr std::array<std::string_view, 4> kTraceTags = {
    kDirectoryTag, kFileTag, kNodeIdTag, kIdentityTag};

// `line` from the first `tag` in it on; empty if it has none.
std::string_view FromTag(std::string_view line, std::string_view tag);

// `line` from the first of kTraceTags in it on; empty if it has none.
std::string_view FromAnyTag(std::string_view line);

// What the traces in `serial` are read from, and nothing else: FromAnyTag of
// each line that has a tag, without its CRs. SplitTraces (trace_validate.h)
// finds the same in it as in `serial`. The rest of a serial log differs from
// run to run (the host's CPU, its paths, the times), so a check that reads
// only this has the same input when the recorder wrote the same.
std::string RecordedLines(std::string_view serial);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TRACE_LINES_H_
