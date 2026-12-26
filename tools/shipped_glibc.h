// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SHIPPED_GLIBC_H_
#define TOOLS_SHIPPED_GLIBC_H_

// What the shipped dcfs binary asks of the installing host's glibc, read from
// llvm-readelf's output (F1627): shared by //tools:shipped_glibc_test, which
// reads //dcfs:main, and the release bundle's test, which reads the stripped
// binary it publishes.
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The glibc floor: the highest GLIBC_ version the shipped binary requires.
// The one place it is written; docs/manual.md, "Installing", cites kGlibcFloor.
// shipped_glibc_test wants equality, not "at most": a lower measured value
// means the manual can state a lower floor, and a higher one is a new
// requirement on the installing host that the manual must state before it
// ships.
inline constexpr std::string_view kGlibcFloor = "2.38";

// The sonames of the (NEEDED) entries of llvm-readelf's --dynamic-table.
std::vector<std::string> NeededLibraries(std::string_view dynamic_table);

// Since glibc 2.34 libpthread, libdl and librt are inside libc.so.6, so
// glibc's own libraries that dcfs names are the C and math libraries and the
// loader.
bool IsGlibcLibrary(std::string_view soname);

std::vector<std::string> ForeignLibraries(
    const std::vector<std::string> &sonames);

// The highest X.Y[.Z] of a name@GLIBC_X.Y[.Z] in llvm-readelf's --dyn-syms,
// compared numerically ("2.100" is above "2.38"), or "" if there is none.
std::string HighestGlibcVersion(std::string_view dyn_syms);

}  // namespace dcfs

#endif  // TOOLS_SHIPPED_GLIBC_H_
