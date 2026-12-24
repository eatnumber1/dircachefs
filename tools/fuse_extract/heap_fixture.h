// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the tests of the analysis share for objects on the heap: the kernels'
// allocators, and what fs/fuse does with what they give (carriers_fixture.h has
// the structs).
#ifndef TOOLS_FUSE_EXTRACT_HEAP_FIXTURE_H_
#define TOOLS_FUSE_EXTRACT_HEAP_FIXTURE_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// What the kernels' kzalloc is, by version, as its macros expand: include/
// linux/alloc_tag.h's alloc_hooks around the function of slab.h. v6.12's.
std::string Kzalloc(std::string_view size, std::string_view flags);

std::string KzallocOf618(std::string_view size, std::string_view flags);

// v7.3's kzalloc_obj, whose size is a variable, and whose function takes a
// token too.
std::string KzallocObj(std::string_view object, std::string_view flags);

// A new object for the pointer `ia`.
std::string Zeroed();

// `code` after kCarriers, what the allocators call and a funnel member that
// does not wait for the reply (dev.c, fuse_simple_background).
std::string HeapSource(std::string_view code);

// The rows of `code` after the prelude and those.
std::vector<std::string> HeapRows(std::string_view code);

// file.c's fuse_io_alloc, and what fills, sends, ends and frees what it makes
// for direct I/O (v7.3).
std::string DirectIo();

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_HEAP_FIXTURE_H_
