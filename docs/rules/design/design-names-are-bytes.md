---
id: rule-design-names-are-bytes
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: design-names-are-bytes
order: 10
layout: block
title: File names are bytes
index: code
index_order: 100
index_with: names-are-bytes
---

dcfs must treat a file name, a symlink target or an xattr name as bytes. dcfs
must not decode a file name, a symlink target or an xattr name.

<!-- background -->

A name (a directory entry, a symlink target, an xattr name) is a sequence
of bytes: any byte but NUL, and but `/` in a name. dcfs never decodes,
normalizes, folds or reorders one, because nothing about a Linux
filesystem allows it to. WTF-8 and similar schemes were rejected: they
round-trip ill-formed UTF-16, not arbitrary bytes (a lone `0xFF` has no
WTF-8 form).

- **Storage.** Names, targets and xattr names are `BLOB` columns, bound as
  blobs and ordered by `memcmp`; in C++ they are `std::string` and
  `std::string_view`, never `char *`. The only C strings made from them
  are the arguments of the backing syscalls and of libfuse's reply
  functions, where a NUL cannot occur anyway.
- **Printing.** A name must never reach a log line, an error message or
  any other text raw: a name can contain a newline (forging a log line),
  terminal control characters, or invalid UTF-8. `EscapeBytes`
  (`bedrock/escape.h`) is the one escaping for logs and error text: printable
  ASCII stays, `\`, `"`, newline, carriage return and tab get a backslash
  escape, and every other byte becomes `\xNN`. `UnescapeBytes` is its exact
  inverse. Every call site that prints a name, a symlink target or an xattr
  name goes through it. `mountinfo`, `fstab` and `exports(5)` use a
  different, octal escaping (`\040`), with functions of its own:
  mountinfo's is read by `UnescapeMountinfoPath` (`dcfs/mounts_below.h`).
- **Tests.** `names_test` runs a corpus built from where a name can
  break rather than from every byte value; see the table under
  [Test strategy](#end-to-end-suites-and-what-each-proves).
