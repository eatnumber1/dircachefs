# F288: pin BoringSSL for SHA-256 (survey)

Researched by: qwen3.8-27b on yubaba (yubaba/qwen3.8-27b) for the local-file
parts (lane-14/.review/F288-survey/), and claude-haiku-5-5 (foreman-6) for the
registry and GitHub facts, fetched in this session.
Fact-checked by: gemini-3.8-flash-high on agy (cross-family; PASS).

## Question

F288 pins BoringSSL in MODULE.bazel at an exact version and replaces
third_party/debian/sha256.h's hand-written SHA-256 with BoringSSL's. This note
gives the registry facts, the SHA-256 API, the licence and the build issues,
and marks what could not be verified. Nothing is built.

## 1. Central Registry: module, newest version, source

- The module is `boringssl`. Its metadata lists 32 versions, and the newest is
  the one named in this URL:
  https://bcr.bazel.build/modules/boringssl/metadata.json
- Its source entry is at
  https://bcr.bazel.build/modules/boringssl/0.20261020.0/source.json . It gives
  the release tarball [tarball][t],
  an `integrity` of `sha256-+0Oqx/vTI8nfofRf6SocARQkM8BbI/409h1rqLE7ZC4=`,
  a `strip_prefix` naming the same version directory as that tarball, and
  no `patches` field.
- The MODULE.bazel line takes the newest version named in the URL above:
  `bazel_dep(name = "boringssl", version = "<newest version>")`. The lane's
  MODULE.bazel has no boringssl line today (survey, lane-14 MODULE.bazel).
- The survey's `0.20260929` (its claim of "current") is one version older
  than the newest; its integrity is UNVERIFIED here.
- The local Bazel cache holds a `boringssl` entry from gloop's resolution
  (survey). That is a leftover, not a pin.

## 2. SHA-256 API

The GitHub header https://raw.githubusercontent.com/google/boringssl/0.20261020.0/include/openssl/sha.h
covers SHA-1 and includes sha2.h (quoted:
`#include <openssl/sha2.h>  // IWYU pragma: export`).
The SHA-256 declarations are in https://raw.githubusercontent.com/google/boringssl/0.20261020.0/include/openssl/sha2.h :


```c
OPENSSL_EXPORT int SHA256_Init(SHA256_CTX *sha);
OPENSSL_EXPORT int SHA256_Update(SHA256_CTX *sha, const void *data, size_t len);
OPENSSL_EXPORT int SHA256_Final(uint8_t out[SHA256_DIGEST_LENGTH], SHA256_CTX *sha);
OPENSSL_EXPORT uint8_t *SHA256(const uint8_t *data, size_t len, uint8_t out[SHA256_DIGEST_LENGTH]);
#define SHA256_DIGEST_LENGTH 32
```

Line numbers are UNVERIFIED: the fetched pages came back without them. The
one-shot SHA256 and the streaming trio are the two usage paths.

## 3. Licence

The LICENSE file at https://raw.githubusercontent.com/google/boringssl/0.20261020.0/LICENSE
begins "Apache License" and "Version 2.0, January 2004": Apache-2.0. The
survey's local copy of the registry's MODULE.bazel header also says Apache-2.0.
docs/licenses.md's boringssl row is marked unverified (not fetched); this
fetch is the first evidence of its licence.

## 4. Build issues (clang, -Werror, .bazelrc)

- The lane's .bazelrc line 49 excludes every external source from `-Werror`
  (comment at .bazelrc:40-48), so BoringSSL's sources build without it.
- `--linkopt -Wl,--fatal-warnings` (.bazelrc:54) still applies to every link.
- Precedent for silencing one external repo's warning: .bazelrc:63-64.
- The only BoringSSL build fix found is toolchains_llvm's patch for its own
  tests (a single_version_override in its tests MODULE; survey). It concerns
  toolchains_llvm's tests, not the lane's build.
- No other BoringSSL clang or -Werror issue was found in the local evidence.
  The web was not searched for issue reports (UNVERIFIED for others).

## 5. SBOM (F269)

The survey read tools/sbom/sbom.py and tools/sbom/pins.json and says that once
a boringssl `bazel_dep` exists, sbom.py's build() raises for a `bazel_dep`
with no pins.json entry. So F288 must add one, or //tools/sbom:sbom_test
breaks. This was read from the files, not run (UNVERIFIED until tested).

## Not built

No MODULE.bazel, BUILD, sha256.h or SBOM change. F288's code and tests come
after this note is merged.

[t]: https://github.com/google/boringssl/releases/download/0.20261020.0/boringssl-0.20261020.0.tar.gz
