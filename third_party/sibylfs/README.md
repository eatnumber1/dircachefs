# The source of the SibylFS model (pinned)

SibylFS is an executable specification of POSIX file systems (Ridge, Sheets,
Tuerk, Giugliano, Madhavapeddy and Sewell, SOSP 2015). `formal/Ideal.tla` is
translated from its model by hand (step 12.16a). The source of the model is
pinned here to read, and stays while `Ideal.tla` cites it.

The checker and the test suite that the tests of dcfs run
(`test/qemu/guest/sibylfs_dcfs_test.cc`) are fsgauntlet's
([its README.md](https://github.com/eatnumber1/fsgauntlet/blob/main/third_party/sibylfs/README.md)
has their pins and licences). russ, 2026-11-09: "We can keep sibylfs in the
repo if we have tests that use it".

`BUILD.src` is the Bazel overlay of `@sibylfs_src`, a filegroup of the model's
Lem files. Nothing of SibylFS is checked in.

## Pin

`@sibylfs_src` in `MODULE.bazel` is `github.com/sibylfs/sibylfs_src` at commit
`30675bc3b91e73f7133d0c30f18857bb1f4df8fa` (2019-09-06, the tip of `master`), as
the tarball GitHub makes of that commit. Nothing builds or runs it
(`tools/bazel build //third_party/sibylfs:spec_source` fetches it). The model
is `fs_spec/src/t_fs_spec.lem_cppo`; what each operation's definitions are:
`docs/plan/notes/ideal-tla-sources-2026-11-09.md`.

- URL `https://github.com/sibylfs/sibylfs_src/archive/30675bc3b91e73f7133d0c30f18857bb1f4df8fa.tar.gz`
- sha256 `930ee8277095ddaf98adbdf31763d05d6b90d13f476621bd281a67e6c4ceab95`,
  from downloading it on 2026-11-09 and hashed again on the same file before
  this pin.

## Licence

ISC (`LICENSE.txt` at the pin, read on 2026-11-09): "Copyright (c) 2013, 2014,
2015, Tom Ridge, David Sheets, Thomas Tuerk, Andrea Giugliano (as part of the
SibylFS project). Permission to use, copy, modify, and/or distribute this
software for any purpose with or without fee is hereby granted, provided that
the above copyright notice and this permission notice appear in all copies."
`fs_spec/src/posix/` holds copies of POSIX.1-2013 text, which is The Open
Group's and not covered by it; nothing of it is copied into the tree.

**russ ruled (2026-11-09)**, asked whether `formal/Ideal.tla`, a hand
translation of the model's definitions into TLA+, must carry the source's ISC
notice: cite, no notice. `Ideal.tla` cites the definitions at the pin by
`path:FIRST-LAST`, as the note does, and quotes no Lem text verbatim.

## Updating the pin

1. Set the commit in the URL and in `strip_prefix` in `MODULE.bazel`, and the
   `sha256` of the new tarball. Look the licence up again.
2. The citations of the note and of `formal/Ideal.tla` are by line at the pin:
   check each again.
