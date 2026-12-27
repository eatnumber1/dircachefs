---
id: rule-function-names
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 20
layout: bullet
title: Function names
index: style
index_order: 140
index_with: std-optional-string-view
index_label: function names: CamelCase, except the `Syscalls` interface's members (lower-case man-page names, the thin layer in `RealSyscalls`); `Syscalls` is the only seam, owning types are RAII at creation (russ, 2026-10-19); lower-case accessors and `set_x` mutators (russ, 2026-10-19: "Google's style guide stands. Lowerecase getters and setters are permitted.")
---

The name of a function must be in CamelCase. An accessor may have a name in
snake case. The name of a syscall wrapper must be in lower case.

<!-- background -->

**Function names**: every function is CamelCase (`SetXattr`), with the
exceptions listed below. The first (russ, 2026-10-19: "Let's make the
Syscalls interface use the man page naming convention."): the members
of the one `Syscalls` interface, and so of `RealSyscalls` and the test
fakes, are named for their
libc and manpage name in lower case: `read`, `write`, `openat`,
`fstatat`, `setxattr`, ... The thin layer over libc is those members.
Each `RealSyscalls` member makes one libc call (`RealSyscalls::read`
calls `::read`), with a typed signature, and nothing else. The
`BackingRead`, `BackingOpenat` and the
rest (step 25.57) sit above the seam, are not thin, and so are ordinary
CamelCase functions (`Backing*`). The lower-case names again mark
exactly the thin kernel boundary.
- Enforcing the exception (step 25.58): clang-tidy's
  `readability-identifier-naming` cannot scope a lower-case exception to
  a namespace or class (`FunctionIgnoredRegexp` is global), so it checks
  no function names, and the matcher
  `tools/style_matchers/function_names.query` does: a function whose
  name starts with a lower-case letter or an underscore is reported
  unless it is in namespace `dcfs::syscalls` in one of
  `dcfs/syscalls{,_backing,_process,_flock}.{h,cc}`, a link-time fake the
  linker names (`__wrap_x`, `__real_x`), an `extern "C"` declaration
  without a body, an override, or an accessor. Lower-case accessors and
  mutators are permitted, as Google's guide allows (russ,
  2026-10-19: "Google's style guide stands. Lowerecase getters and
  setters are permitted."); the matcher recognizes them mechanically: a
  non-static member function with no parameter that does not return void (a
  getter, const or not; the shape is all it can see, so a non-void
  no-parameter method passes even if it is not an accessor),
  or one named `set_x` with exactly one parameter (a setter). Other
  lower-case methods, static ones and free functions are reported. Step
  25.41 moves the syscall exception to the members of `Syscalls` and its
  implementations. Classes, constants (`kName`), members (`name_`),
  namespaces and enumerators are checked by `readability-identifier-naming`
  (`.clang-tidy`). `clang-tidy` cannot tell class statics from struct
  statics, so a struct's static data member is also `name_` (Google's
  Struct Data Members says no underscore); none exist.
- The typed signatures stay: a call looks like
  `ctx.syscalls().write(fd, buf)` with `buf` a
  `std::span<const std::byte>`, not `(fd, buf, n)`; names are
  `std::string_view`, not `char *`; errors come back as `Status` or
  `StatusOr` ([`rule-status-only-error-channel`](/docs/rules/style/status-only-error-channel.md)).
  These are the libc deviations (the `char *` rule in section 1.2, step
  25.24; buffers as spans, step 25.37; typed signatures, step 25.38) and
  nothing here changes them (russ, 2026-10-18: "Be sure not to let that
  invalidate the other libc deviations we've already done (such as
  changing pointer+len to std::span, or changing char* to string_view).").
- `ioctl` and `fcntl`: member templates cannot be virtual, so `Syscalls`
  has per-op virtual members named for the request in lower case
  (`ioctl_fs_ioc_getfsuuid`, `fcntl_getfl`; step 25.41 settles the exact
  form), each implemented by
  `RealSyscalls` with one libc call, and the typed `ioctl<OP>(...)` and
  `fcntl<OP>(...)` front ends are non-virtual templates that pick the
  member (russ, 2026-10-18: "Yes, ioctl and fcntl become free function
  templates."). Whether the front ends sit on `Syscalls` or are free
  templates taking a `Syscalls &` is settled by step 25.41.
- The layering is `ReadFile(ctx, ...)`, then
  `BackingRead(ctx, ...)` (the backing filesystem's name for the call), then
  `ctx.syscalls().read(...)` (the seam), then `RealSyscalls::read`, then
  `::read`. The `Syscalls` interface is the only seam. `Context` carries
  it; daemon and backing code reach the kernel only through
  `ctx.syscalls()` (or a `Syscalls &` passed down). Tests elsewhere fake
  `Syscalls` (a `DelegatingSyscalls` base); `RealSyscalls`'s members are
  tested directly against the real kernel in the guest.
- Enforcement, no exceptions (russ, 2026-10-19: "I don't like having
  FileDescriptor::close having an exemption (nor any other
  exceptions)"): only `RealSyscalls`'s library may include libc syscall
  headers or call libc syscall functions, and `banned_symbols` and
  [`rule-no-raw-syscalls`](/docs/rules/style/no-raw-syscalls.md) are narrowed to that
  library.
- Ownership is RAII at creation (russ, 2026-10-19: "No, RAII-at-create
  avoids leaks. I want other options.", then "Ok to Option 1."): every
  member that obtains a kernel resource returns an owning type bound to
  the `Syscalls` that made it, and `FileDescriptor`'s destructor closes
  through that `Syscalls`. `FileDescriptor`'s constructor is reachable
  only by `Syscalls` implementations, through a passkey; a fake
  constructs descriptors bound to itself and sees every close.
- Each binary's `main` constructs one `RealSyscalls` and passes it
  down; there are no globals and no default instance.
- Not yet true of the code: until step 25.41 is submitted, the code still has
  the old shape (lowercase `syscalls::` free functions, `-Wl,--wrap` fakes)
  under the `Backing*` functions (25.57), and that step moves it.
- History: russ, 2026-10-19: "The root of the problem is that we've added
  too many features to what are supposed to be \"thin\" syscall
  wrappers."; on the layering, "I like your recommendation. Make it so",
  then "... but also I don't like having FileDescriptor::close having an
  exemption (nor any other exceptions)." That reversed the 2026-10-18
  rulings (free functions take `Context`; three interfaces), and the
  thin `syscalls::` free functions and `RawFd` it then recorded gave way
  to folding the thin layer into `RealSyscalls` ("Ok to Option 1."); see
  the 2026-10-19 entries in [the plan log](/docs/plan/log.md).
