# bedrock's patches of SQLite

SQLite itself comes from Bazel's registry. These are copies of the patches that
[bedrock](https://github.com/eatnumber1/bedrock/blob/0f6131bff02df5e1573db13b940c1eaf9095e9cb/third_party/sqlite/README.md)
has for it, whose README says what each does. Bazel takes patches from the root
project alone, so that bedrock's own do not count here. ringwork's VFS needs
them, as its connections share the index of the log between threads, and does
not compile without them.

A module that depends on dircachefs, and compiles it, needs copies of its own.

## Pin

- Version: bedrock 0f6131b, for SQLite 3.53.4.
- URL: `https://github.com/eatnumber1/bedrock`, `third_party/sqlite/`.
- Obtained: copied from a checkout of that commit, 2027-01-01.

| File | sha256 |
| --- | --- |
| `0001-atomic-accesses.patch` | `4d84b8e39c1075ced0b3a318270ce586a120b99430fd8ffd3be8b3c732f16bf4` |
| `0002-list-the-pages-under-the-lock.patch` | `c992a44fbf45c049ffc286f7d4f8227238c336bfcb091d8e9d136e44a059081d` |
| `0003-copy-the-header-by-words.patch` | `a1ddc60466143edf7dfff6cc0a722d0882ce70b32c25029753b5edbe33c21d8f` |
| `0004-number-each-header-write.patch` | `843967b1bf5c8946126d54450a2e375c6b00de0a84c5e7928c2fbac3010bb7df` |

## Updating the pin

When bedrock's commit in `MODULE.bazel` moves and its `third_party/sqlite/` has
changed, copy the `.patch` files again, name each in the
`single_version_override` of `MODULE.bazel`, and correct the section above.
`patch_copies_test` fails while a copy is not bedrock's.
