---
id: rule-ownership
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 220
layout: bullet
title: Ownership
index: style
index_order: 240
index_with: std-optional-string-view
index_label: ownership: a descriptor is a `FileDescriptor`; a raw `int` only at the libc doors (russ, 2026-10-20)
---

Code must hold an owned descriptor in a `FileDescriptor`. Code must pass a
borrowed descriptor as a `const FileDescriptor &`. Only the syscall layer may
use a raw descriptor.

<!-- background -->

**Ownership**: an owned descriptor is a `FileDescriptor` (`bedrock/fd.h`),
passed by value to hand it over; a borrowed one is a `const FileDescriptor &`
parameter, and an optional borrowed one an
`absl::optional_ref<const FileDescriptor>` (russ, 2026-10-20: "dcfs/backing.cc
uses ints for FDs. Use FileDescriptor."). A call that returns a new descriptor
returns a `FileDescriptor`. The `*at` calls take a `DirFd` (a borrowed
descriptor, or `DirFd::kCwd`; an int cannot be one). The `int` is for the
syscall layer: the constructor from a number, `FileDescriptor::operator*` and
`Release` take a passkey (`bedrock/fd_raw.h`) that only `FdAccess` makes (its
members are public until `RealSyscalls` exists, and `fcntl` with `F_DUPFD` is
refused in `syscalls::fcntl`), and `tools/style_matchers/raw_fd_access.query`
reports a call of `operator*`, `Release`, `FdAccess::Get` or `Release`,
`syscalls::call_with_fd` or the testonly number helpers outside the files that
hold the passkey (the syscall layer, the FUSE request, the tests' helpers and
the six tests that need a number); the build graph pins who may declare a
dependency on `bedrock/fd_raw.h` (`dcfs/fd_raw_users.txt`). A number that a
libc hook or a library owns is a `BorrowedFd`, which never closes it; a
descriptor that lives as long as the process is `Leak`ed. Scope-exit work is
`absl::Cleanup` (16 uses). Of the product only `bedrock/syscalls.cc` calls
`close()` by hand.
