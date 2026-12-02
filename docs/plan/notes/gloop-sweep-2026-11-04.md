# gloop sweep: which other parts of gloop might be allowlisted (2026-11-04)

Researched by: ollama-cloud/glm-5.3
Fact-checked by: openai/gpt-6.1-sol

By Milner (foreman-12) for Main and russ. Authored by GLM 5.3 (Ollama Pro, a
labour-grade model), fact-checked by GPT 6.1 Sol (OpenAI, a different family),
whose 32 corrections and qualifications are applied below (the checker's
report is a scratch file; its totals are in section 6). Research for russ's
provisional ruling of 2026-11-03 ("adopt only parts of gloop, on an
allowlist-only basis"), job 3: a sweep of `gloop/util/gtl`, `gloop/strings` and
the pure-library parts of `gloop/util`, ranked by usefulness. This note states
no conclusion; whether to adopt anything is russ's call (F436).

## The report (GLM 5.3)

Read-only research for the dedup effort, F436 ("adopt gloop";
docs/plan/followups/F436.tsv, "Adopt gloop (russ, 2026-11-03: 'I'd like to adopt
https://github.com/abseil/gloop into our project ...')"), under russ's
provisional ruling of 2026-11-03: allowlist-only adoption, with agents bringing
allowlist requests backed by full research. No tracked file changed; no commit
made; no Bazel command run (the job forbids building: nothing was built or
tested). `gloop/util/gtl/interval.h` is
excluded (job 2 owns it).

Citation conventions:
- `gloop/...` is gloop 20260708.rc1 (our pin; the archive URL and sha256 are
  in the survey note), extracted and hash-verified.
- `gloop@20261006.0/...` is the BCR asset of the newest final.
- `absl/...` is abseil-cpp 20260817.0 as the author read it in Bazel's
  repository cache (confirmed by its `MODULE.bazel`, "version =
  \"20260817.0\""). The BCR archive (integrity `sha256-9+BRed85...`) is
  extracted and hash-verified for the checker.
- Ours are relative to the repo root. Counts come from the Grep tool over the
  named paths (the tool reports the match total; a "500+" means the result list
  was truncated at its limit).

### 1. Cross-cutting facts every candidate inherits

**1.1 The `#error` gate and the missing flag.** Every candidate header
checked here begins with `#include "gloop/enforce_gloop_support.h"` (e.g.
gloop/strings/escaping.h:18, gloop/util/gtl/top_n.h:18; not every gloop header
does: base/file_toc.h and examples/example/example.h do not), and the root
target is a header-only library (gloop/BUILD:36-42,
`hdrs = ["enforce_gloop_support.h"]`). The gate requires: Clang >= 21
(enforce_gloop_support.h:35-37, "Gloop requires Clang 21 or later."), C++20
(:39-41), 64-bit x86-64/ARM64 Linux (:63-67), kernel headers >= 6.6 (:69-71, a
compile-time test of `LINUX_VERSION_CODE` in the UAPI header, not a runtime
probe), libc++ >= 21 (:85-89), glibc >= 2.39 (:91-94), unsigned char (:100-101,
`static_assert((char)-1 > 0, "Gloop does not support signed chars (use -funsigned-char)")`)
and no exceptions (:103-105, "Gloop does not support exceptions (use
-fno-exceptions)"). Our toolchain satisfies everything except
`-funsigned-char`: clang 22.1.8, `cxx_standard = {"": "c++20"}`,
`stdlib = {"": "builtin-libc++"}` (MODULE.bazel), sysroot glibc 2.41 and
linux-libc-dev 6.12 (MODULE.bazel). `-fno-exceptions` is set for every target
and host C++ build by `.bazelrc` (`build --cxxopt=-fno-exceptions` and
`build --host_cxxopt=-fno-exceptions`, row F471, dated 2026-11-03 and
open). `-funsigned-char` is
still set nowhere: the other `.bazelrc` copts are `-D_FILE_OFFSET_BITS=64`
(.bazelrc), the per-file warning filters (`--per_file_copt` rows of
`.bazelrc`) and sanitizer/coverage flags -- grep found no other;
dcfs/BUILD.bazel copts are `["-O2"]` only (dcfs/BUILD.bazel). So every
allowlist entry needs one new copt (or a toolchain-wide flag decision), which
is one request to russ, not a workaround. (Whether the gloop targets then
compile is UNVERIFIED: nothing was built.)

**1.2 The module graph.** Our MODULE.bazel has no `gloop` entry (grep for
"gloop": no matches). gloop is in the graph only as abseil-cpp's visibility-only
dep -- read in the fetched abseil MODULE.bazel: "Gloop is NOT a dev_dependency,
but should never be used directly. It is only included here / so that we can
give visibility into Abseil internals." with
`repo_name = "do_not_use_for_gloop_visibility_only"` (:51) and
`version = "20260708.rc1"` (:50). Adopting any target therefore needs our own
`bazel_dep(name = "gloop", ...)`; with the recommended re-pin to 20261006.0
(which declares exactly our abseil pin:
bcr.bazel.build/modules/gloop/20261006.0/MODULE.bazel:7,
`bazel_dep(name = "abseil-cpp", version = "20260817.0")`, versus rc1's
20260107.1 at bcr.bazel.build/modules/gloop/20260708.rc1/MODULE.bazel:7 whose
abseil `git_override` of a patched fork, :33-38, is inert for non-root modules).
I verified that every Abseil label gloop's in-scope closures reference exists in
the fetched 20260817.0: `absl/meta:requires` (absl/meta/BUILD.bazel:65),
`absl/types:any_span` (absl/types/BUILD.bazel:126),
`absl/strings:generic_printer` (absl/strings/BUILD.bazel:1620),
`absl/base:prefetch` (:965), `throw_delegate` (:434), `iterator_traits_internal`
(:1057), `hardening` (:81), `absl/log/internal:container`
(absl/log/internal/BUILD.bazel:562), `absl/container:common` (:717), `layout`
(:921), `node_slot_policy` (:671), `raw_hash_map` (:697), `raw_hash_set` (:782),
`hash_function_defaults` (:457), `container_memory` (:420), `btree` (:1169),
`linked_hash_map` (:1351), `absl/debugging:demangle_rust`
(absl/debugging/BUILD.bazel:329), `absl/strings:internal`
(absl/strings/BUILD.bazel:125), `resize_and_overwrite` (:151), `charset` (:499),
`cord` (:678). One carried caveat stays UNVERIFIED: whether abseil's visibility
grant still behaves when gloop resolves above abseil's declared pin (survey,
docs/plan/notes/gloop-survey-2026-11-03.md).

**1.3 Banned symbols -- which binary, and what that means.** The bans apply to
the shipped `//dcfs:main_static` (tools/banned_symbols.txt; the gate is an
aspect that collects first-party objects into a manifest,
tools/first_party_objects.bzl and the `linked_objects` rule in
tools/BUILD.bazel, over that binary only). "No intentional crashes: no `CHECK`,
`LOG(FATAL)` or `abort()` in production" (docs/rules/index-code.md); the
fastbuild defines no NDEBUG, so "CHECK*, QCHECK*, DCHECK* (a CHECK in this
fastbuild)" and `assert` are live (tools/banned_symbols.txt:__assert_fail;
"the fastbuild does not define NDEBUG"). Existing allow lines cover Abseil's own
objects (tools/banned_symbols.txt:abseil-cpp+), not gloop+'s -- so any gloop
header whose CHECK/assert/abort instantiates into the daemon is a candidate
banned-symbols failure unless russ approves a new allow line (whether the
instantiated function survives into an object was not checked, and
tools/banned_symbols.txt:__assert_fail permits some assertions in Abseil header
functions). The verdicts below therefore
keep such targets out of the daemon; tools/ and tests are outside the scanned
binary. That is the scanner's scope only: the crash rule
(docs/rules/style/no-intentional-crashes.md) covers production dcfs/, bench/ and
shipped tools/*.c, and C++ style applies to tools and tests
(docs/rules/style/host-tooling-has-style.md). Licences: `@@gloop+` is already
declared Apache-2.0 (tools/licenses.json), and gloop+ is already in the
shipped-deps golden (dcfs/shipped_deps.txt) and counted "linked"
(tools/repo_shape_libraries.txt) -- adopting targets adds no new library
(one-copy rule, docs/rules/style/one-copy-of-each-library.md).

**1.4 Werror scope.** External repositories build "with their own flags only"
(.bazelrc); gloop objects would not come under our warnings-as-errors, while our
own `.cc` that include gloop headers stay under them (the per_file_copt regex
includes everything not excluded, .bazelrc).

1.5 rc1 -> 20261006.0 deltas in this scope (measured with `diff -rq` between the
two extracted trees; the checker did not reproduce the whole-tree comparison, so
the inventory is UNVERIFIED): gtl -- `BUILD`, `interval.h`, `intervalmap.h`,
`string_hash_map.h`, `string_hash_set.h`, `subspan.h`, `circularbuffer.h`,
`c_memset.h` differ, and `small_map.h`(+target), `compare.h`,
`manual_constructor.h`, `c_memcmp.h`, `c_memcpy.h`, `c_memmove.h` are new;
strings -- `BUILD`, `escaping.{h,cc}`, `bytestream.h`, `hex_ascii_dump.{h,cc}`,
`human_readable.cc`, `memblock.h`, `memutil.{h,cc}`, `numbers.{h,cc}`,
`si_prefix.cc`, `split.cc`, `strip.{h,cc}`, `cord_bytestream.{h,cc}` differ;
util/endian -- `BUILD`, `endian.h` differ, `byte_range_traits.h` new; util/math
-- `BUILD`, `mathutil.h` differ; util/intops is byte-identical. Every verdict
below was read at rc1 and must be re-verified line-by-line at whichever pin is
adopted. Spot-check of the biggest new candidate:
`gloop@20261006.0/gloop/util/gtl/BUILD:550-562` (`small_map`, deps `:compare` ->
`absl/types:compare`, `:heterogeneous_lookup`, `:manual_constructor`,
`:stl_util`, enforce, absl base core_headers/nullability) with runtime
`assert(using_full_map())` at gloop@20261006.0 small_map.h:736,740 -- same shape
as the rc1 rows (tools-only, nothing today).

### 2. Rejected on closure (first offending hop)

| target | BUILD | first offending hop |
|---|---|---|
| `gloop/util/gtl:unique_array` | gtl/BUILD:670-684 | `@tcmalloc//tcmalloc:malloc_extension` (:682) -> tcmalloc; also `LOG(FATAL) << "Bug in UniquePtr..."` (unique_array.cc:36) |
| `gloop/strings:arena-string` | strings/BUILD:33-43 | `//gloop/base:arena` (:38) -> `@tcmalloc//tcmalloc:malloc_extension` (base/BUILD:1715) |
| `gloop/strings:keyed_intern_table` | strings/BUILD:370-383 | `//gloop/base:arena` (:376) -> tcmalloc (base/BUILD:1715) |
| `gloop/util/intervaltree:intervaltree` | intervaltree/BUILD:25-39 | `//gloop/base:arena` (:33) -> tcmalloc (base/BUILD:1715); also `absl/log:die_if_null` (:37). Relevant to job 2: gloop's overlapping-interval tree is unavailable without the tcmalloc arena |
| `gloop/util/coding:coding` (varint/coder/huffman) | coding/BUILD:46-80 | `@tcmalloc//tcmalloc:malloc_extension` (:78) -> tcmalloc; also `//gloop/util/hash` (:69) |

(`gloop/util/gtl:message_hasher` is also out: `@protobuf//:protobuf_lite` and
`@protobuf//src/google/protobuf/io` at gtl/BUILD:1157-1158 -> protobuf; listed
here for completeness though it was already dead in job 1's scope.)

### 3. Ranked candidates

Ranking is by usefulness -- call sites or hand-rolled helpers each could serve,
measured by grep where a search was defined (evidence per row; row 13 defines
no search, row 19 rests on inspection, and row 21's grep would not show the
absence it claims). The honest headline: no candidate is both rule-clean for
the daemon and useful at scale; the eight ALLOW WITH CONDITIONS rows (rows 1-8)
are the only ones worth an allowlist entry, and only row 6 of them serves
more than a handful of sites today (its std::getenv sites). Row 4 counts
InodeId sites a strong type would touch, but its cell says "nothing today"
and that nothing requests it. The closure cells list the hops read, not the full
recursive closure (the checker notes, for example, that row 15's route through
util/bits also reaches gtest_prod, and row 19's through mathutil other Abseil
deps).

| # | target (BUILD cite) | closure (hops) | banned symbols in closure | would replace / serve | verdict |
|---|---|---|---|---|---|
| 1 | `gtl:unaligned` (gtl/BUILD:618-627) -- memcpy+`absl::bit_cast` unaligned load/store ("It does not matter whether 'data' is properly aligned for T or not", unaligned.h:36-38) | `:unaligned_internal` (BUILD:629-640) -> `:requires` (BUILD:477-484) -> `absl/meta:requires`; + enforce, `absl/base`, `absl/meta:type_traits` | none (verified by grep over unaligned.h/unaligned_internal.h/requires.h) | the only hand-rolled byte-order code in the daemon: dcfs/file_handle.cc:Serialize (`out.push_back(static_cast<char>((type >> (8 * i)) & 0xFF));`) and dcfs/file_handle.cc:Parse (the parse loop), dcfs/device_id.cc:Serialize and dcfs/device_id.cc:Parse -- 4 sites, 2 files | **ALLOW WITH CONDITIONS** |
| 2 | `util/endian:endian` (endian/BUILD:28-45) -- `LittleEndian/BigEndian::FromHost/ToHost/Load/Store` | `base:port` (base/BUILD:831-839 -> enforce + absl base:core_headers), `base:uword` (:1339-1344 -> enforce), `gtl:unaligned` (row 1), absl base/core_headers/log/numeric:bits/numeric:int128 | `endian-fp.h` only: `LOG(FATAL) << "Unknown floating point size"` (:68, :83) -- a separate header in the same target; endian.h itself has `assert(len <= 8);` in its variable-length stores and loads (endian.h:355,627,645) | same 4 sites; but the swap primitive is already Abseil's: gbswap_* are `ABSL_DEPRECATE_AND_INLINE` wrappers over `absl::byteswap` (endian.h:48-82), and `absl::endian` is catalogued (docs/abseil-utilities.md, "0 / 0" users) | **ALLOW WITH CONDITIONS** (never include endian-fp.h in the daemon; name the fixed-width operations used, since endian.h has asserts of its own) |
| 3 | `gtl:stl_util` (gtl/BUILD:522-533) -- `STLSortAndRemoveDuplicates` etc. ("Sorts and removes duplicates from a sequence container", stl_util.h:69-71) | `:requires` (->absl/meta:requires), enforce, absl base:core_headers, base:nullability, meta:type_traits, strings:resize_and_overwrite | runtime `assert(std::is_sorted(...))` etc. (stl_util.h:597-600, 661-664, 722-725, 792-795, 858-861, 904-905, 929; `assert(ptr)` :540) | exactly one hand-rolled instance (a selected `STLSortAndRemoveDuplicates` is only sort/unique/erase, stl_util.h:69-83; whether a ban fires for an instantiation is UNVERIFIED): test/qemu/pressure_probe.cc (`absl::c_sort(cpus); cpus.erase(std::unique(...))`) | **ALLOW WITH CONDITIONS** (tools/tests only; assert bars the daemon) |
| 4 | `util/intops:intops` (intops/BUILD:30-56) -- `strong_int.h` (typed integers), `lossless_convert.h`, `safe_int.h`, `saturated.h` | `base:port`, `floatops:castops` (floatops/BUILD:28-33 -> enforce), `symbolize:demangle` (symbolize/BUILD:57-67 -> `absl/debugging:demangle_rust`), absl base:core_headers, log, meta:type_traits, numeric:int128, status, status:statusor, strings, strings:str_format, strings:string_view | strong_int.h and lossless_convert.h: **clean** (static_asserts and comments only); `saturated.h` has `abort()` (:296, :310, :330, :359, :363); `safe_int.h` `LOG(FATAL)` in the opt-in policy (:291, :295) | nothing today: dcfs's ids are bare typedefs (`using InodeId = int64_t;` dcfs/metadata_cache.h:InodeId; 500+ InodeId sites, grep truncated). This is the one capability **Abseil lacks**, but adopting it is a type-safety design change, not a dedup; nothing requests it | **ALLOW WITH CONDITIONS** (strong_int.h/lossless_convert.h only; saturated.h and the LogFatal policy stay out of the daemon; `strong_containers` is a separate target with DCHECKs, strong_vector.h:102-298, tools only) |
| 5 | `gtl:flat_map` / `gtl:flat_set` (gtl/BUILD:179-190 / :214-223) -- sorted-vector ordered maps (a family neither of Abseil's two is) | `:flat_internal` (BUILD:152-164), `:heterogeneous_lookup` (:277-287), `:iterator_adaptors` (:385-396) -> `:compressed_tuple` (:80-87), `:requires`; `:unchecked_tags` (:661-668); absl base:core_headers, base:throw_delegate, container:compressed_tuple, container:common, meta:type_traits, meta:requires, strings:cord, strings:string_view | `flat_internal.h:95 std::abort();` in `abort_duplicate_entry` (:93-105), reached through `fixed_flat_map_of`/`fixed_flat_set_of` via VerifyUnique (flat_map.h, flat_set.h); the tagged constructors themselves reach `assert(check_invariants())` (flat_internal.h:631-638) -- flat_map.h:179-181: "The constructed container MUST be strictly ordered and not contain any duplicates. If not, the behavior is undefined (and the ordering is verified with assert() in debug builds)." | nothing in the daemon (absl::flat_hash_map everywhere: dcfs/dir_cache_fs.h:written_); could migrate the ordered maps in tools/testonly (tools/gate_trace_validate.cc:CollectActions, dcfs/testonly/trace_recorder.h:Frame, dcfs/testonly/cost_counter.h:Counts) -- but the catalogue advises `absl::btree_map/btree_set` for those (marked adv., not a rule) (docs/abseil-utilities.md) | **ALLOW WITH CONDITIONS** (tools/tests only; do not request a daemon allow line for the abort) |
| 6 | `gtl:env` (gtl/BUILD:124-136) -- `GetEnv` returning `optional<string>` | enforce, absl base:core_headers, strings, **synchronization** (its pthread waits are already allowed for Abseil's own objects, tools/banned_symbols.txt:pthread_cond_clockwait) | none in env.{h,cc} | 38 `std::getenv` sites, 35 in `*_test.cc`/`testonly/` and three in test/qemu/pressure_probe.cc (dcfs/backing_test.cc:SetUp, dcfs/dir_cache_fs_test.cc:SetUp, test/qemu/cost_collection_test.cc:OrdinaryDiskGuestHasNoAttribution, ...) -- and its selling point is google3 threading: "All of the GTL GetEnv() and SetEnv() calls are guarded by a global mutex" (env.h:34-35), moot in a single-threaded daemon that reads no env | **ALLOW WITH CONDITIONS** (tests/tools only; low value) |
| 7 | `gtl:intrusive_list` (gtl/BUILD:358-368) | enforce, absl base:core_headers, base:prefetch, log:check, types:span | `DCHECK_EQ` in pop_front and pop_back (intrusive_list.h:288,305); :98 is only a comment | nothing today: no intrusive lists in the tree (an `intrusive` search finds zero matches in dcfs, tools, bench and test) | ALLOW WITH CONDITIONS (nothing today) |
| 8 | `gtl:circularbuffer` (gtl/BUILD:1114-1123) | `:container_logging` (:101-108 -> absl log/internal:container), enforce, absl algorithm:container, log:check | asserts at circularbuffer.h:173,187,272,285; `CHECK_GT` :201,209; CHECKs :334,342,447; DCHECKs :247,252,316,319,325,328 | nothing today (no custom circular-buffer container; ring-buffer formats are decoded in test/qemu/flight_decoder.h and tools/nfs_stock_trace.cc) | ALLOW WITH CONDITIONS (nothing today) |
| 9 | `gtl:string_hash_map` / `string_hash_set` (gtl/BUILD:752-767 / :1000-1011) -- node-based, pointer-stable string-keyed hashes | enforce + absl container:container_memory, hash_function_defaults, layout, node_hash_map/node_slot_policy, raw_hash_map (set: raw_hash_set), memory, strings:string_view | none | nothing today: the three string-keyed maps -- dcfs/sqlite.h:statement_cache_, dcfs/backing.h:Populated (its `entries` member) and dcfs/errno.cc:kNamesToErrors -- are `absl::flat_hash_map`, which already gives "heterogeneous string lookup by string_view" (docs/abseil-utilities.md); no site needs pointer stability (UNVERIFIED: lifetimes were not examined) | REJECT (second copy of a capability Abseil gives) |
| 10 | `gtl:intervalmap` (gtl/BUILD:832-843) / `gtl:interval_set` (gtl/BUILD:320-334) | intervalmap: `:heterogeneous_lookup`, enforce, absl base:nullability, container:btree, container:compressed_tuple, log:check. interval_set: + `:container_logging`, `:interval` (gtl/BUILD:289-301 -- **job 2's target**), absl algorithm:container, container:btree, log, log:check, types:span | intervalmap.h: `CHECK(comp(K(start), limit));` :644, `CHECK(!comp(start, prev->limit));` :651, `CHECK(...)` :851, DCHECKs :524-704; interval_set.h: `CHECK(x != nullptr);` :799, DCHECKs :867-985 | nothing today: the daemon tracks dirt at whole-file granularity (`written_` maps, dcfs/dir_cache_fs.h:written_; no byte-range structures -- grep for interval/extent in non-test dcfs found copy_file_range plumbing and unrelated `sync_interval` matches in dir_cache_fs). intervalmap is "a map from interval to value ... None of the kept intervals are overlapping" (intervalmap.h:21-23) -- the non-overlapping cousin of job 2's interval | REJECT for now (defer to job 2; CHECKs bar the daemon) |
| 11 | `gtl:top_n` (gtl/BUILD:572-579), `gtl:heapqueue` (:251-259), `gtl:priority_queue_util` (:455-459), `gtl:intrusive_heap` (:868-876) | top_n: enforce + absl log:check; heapqueue: `:priority_queue_util` + log:check; intrusive_heap: enforce + log:check | top_n.h `CHECK(!empty());` :288, `CHECK(output);` :340, :353; heapqueue.h `DCHECK(!heap_.empty());` :229-366; priority_queue_util.h `assert(hole < size);` :71; intrusive_heap.h `CHECK(!empty());` :138, `CHECK(Contains(t));` :158, :169 | nothing today: zero matches for the two spellings (grep for `std::priority_queue\|std::make_heap` over the lane: no matches) | REJECT (nothing to serve) |
| 12 | `gtl:generic_printer` (gtl/BUILD:787-794), `gtl:container_logging` (:101-108), `gtl:c_memset` (:1195-1204) | generic_printer -> absl strings:generic_printer; container_logging -> absl log/internal:container; c_memset -> absl algorithm:container, base:core_headers, base:hardening | `c_memset_n` calls `HardeningAssertLE`, which begins with `ABSL_ASSERT` (c_memset.h:74-76, absl/base/internal/hardening.h:102-107); the other overloads are unchecked | nothing today: logging goes through `AbslStringify` (docs/abseil-utilities.md), and the tree has no container fills (no `absl::c_fill` use was found) | REJECT (nothing today) |
| 13 | building blocks: `gtl:map_view` (:419-427), `set_view` (:486-495), `iterator_adaptors` (:385-396), `iterator_range` (:730-739), `subspan` (:1030-1038), `comparator` (:51-59), `compressed_tuple` (:80-87), `requires` (:477-484) | per BUILD cites; all end at enforce + listed absl targets (verified to exist, section 1.2) | `assert(...)` in map_view.h:138 and associative_view_internal.h:522-532, :651, :675 | nothing today (no search was defined for these idioms: UNVERIFIED) | REJECT (nothing today; only `iterator_adaptors`, `compressed_tuple` and `requires` are shared with the flat_map route; the rest are not adopted by rows 5/9) |
| 14 | `gtl:switch` (gtl/BUILD:551-558), `gtl:typeid` (:598-602) | switch -> enforce + absl utility; typeid -> enforce only | switch.h runtime asserts :143-297 (`assert(idx == From);`); typeid.h `static std::atomic<size_t> value_;` :103-107 -- a global mutable, against "`Context &ctx` first, no globals or `thread_local`" (docs/rules/index-code.md) | nothing today | REJECT |
| 15 | `gtl:value_or_die` (:703-715), `gtl:lazy_static_ptr` (:895-904), `gtl:lockfree_hashmap` (:932-940), `gtl:float128` (:1054-1069) | value_or_die -> absl status/statusor/log; lazy_static_ptr -> absl base/nullability/utility; lockfree_hashmap -> `:lockfree_hashtable_internal` (:942-958: `:compressed_tuple`, `:hashtable_common` (:988-998), `//gloop/util/bits`, absl flat_hash_map, synchronization); float128 -> absl int128/strings/str_format + `@googletest//:gtest_prod` (:1067) | value_or_die.cc:33-35 `LOG(FATAL).AtLocation(loc) << "ValueOrDie on empty value.";` -- a direct hit on docs/rules/style/no-intentional-crashes.md; lazy_static_ptr.h:33-35 "a safe version of global/static object with non-trivial c-tor" (no-globals conflict); lockfree_hashtable_internal.h:111 `std::atomic<Node*> link;` (:165, :464, :772), `CHECK(...)` :686, hashtable_common.h:144 `LOG(FATAL)`; float128.cc:379 `std::abort();` | nothing today: `ValueOrDie` competes with our never-crash `ASSIGN_OR_RETURN`; lock-free is for concurrent writers, and "ban pthread_create \| single-threaded by design (one allowed when the notifier thread arrives)" (tools/banned_symbols.txt:pthread_create) | REJECT (rule conflicts) |
| 16 | strings, clean-deps group: `strip` (strings/BUILD:730-741), `string_view_utils` (:759-770), `memutil` (:447-455) + `case` (:102-113) | strip -> absl base:core_headers, strings, charset, string_view; string_view_utils -> absl base:core_headers, base:nullability, strings, string_view; memutil -> absl strings; case -> `:memutil` + absl hash, strings, string_view | none in strip/string_view_utils; memutil.cc:45 `std::atomic<char> kMemcasecmpDither(0);` (a global) | nothing today: zero case-insensitive compares in the tree (grep for `strcasecmp\|EqualsIgnoreCase\|memcasecmp`: no matches), and the catalogue already answers the need with `absl::EqualsIgnoreCase` (docs/abseil-utilities.md); strip's extras are things like `StripMarkupTags` (strip.cc:60) | REJECT (nothing today) |
| 17 | strings, second-copy group: `split` (:680-696), `join` (:338-351), `numbers` (:504-519), `util` (:791-804) | split -> `:util`, `//gloop/base:strtoint` (base/BUILD:1123-1129 -> enforce only), absl base:nullability, raw_logging_internal, log, log:check, strings, charset, string_view; join -> absl core_headers, log:check, strings, resize_and_overwrite, string_view, types:span; numbers -> `:string_view_utils`, `:util`, `//gloop/base:fprint` (base/BUILD:1571-1576 -> enforce only), absl raw_logging_internal, int128, strings; util -> `:string_view_utils`, absl algorithm:container, raw_logging_internal | split.cc:94-95 `assert(source);` `assert(delim);` (:165-166); join.cc:61-62 `CHECK(output);` `CHECK(output->empty());`; numbers.cc:709 `ABSL_RAW_LOG(`, :1103-1104 `ABSL_RAW_CHECK`; util.cc:311, :418 `ABSL_RAW_CHECK`, util.h:493 `assert(i < 100);` | **233** matching lines (235 occurrences) of `absl::StrSplit`/`absl::StrJoin` already in the tree (grep count over dcfs+tools+bench+test), and `absl::SimpleAtoi`/`from_chars` are the catalogued answers (docs/abseil-utilities.md) | REJECT (second copy of Abseil, which the tree already uses at scale) |
| 18 | `strings:escaping` (:184-199) | enforce + absl base:core_headers, base:nullability, log, log:check, strings, charset, resize_and_overwrite, string_view | escaping.cc:217 `assert(absl::ascii_isxdigit(...))` | nothing today: `dcfs/escape.h` "is the one escaping for logs" (dcfs/escape.h) and hex/base64/percent are Abseil's (docs/abseil-utilities.md). See section 4 -- the format mismatch is now verified, not UNVERIFIED | REJECT |
| 19 | strings, nothing-today group: `human_readable` (:291-306), `si_prefix` (:649-663), `numberformat` (:475-487), `hex_ascii_dump` (:235-245), `host_port` (:261-272) | human_readable -> `:si_prefix` -> `//gloop/util/math:mathutil` (math/BUILD:134-149) -> `:mathlimits` (:113-120); numberformat -> `util/math:fastmath` (:57-65); hex_ascii_dump -> absl log:check, strings, str_format; host_port -> `:numbers`, `:util` | human_readable.cc:237, :296, :339 `CHECK(unit < units + ABSL_ARRAYSIZE(units));`; si_prefix.cc:193, :203 DCHECK; hex_ascii_dump.cc:87 `CHECK(HexASCIIDumpToString(...))` inside `HexASCIIDumpToStringOrDie` (:84) | nothing found by inspection (not an exhaustive search): no human-size formatting or parsing (bench/process.cc parses /proc's fixed KiB by hand), no hex dumps, no host:port in a filesystem daemon | REJECT |
| 20 | strings, flags/IO-adjacent group: `bytestream` (:70-83), `cord_bytestream` (:149-164), `memblock` (:404-424), `ostringstream` (:567-572), `serialize` (:587-608) | serialize -> `:numbers`, `util/endian`, `gtl:stl_util`, absl base, core_headers, dynamic_annotations, functional:function_ref, log:check, meta:type_traits, numeric:bits, int128, strings, resize_and_overwrite, string_view; cord_bytestream/memblock -> absl flags:flag among others | bytestream.cc:71-72, :92-93, :120-121, :157-158 `ABSL_RAW_CHECK`; memblock.cc:484-487 `CHECK`, PCHECK :444-461; ostringstream.cc:30, :37 `assert(s_);`; serialize.h:374, :425 `CHECK(result != nullptr);` | **flags we do not set**: `ABSL_FLAG(int, copy_sharing_threshold, 512, ...)` (cord_bytestream.cc:38), `ABSL_FLAG(uint64_t, mmappedmemblock_munmap_pages_per_call, ...)` and `...madvdontneed...` (memblock.cc:70, :78) -- the daemon takes no Abseil flags (tools/banned_symbols.txt:ParseCommandLine). serialize has no user: the on-disk format is SQLite (dcfs/schema.sql, dcfs/sqlite.h) and file_handle has its own 4+bytes layout; ostringstream is advised against by the catalogue (marked adv.) ("std::ostringstream -> StrCat", docs/abseil-utilities.md) | REJECT |
| 21 | util rest: `bits` (bits/BUILD:28-42), `bit-copy` (:64-72), `math` rest (`constant_divisor` :29-38, `round` :167-179), `floatops` | bits -> absl base/config/core_headers, log:check, meta:type_traits, numeric:bits, numeric:int128, **`@googletest//:gtest_prod`** (:40) | `DCHECK_GT`/`DCHECK_GE` in bits.h (:229-230,243-244,274); none found in bit-copy.h | nothing today (UNVERIFIED): the quoted grep (`__builtin_ctz\|clz\|ffs\|absl::bit_width\|countl_zero`) matches 136 lines, mostly `ffs` inside `offset`, so it shows nothing; zero matches for named bit helpers would not show zero bit-twiddling either, and bits.h is largely a second copy of `absl/numeric/bits` (it includes it, bits.h:63). Note: a daemon closure through bits would pull the `@@googletest+//:gtest_prod` label, which is undeclared in tools/licenses.json (decl covers only `@@//`, abseil, gloop, protobuf, zlib, sqlite3, liburing, libfuse, numactl, xfstests, gawk -- tools/licenses.json) | REJECT (second copy + nothing today) |

### 4. The escape-format question, now verified

The survey left the Abseil-versus-ours escape difference "UNVERIFIED (Abseil's
source was not read)" (docs/plan/notes/gloop-survey-2026-11-03.md). I read the
fetched Abseil: `CEscapeInternal` (absl/strings/escaping.cc:326-369) escapes
"`\n`, `\r`, `\t`, `"`, `'`, `\`, and !absl::ascii_isprint()" (:324) -- CEscape
emits three octal digits (:354-357), CHexEscape emits `\xNN` (:348-352), and
only CHexEscape force-escapes a hex digit that follows a `\xNN` (:341-347, "if
we emit \xNN and the src character after that is a hex digit then that digit
must be escaped too"), so the encoders' output differs from ours; that alone
does not make it unacceptable to our decoder, which takes any byte as `\xNN`
(the literal `\x00\x61` decodes to NUL then `a`, where our encoder emits
`\x00a`). The real incompatibilities are Abseil's escaped apostrophe, which our
inverse has no case for, and CEscape's octal escapes, which it also lacks.
Abseil's `CUnescape` takes "Arbitrarily many hex digits" after `\x` (:189-190)
and 1-3 octal digits (:144-149). Ours is exactly
"\xNN" with two lowercase hex digits (dcfs/escape.h; dcfs/escape.cc), and
`UnescapeBytes` "accepts exactly what EscapeBytes can produce" (it also accepts
other hex spellings, such as `\x61` for `a`) (dcfs/escape.h). Neither gloop's
escaping (whose extra surface is Base32/QEncoding/BackslashEscape --
escaping.h:208-215, :274-438) nor Abseil's is a drop-in; keep ours. This also
matches the existing catalogue note "CHexEscape also escapes `'`, so it is not
a drop-in" (docs/abseil-utilities.md).

### 5. What I would bring to russ as allowlist requests

1. The shared prerequisites (one decision, not per-target): our own
   `bazel_dep(name = "gloop", version = "20261006.0")` (per the survey's pin
   recommendation, and it is the pin whose abseil dep matches ours,
   bcr.bazel.build/modules/gloop/20261006.0/MODULE.bazel:7), plus the
   missing flag from section 1.1. `-fno-exceptions` is already set (row
   F471); `-funsigned-char` is a visible, tree-wide semantic choice and
   should be ruled on explicitly, not slipped in as a copt.
2. Allowlist entries worth having (all conditional on 1, all to be re-verified
   line-by-line at the adopted pin): `gtl:unaligned`, `util/endian:endian`
   (without endian-fp.h in the daemon), `gtl:stl_util` (tools/tests only),
   `util/intops:intops` (strong_int.h/lossless_convert.h only),
   `gtl:flat_map`+`gtl:flat_set` (tools/tests only), `gtl:env` (tests/tools
   only), and `gtl:intrusive_list`/`gtl:circularbuffer` if a use ever appears
   (both carry runtime DCHECKs or CHECKs, rows 7 and 8).
3. No new banned-symbols allow lines: every rejected gloop target whose
   closure carries CHECK/DCHECK/assert/abort/LOG(FATAL) is kept out of
   `//dcfs:main_static` by its REJECT verdict; the conditional rows are kept
   out by their own conditions (tools/tests-only scope, named-header
   restrictions, or nothing today). The conditional rows that still carry such
   sites (including endian, intrusive_list and circularbuffer) need their
   per-API inventory first; requesting allow lines for them would buy nothing,
   because rows 1-21 serve nothing today or a handful of sites, except rows 6
   and 17, which cite more matching sites. Row 17's 233 lines count Abseil
   uses already in the tree, not sites gloop would serve. Rows 4 and 21 cite
   counts too (InodeId sites; lines of a grep this note marks UNVERIFIED), but
   each cell says "nothing today".
4. The negative result is itself the finding: the big-user helpers were job 1's,
   and they conflicted; this sweep's clean targets are either second copies of
   Abseil (which "reach for Abseil before writing a helper" already covers,
   docs/rules/style/reach-for-abseil.md) or containers for designs dcfs has not
   decided to have.

### 6. Unchecked and process

**UNVERIFIED (could not be read or not run):** every compile claim (nothing was
built; the one missing flag, `-funsigned-char`, makes today's compile fail
by construction); the
effect of gloop's `features = ["header_modules"]` (gloop/util/gtl/BUILD:23)
under our toolchain; whether abseil's visibility grant survives gloop resolving
above abseil's declared pin
(docs/plan/notes/gloop-survey-2026-11-03.md:4-release); 20261006.0-only
candidates beyond the `small_map`/`compare`/`manual_constructor` spot-checks;
the GitHub Releases page (API 403,
docs/plan/notes/gloop-survey-2026-11-03.md:4-release).

**The checker's own limits:** the author's tool-use history, diff measurements
and the API 403 are historical claims it could not verify; full recursive
closures, release byte comparisons and compilation were not checked. Checker
totals (units checked / confirmed without correction): section 1 27/24,
section 2 6/6, section 3 22/6, section 4 12/9, section 5 4/2, section 6 2/0.

**Process notes:** all reads of the extracted gloop trees, the repo, and the
Bazel external repositories were made with the Read/Grep/Glob tools only; the
two `diff -rq` commands ran inside `.review/scratch` (no bazel path named). One
deviation to disclose: early in the session I ran a Bash `ls` and a
directory-existence loop that named `~/.cache/bazel` paths -- they listed
directory names only, read no file contents, and were not refused by any hook;
every subsequent access to those trees used the Read/Grep/Glob tools as
required. No tracked file was modified.
