# SipHash (pinned): the checksum in dcfs's hidden names

The reference implementation by the authors of SipHash
(github.com/veorq/SipHash). dcfs uses SipHash-2-4 with 64 bits of output, a
keyed hash for short inputs, to know the names that it gave removed files
(`dcfs/hidden_names.h`). Nobody without the key can make such a name for a file
of his. Linked into dcfs; built with no patch, and with `NDEBUG`.

## Pin

The commit 32d067603b93b47828700880649198e0bfbbcffa. Declared in
`MODULE.bazel` (`http_archive` `siphash`):

- **URL** `https://github.com/veorq/SipHash/archive/32d067603b93b47828700880649198e0bfbbcffa.tar.gz`
- **Integrity** `sha256-byiUrsUTFRAYw2VNlhT88QwPWUPNbjyjdkaKJM2BkN4=`; the hex
  sha256 is
  `6f2894aec513151018c3654d9614fcf10c0f5943cd6e3ca376468a24cd8190de`
  (`sha256sum` of the downloaded archive, 2026-12-25).

Upstream's one tag, `1.0`, is older and has no `vectors.h` of its own.

## Build

`BUILD.siphash` (the overlay `http_archive` lays on the source) compiles
`siphash.c` with its default rounds, 2 and 4. `siphash()` has one `assert`: the
output is 8 or 16 bytes long. `dcfs/sip_hash.cc` passes a constant 8, so it
cannot fail, and `NDEBUG` leaves it out: dcfs has no intentional crash. Nothing
else in it can fail.
`//dcfs:sip_hash_test` compares all 64 published vectors
(`vectors.h`), which shows that this is the right function with the right
rounds and output length.

## Licence

CC0-1.0 (`LICENSE_CC0`; `siphash.c`: "the author(s) have dedicated all
copyright and related and neighboring rights to this software to the public
domain worldwide"). The archive also offers MIT and Apache-2.0 WITH
LLVM-exception (`LICENSE_MIT`, `LICENSE_A2LLVM`).

## Updating the pin

1. Set `url` and `strip_prefix` of the `http_archive` to the new commit.
2. Download the archive, `sha256sum` it, set `integrity` (base64 of the
   digest) and the two forms here.
3. A hash that gave other values would make every leftover hidden name a
   file like any other: `//dcfs:hidden_names_test` pins one name.
