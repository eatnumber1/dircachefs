---
id: rule-no-char-pointer-strings
kind: local
mechanized: style_matcher:char_pointer_string
audience: [author, style-review]
strength: rule
section: 1.2
order: 40
layout: bullet
title: No char * for strings
index: style
index_order: 730
index_with: pointer-nullability
index_note: (russ, 2026-10-11 and 2026-10-23)
---

**No `char *` for strings** (russ, 2026-10-11, on `openlog(const char
*ident, ...)` in syscalls.h): "do not use `char*` to refer to strings.
For owned strings, use std::string, for unowned strings, use
std::string_view ... At all entry points to the program (such as `argv`
in main), convert first from `char*` to an approved type, and at all
exit points (such as `write`, in syscalls.h) convert back." Owned:
`std::string`; unowned: `std::string_view` (in our C++20 build
`absl::string_view` is an alias of it, so the `std::` spelling, as 1.2
already says); several: `std::span<const std::string_view>` or a vector.
Entry points convert at once: `main` turns `argv` into a
`std::span<const std::string_view>` (or the vector of strings it
already builds) before anything else reads it; a libfuse callback turns
its `const char *name` into a `std::string_view` on its first line; a
SQLite column read becomes a `string_view`/`string` in `sqlite.cc`.
Exit points convert back, and a `string_view` is not NUL-terminated, so
the conversion is a copy: `std::string(view).c_str()` (russ: "This
should mostly happen (or exclusively) in syscalls.h"); the other exits
are the SQLite C API in `sqlite.cc`, the unix VFS's system calls
`sqlite_files_at.cc` gives SQLite, and `fuse_reply_*` in
`fuse_request.cc`. Nothing between an entry and an exit
holds a `char *` to a string. (`char *` as a byte buffer handed to
`read(2)` is not a string: a `FixedArray<char>`, 1.2.) Mechanically: the
clang-query matcher `tools/style_matchers/char_pointer_string.query`
reports a `char *` or `const char *` of any cv (also a `char **`, an
array of them and a direct template argument, as in `std::vector<char *>`
or `std::array<const char *, N>`) that is a parameter, a return type, a
field or a variable (local, static or global) in `dcfs/`, `bench/`,
`tools/` and `test/qemu/`. It does not report a `char` array, an
`unsigned char *`, `signed char *` or `void *` byte pointer, a nested
template argument, a pointer to a container, a reference to a bare
`char *`, the parameters of `main` itself, or what a template
instantiation or a macro (an absl `CHECK_*`, `RET_CHECK_EQ`) declares.
It exempts by file only the exits `dcfs/syscalls.cc`, `syscalls_flock.cc`,
`syscalls_process.cc`, `sqlite.cc`, `sqlite_files_at.cc` and
`fuse_request.cc`, and by file `test/qemu/waitexit_test.cc`, which calls
testutil's C entry points in-process, whose argv is `char *const[]` by C's
ABI; and in
`dcfs/testonly/fuse_wire_libfuse.cc` only the parameters of a libfuse
callback (a function whose first parameter is a `fuse_req_t`), not its
body or its return type: dcfs's own callbacks went when it answered
INIT itself. The headers (`syscalls*.h`, `sqlite.h`,
`fuse_request.h`), `backing_syscalls.{h,cc}` and the tests get no
exemption (russ, 2026-10-23: "backing_syscalls.cc is *not* an exit, it
calls syscalls:: functions"). Sites not yet converted are listed in
`tools/style_checks_allow.txt`, which only shrinks.
