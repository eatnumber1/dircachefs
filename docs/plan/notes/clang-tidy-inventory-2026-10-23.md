# clang-tidy check inventory, 2026-10-23

Plan step 25.73 (russ, 2026-10-20: "do an inventory of all clang-tidy checks
and turn them on if appropriate for our project"). Slice 25.73a is this table
and the checks that report nothing on today's tree.

The pinned clang-tidy 23.1.8 (`@dcfs_llvm//:bin/clang-tidy`) lists 602
checks:

    clang-tidy --list-checks -checks='*'

`//tools:clang_tidy_inventory_test` runs that command and fails naming any
check with no row below and any row naming no check, and compares each row's
state with `clang-tidy --list-checks --config-file=.clang-tidy`.

States:

- `enabled`: `.clang-tidy` names the check.
- `enabled by glob`: only a wildcard of `.clang-tidy` (`google-*`, `abseil-*`,
  `bugprone-*`, `cert-*`, `concurrency-*`, `misc-*`, `modernize-*`,
  `performance-*`, `portability-*`, `readability-*`) turns it on.
- `to enable, N findings`: appropriate for dcfs, off until the N findings of
  today's tree (distinct file, line and column, over the full-tree pass of
  `//tools:style_checks_test`) are fixed, in a later slice.
- `off`: not appropriate for dcfs, with the reason.

Counts: 602 listed with LLVM 23.1.8 (604 with 22.1.8); 320 enabled before
slice 25.73a; 343 enabled after 25.73b's five checks; 348 enabled now (18
named, 330 by glob); 0 to enable with findings; 254 off with a reason.

Slice 25.72a (russ, 2026-10-20: "turn on
cppcoreguidelines-avoid-magic-numbers with the smaller list (0, 1, and 2)")
enables `cppcoreguidelines-avoid-magic-numbers`, with its 902 findings listed in
`tools/style_checks_allow.txt` (`magic-numbers-2026-10-23.md` counts them): 339
enabled (20 named, 319 by glob), 5 to enable with findings, 260 off with a
reason.

Checks that are an alias of another check give that check's name. A check with
no findings today was enabled when it suits dcfs: the cppcoreguidelines-*
checks for coroutines, virtual functions, member initialisation, move
operations and slicing, and fuchsia-header-anon-namespaces (Google style: no
unnamed namespace in a header).

Slice 25.73b fixed the findings of the five `to enable` checks and enabled
them. It also turned off the eight cppcoreguidelines-* checks that only alias
a check enabled under its primary name, so that each finding is reported once
(clang-tidy prints both names when both are on, as in
`[cppcoreguidelines-macro-to-enum,modernize-macro-to-enum]`):
c-copy-assignment-signature, explicit-virtual-functions, macro-to-enum,
narrowing-conversions, noexcept-destructor, noexcept-move-operations,
noexcept-swap and use-default-member-init. Each primary is `enabled by glob`.

| Check | State | Reason |
|---|---|---|
| `abseil-cleanup-ctad` | enabled by glob |  |
| `abseil-duration-addition` | enabled by glob |  |
| `abseil-duration-comparison` | enabled by glob |  |
| `abseil-duration-conversion-cast` | enabled by glob |  |
| `abseil-duration-division` | enabled by glob |  |
| `abseil-duration-factory-float` | enabled by glob |  |
| `abseil-duration-factory-scale` | enabled by glob |  |
| `abseil-duration-subtraction` | enabled by glob |  |
| `abseil-duration-unnecessary-conversion` | enabled by glob |  |
| `abseil-faster-strsplit-delimiter` | enabled by glob |  |
| `abseil-no-internal-dependencies` | enabled by glob |  |
| `abseil-no-namespace` | enabled by glob |  |
| `abseil-redundant-strcat-calls` | enabled by glob |  |
| `abseil-str-cat-append` | enabled by glob |  |
| `abseil-string-find-startswith` | enabled by glob |  |
| `abseil-string-find-str-contains` | enabled by glob |  |
| `abseil-time-comparison` | enabled by glob |  |
| `abseil-time-subtraction` | enabled by glob |  |
| `abseil-unchecked-statusor-access` | off | crashes clang-tidy 22.1.8 in its dataflow analysis of absl::StatusOr (statusor_internal.h), in any file that includes it. |
| `abseil-upgrade-duration-conversions` | enabled by glob |  |
| `altera-id-dependent-backward-branch` | off | Altera FPGA OpenCL rules; dcfs has no OpenCL. |
| `altera-kernel-name-restriction` | off | Altera FPGA OpenCL rules; dcfs has no OpenCL. |
| `altera-single-work-item-barrier` | off | Altera FPGA OpenCL rules; dcfs has no OpenCL. |
| `altera-struct-pack-align` | off | Altera FPGA OpenCL rules; dcfs has no OpenCL. |
| `altera-unroll-loops` | off | Altera FPGA OpenCL rules; dcfs has no OpenCL. |
| `android-cloexec-accept` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-accept4` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-creat` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-dup` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-epoll-create` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-epoll-create1` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-fopen` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-inotify-init` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-inotify-init1` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-memfd-create` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-open` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-pipe` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-pipe2` | off | Android platform rules; dcfs is not Android code. |
| `android-cloexec-socket` | off | Android platform rules; dcfs is not Android code. |
| `android-comparison-in-temp-failure-retry` | off | Android platform rules; dcfs is not Android code. |
| `boost-use-ranges` | off | Boost; dcfs uses Abseil, not Boost. |
| `boost-use-to-string` | off | Boost; dcfs uses Abseil, not Boost. |
| `bugprone-argument-comment` | enabled by glob |  |
| `bugprone-assert-side-effect` | enabled by glob |  |
| `bugprone-assignment-in-if-condition` | enabled by glob |  |
| `bugprone-assignment-in-selection-statement` | enabled by glob |  |
| `bugprone-bad-signal-to-kill-thread` | enabled by glob |  |
| `bugprone-bitwise-pointer-cast` | enabled by glob |  |
| `bugprone-bool-pointer-implicit-conversion` | enabled by glob |  |
| `bugprone-branch-clone` | enabled by glob |  |
| `bugprone-capturing-this-in-member-variable` | enabled by glob |  |
| `bugprone-casting-through-void` | enabled by glob |  |
| `bugprone-chained-comparison` | enabled by glob |  |
| `bugprone-command-processor` | enabled by glob |  |
| `bugprone-compare-pointer-to-member-virtual-function` | enabled by glob |  |
| `bugprone-copy-constructor-init` | enabled by glob |  |
| `bugprone-copy-constructor-mutates-argument` | enabled by glob |  |
| `bugprone-crtp-constructor-accessibility` | enabled by glob |  |
| `bugprone-dangling-handle` | enabled by glob |  |
| `bugprone-default-operator-new-on-overaligned-type` | enabled by glob |  |
| `bugprone-derived-method-shadowing-base-method` | enabled by glob |  |
| `bugprone-dynamic-static-initializers` | enabled by glob |  |
| `bugprone-easily-swappable-parameters` | off | no rule of ours; the fix (strong types) is out of proportion for pairs like (fd, flags). |
| `bugprone-empty-catch` | enabled by glob |  |
| `bugprone-exception-copy-constructor-throws` | enabled by glob |  |
| `bugprone-exception-escape` | enabled by glob |  |
| `bugprone-float-loop-counter` | enabled by glob |  |
| `bugprone-fold-init-type` | enabled by glob |  |
| `bugprone-forward-declaration-namespace` | enabled by glob |  |
| `bugprone-forwarding-reference-overload` | enabled by glob |  |
| `bugprone-implicit-widening-of-multiplication-result` | enabled by glob |  |
| `bugprone-inaccurate-erase` | enabled by glob |  |
| `bugprone-inc-dec-in-conditions` | enabled by glob |  |
| `bugprone-incorrect-enable-if` | enabled by glob |  |
| `bugprone-incorrect-enable-shared-from-this` | enabled by glob |  |
| `bugprone-incorrect-roundings` | enabled by glob |  |
| `bugprone-infinite-loop` | enabled by glob |  |
| `bugprone-integer-division` | enabled by glob |  |
| `bugprone-invalid-enum-default-initialization` | enabled by glob |  |
| `bugprone-lambda-function-name` | enabled by glob |  |
| `bugprone-macro-parentheses` | enabled by glob |  |
| `bugprone-macro-repeated-side-effects` | enabled by glob |  |
| `bugprone-misleading-setter-of-reference` | enabled by glob |  |
| `bugprone-misplaced-operator-in-strlen-in-alloc` | enabled by glob |  |
| `bugprone-misplaced-pointer-arithmetic-in-alloc` | enabled by glob |  |
| `bugprone-misplaced-widening-cast` | enabled by glob |  |
| `bugprone-missing-end-comparison` | enabled by glob |  |
| `bugprone-move-forwarding-reference` | enabled by glob |  |
| `bugprone-multi-level-implicit-pointer-conversion` | enabled by glob |  |
| `bugprone-multiple-new-in-one-expression` | enabled by glob |  |
| `bugprone-multiple-statement-macro` | enabled by glob |  |
| `bugprone-narrowing-conversions` | enabled by glob |  |
| `bugprone-no-escape` | enabled by glob |  |
| `bugprone-non-zero-enum-to-bool-conversion` | enabled by glob |  |
| `bugprone-nondeterministic-pointer-iteration-order` | enabled by glob |  |
| `bugprone-not-null-terminated-result` | enabled by glob |  |
| `bugprone-optional-value-conversion` | enabled by glob |  |
| `bugprone-parent-virtual-call` | enabled by glob |  |
| `bugprone-pointer-arithmetic-on-polymorphic-object` | enabled by glob |  |
| `bugprone-posix-return` | enabled by glob |  |
| `bugprone-random-generator-seed` | enabled by glob |  |
| `bugprone-raw-memory-call-on-non-trivial-type` | enabled by glob |  |
| `bugprone-redundant-branch-condition` | enabled by glob |  |
| `bugprone-reserved-identifier` | off | the link-time fakes (-Wl,--wrap) are named __wrap_open and __real_open by the linker. |
| `bugprone-return-const-ref-from-parameter` | enabled by glob |  |
| `bugprone-shared-ptr-array-mismatch` | enabled by glob |  |
| `bugprone-signal-handler` | enabled by glob |  |
| `bugprone-signed-bitwise` | off | The new name of hicpp-signed-bitwise, which was never on: syscall flags, mode bits and errno values are int in the kernel interface. |
| `bugprone-signed-char-misuse` | enabled by glob |  |
| `bugprone-sizeof-container` | enabled by glob |  |
| `bugprone-sizeof-expression` | enabled by glob |  |
| `bugprone-spuriously-wake-up-functions` | enabled by glob |  |
| `bugprone-standalone-empty` | enabled by glob |  |
| `bugprone-std-exception-baseclass` | off | The new name of hicpp-exception-baseclass, which was never on: dcfs uses no exceptions. |
| `bugprone-std-namespace-modification` | enabled by glob |  |
| `bugprone-string-constructor` | enabled by glob |  |
| `bugprone-string-integer-assignment` | enabled by glob |  |
| `bugprone-string-literal-with-embedded-nul` | enabled by glob |  |
| `bugprone-stringview-nullptr` | enabled by glob |  |
| `bugprone-suspicious-enum-usage` | enabled by glob |  |
| `bugprone-suspicious-include` | enabled by glob |  |
| `bugprone-suspicious-memory-comparison` | enabled by glob |  |
| `bugprone-suspicious-memset-usage` | enabled by glob |  |
| `bugprone-suspicious-missing-comma` | enabled by glob |  |
| `bugprone-suspicious-realloc-usage` | enabled by glob |  |
| `bugprone-suspicious-semicolon` | enabled by glob |  |
| `bugprone-suspicious-string-compare` | enabled by glob |  |
| `bugprone-suspicious-stringview-data-usage` | enabled by glob |  |
| `bugprone-swapped-arguments` | enabled by glob |  |
| `bugprone-switch-missing-default-case` | enabled by glob |  |
| `bugprone-tagged-union-member-count` | enabled by glob |  |
| `bugprone-terminating-continue` | enabled by glob |  |
| `bugprone-throw-keyword-missing` | enabled by glob |  |
| `bugprone-throwing-static-initialization` | off | dcfs uses no exceptions; the findings are gtest's TEST() registrations. |
| `bugprone-too-small-loop-variable` | enabled by glob |  |
| `bugprone-unchecked-optional-access` | enabled by glob |  |
| `bugprone-unchecked-string-to-number-conversion` | enabled by glob |  |
| `bugprone-undefined-memory-manipulation` | enabled by glob |  |
| `bugprone-undelegated-constructor` | enabled by glob |  |
| `bugprone-unhandled-code-paths` | off | The new name of hicpp-multiway-paths-covered, which was never on: -Wswitch and docs/rules/style/exhaustive-switches.md cover a switch that misses a case. |
| `bugprone-unhandled-exception-at-new` | enabled by glob |  |
| `bugprone-unhandled-self-assignment` | enabled by glob |  |
| `bugprone-unintended-char-ostream-output` | enabled by glob |  |
| `bugprone-unique-ptr-array-mismatch` | enabled by glob |  |
| `bugprone-unsafe-functions` | enabled by glob |  |
| `bugprone-unsafe-to-allow-exceptions` | enabled by glob |  |
| `bugprone-unused-local-non-trivial-variable` | enabled by glob |  |
| `bugprone-unused-raii` | enabled by glob |  |
| `bugprone-unused-return-value` | enabled by glob |  |
| `bugprone-use-after-move` | enabled by glob |  |
| `bugprone-virtual-near-miss` | enabled by glob |  |
| `cert-arr39-c` | enabled by glob |  |
| `cert-con36-c` | enabled by glob |  |
| `cert-con54-cpp` | enabled by glob |  |
| `cert-ctr56-cpp` | enabled by glob |  |
| `cert-dcl03-c` | enabled by glob |  |
| `cert-dcl16-c` | enabled by glob |  |
| `cert-dcl37-c` | off | the same finding as bugprone-reserved-identifier. |
| `cert-dcl50-cpp` | enabled by glob |  |
| `cert-dcl51-cpp` | off | the same finding as bugprone-reserved-identifier. |
| `cert-dcl54-cpp` | enabled by glob |  |
| `cert-dcl58-cpp` | enabled by glob |  |
| `cert-dcl59-cpp` | enabled by glob |  |
| `cert-env33-c` | enabled by glob |  |
| `cert-err09-cpp` | enabled by glob |  |
| `cert-err33-c` | enabled by glob |  |
| `cert-err34-c` | enabled by glob |  |
| `cert-err52-cpp` | enabled by glob |  |
| `cert-err58-cpp` | off | the same finding as bugprone-throwing-static-initialization. |
| `cert-err60-cpp` | enabled by glob |  |
| `cert-err61-cpp` | enabled by glob |  |
| `cert-exp42-c` | enabled by glob |  |
| `cert-exp45-c` | off | The same check as bugprone-assignment-in-selection-statement, which is on. |
| `cert-fio38-c` | enabled by glob |  |
| `cert-flp30-c` | enabled by glob |  |
| `cert-flp37-c` | enabled by glob |  |
| `cert-int09-c` | enabled by glob |  |
| `cert-mem57-cpp` | enabled by glob |  |
| `cert-msc24-c` | enabled by glob |  |
| `cert-msc30-c` | enabled by glob |  |
| `cert-msc32-c` | enabled by glob |  |
| `cert-msc33-c` | enabled by glob |  |
| `cert-msc50-cpp` | enabled by glob |  |
| `cert-msc51-cpp` | enabled by glob |  |
| `cert-msc54-cpp` | enabled by glob |  |
| `cert-oop11-cpp` | enabled by glob |  |
| `cert-oop54-cpp` | enabled by glob |  |
| `cert-oop57-cpp` | enabled by glob |  |
| `cert-oop58-cpp` | enabled by glob |  |
| `cert-pos44-c` | enabled by glob |  |
| `cert-pos47-c` | enabled by glob |  |
| `cert-sig30-c` | enabled by glob |  |
| `cert-str34-c` | enabled by glob |  |
| `clang-analyzer-apiModeling.Errno` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-apiModeling.OpaqueSTLFunctionsModeling` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-apiModeling.TrustNonnull` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-apiModeling.TrustReturnsNonnull` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-apiModeling.google.GTest` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-apiModeling.llvm.CastValue` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-apiModeling.llvm.ReturnValue` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.BitwiseShift` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.CallAndMessage` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.DivideZero` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.DynamicTypePropagation` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.NonNullParamChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.NonnilStringConstants` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.NullDereference` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.NullPointerArithm` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.StackAddressEscape` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.UndefinedBinaryOperatorResult` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.VLASize` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.builtin.AssumeModeling` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.builtin.BuiltinFunctions` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.builtin.NoReturnFunctions` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.uninitialized.ArraySubscript` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.uninitialized.Assign` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.uninitialized.Branch` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.uninitialized.CapturedBlockVariable` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.uninitialized.NewArraySize` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-core.uninitialized.UndefReturn` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.ArrayDelete` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.InnerPointer` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.Move` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.NewDelete` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.NewDeleteLeaks` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.PlacementNew` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.PureVirtualCall` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.SelfAssignment` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.SmartPtrModeling` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-cplusplus.StringChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-deadcode.DeadStores` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-fuchsia.HandleChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-nullability.NullPassedToNonnull` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-nullability.NullReturnedFromNonnull` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-nullability.NullableDereferenced` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-nullability.NullablePassedToNonnull` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-nullability.NullableReturnedFromNonnull` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.core.EnumCastOutOfRange` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.core.FixedAddressDereference` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.core.UnconditionalVAArg` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.cplusplus.UninitializedObject` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.cplusplus.VirtualCall` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.mpi.MPI-Checker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.osx.OSObjectCStyleCast` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.osx.cocoa.localizability.EmptyLocalizationContextChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.osx.cocoa.localizability.NonLocalizedStringChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.performance.GCDAntipattern` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.performance.Padding` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.portability.UnixAPI` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.taint.GenericTaint` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.taint.TaintPropagation` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.taint.TaintedAlloc` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-optin.taint.TaintedDiv` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.API` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.MIG` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.NumberObjectConversion` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.OSObjectRetainCount` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.ObjCProperty` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.SecKeychainAPI` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.AtSync` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.AutoreleaseWrite` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.ClassRelease` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.Dealloc` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.IncompatibleMethodTypes` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.Loops` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.MissingSuperCall` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.NSAutoreleasePool` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.NSError` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.NilArg` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.NonNilReturnValue` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.ObjCGenerics` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.RetainCount` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.RetainCountBase` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.RunLoopAutoreleaseLeak` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.SelfInit` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.SuperDealloc` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.UnusedIvars` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.cocoa.VariadicMethodTypes` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.coreFoundation.CFError` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.coreFoundation.CFNumber` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.coreFoundation.CFRetainRelease` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.coreFoundation.containers.OutOfBounds` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-osx.coreFoundation.containers.PointerSizedValues` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.ArrayBound` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.FloatLoopCounter` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.MmapWriteExec` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.PointerSub` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.PutenvStackArray` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.SetgidSetuidOrder` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.VAList` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.cert.env.InvalidPtr` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.SecuritySyntaxChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.UncheckedReturn` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.bcmp` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.bcopy` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.bzero` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.decodeValueOfObjCType` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.getpw` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.gets` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.mkstemp` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.mktemp` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.rand` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.strcpy` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-security.insecureAPI.vfork` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.API` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.BlockInCriticalSection` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.Chroot` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.DynamicMemoryModeling` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.Errno` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.Malloc` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.MallocSizeof` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.MismatchedDeallocator` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.StdCLibraryFunctions` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.Stream` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.Vfork` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.cstring.BadSizeArg` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.cstring.CStringModeling` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.cstring.NotNullTerminated` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.cstring.NullArg` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-unix.cstring.UninitializedRead` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-webkit.NoUncountedMemberChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-webkit.RefCntblBaseVirtualDtor` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `clang-analyzer-webkit.UncountedLambdaCapturesChecker` | off | The path-sensitive analyzer takes minutes per test file (fsck_test.cc 120 s, dir_cache_fs_test.cc over 20 min), too slow for a test of tier small. |
| `concurrency-mt-unsafe` | enabled by glob |  |
| `concurrency-thread-canceltype-asynchronous` | enabled by glob |  |
| `cppcoreguidelines-avoid-c-arrays` | off | Same finding as modernize-avoid-c-arrays (off, see its reason). |
| `cppcoreguidelines-avoid-capturing-lambda-coroutines` | enabled |  |
| `cppcoreguidelines-avoid-const-or-ref-data-members` | off | Google style allows const and reference members; dcfs classes hold const config and reference their collaborators. |
| `cppcoreguidelines-avoid-do-while` | off | Google style allows do-while; the two uses are retry loops. |
| `cppcoreguidelines-avoid-goto` | off | No rule of ours bans goto; the findings are in dir_cache_fs_test.cc, from gtest macro expansions. |
| `cppcoreguidelines-avoid-magic-numbers` | enabled | |
| `cppcoreguidelines-avoid-non-const-global-variables` | off | The findings are absl flags and the globals the --wrap fakes of tests read; a C symbol cannot take context. |
| `cppcoreguidelines-avoid-reference-coroutine-parameters` | off | bedrock's matcher coroutine_reference refuses the same, and lets a lifetime-bound coroutine take a reference. |
| `cppcoreguidelines-c-copy-assignment-signature` | off | alias of misc-unconventional-assign-operator, enabled |
| `cppcoreguidelines-explicit-constructor` | off | The same check as google-explicit-constructor, which is on. |
| `cppcoreguidelines-explicit-virtual-functions` | off | alias of modernize-use-override, enabled |
| `cppcoreguidelines-init-variables` | enabled |  |
| `cppcoreguidelines-interfaces-global-init` | enabled |  |
| `cppcoreguidelines-macro-to-enum` | off | alias of modernize-macro-to-enum, enabled |
| `cppcoreguidelines-macro-usage` | enabled |  |
| `cppcoreguidelines-misleading-capture-default-by-value` | enabled |  |
| `cppcoreguidelines-missing-std-forward` | enabled |  |
| `cppcoreguidelines-narrowing-conversions` | off | alias of bugprone-narrowing-conversions, enabled |
| `cppcoreguidelines-no-malloc` | off | The findings free the malloc-owned buffers libfuse hands out (struct fuse_buf mem) and wrap the libc calls. |
| `cppcoreguidelines-no-suspend-with-lock` | enabled |  |
| `cppcoreguidelines-noexcept-destructor` | off | alias of performance-noexcept-destructor, enabled |
| `cppcoreguidelines-noexcept-move-operations` | off | alias of performance-noexcept-move-constructor, enabled |
| `cppcoreguidelines-noexcept-swap` | off | alias of performance-noexcept-swap, enabled |
| `cppcoreguidelines-non-private-member-variables-in-classes` | off | Same finding as misc-non-private-member-variables-in-classes (off). |
| `cppcoreguidelines-owning-memory` | off | Needs the GSL gsl::owner type; Google style uses std::unique_ptr and Abseil instead. |
| `cppcoreguidelines-prefer-member-initializer` | enabled |  |
| `cppcoreguidelines-pro-bounds-array-to-pointer-decay` | off | Bounds-profile rule for the GSL span type; buffers go to syscalls as pointer and length. |
| `cppcoreguidelines-pro-bounds-avoid-unchecked-container-access` | off | Wants at() on every index; dcfs builds without exceptions and checks bounds with RET_CHECK. |
| `cppcoreguidelines-pro-bounds-constant-array-index` | off | Bounds-profile rule for the GSL span type; no rule of ours. |
| `cppcoreguidelines-pro-bounds-pointer-arithmetic` | off | Bounds-profile rule for the GSL span type; the syscall layer walks dirent and xattr buffers. |
| `cppcoreguidelines-pro-type-const-cast` | off | The two findings drop const where a C API (execve argv) takes char* it does not write. |
| `cppcoreguidelines-pro-type-cstyle-cast` | enabled |  |
| `cppcoreguidelines-pro-type-member-init` | enabled |  |
| `cppcoreguidelines-pro-type-reinterpret-cast` | off | The syscall layer reads kernel structures out of byte buffers (file_handle, dirent, fuse_buf). |
| `cppcoreguidelines-pro-type-static-cast-downcast` | off | Google style allows a static_cast down a hierarchy whose dynamic type is known; the findings are tests that know it. |
| `cppcoreguidelines-pro-type-union-access` | off | No rule of ours; unions are kernel and libfuse structure shapes. |
| `cppcoreguidelines-pro-type-vararg` | off | open(2), fcntl(2), ioctl(2) and syscall(2) are variadic; the syscall layer calls them. |
| `cppcoreguidelines-rvalue-reference-param-not-moved` | enabled |  |
| `cppcoreguidelines-slicing` | enabled |  |
| `cppcoreguidelines-special-member-functions` | enabled |  |
| `cppcoreguidelines-use-default-member-init` | off | alias of modernize-use-default-member-init, enabled |
| `cppcoreguidelines-use-enum-class` | enabled |  |
| `cppcoreguidelines-virtual-class-destructor` | enabled |  |
| `darwin-avoid-spinlock` | off | Apple platform rules; dcfs runs on Linux only. |
| `darwin-dispatch-once-nonstatic` | off | Apple platform rules; dcfs runs on Linux only. |
| `fuchsia-default-arguments-calls` | off | Google style allows default arguments on non-virtual functions. |
| `fuchsia-default-arguments-declarations` | off | Google style allows default arguments on non-virtual functions. |
| `fuchsia-header-anon-namespaces` | enabled |  |
| `fuchsia-multiple-inheritance` | off | Google style allows interface mixins. |
| `fuchsia-overloaded-operator` | off | Google style allows operator overloads. |
| `fuchsia-statically-constructed-objects` | off | Statics are governed by style 1.2 (trivially destructible), not banned. |
| `fuchsia-temporary-objects` | off | Google style allows temporaries; the check is Fuchsia-specific. |
| `fuchsia-trailing-return` | off | Google style writes the return type first. |
| `fuchsia-virtual-inheritance` | off | Google style allows virtual inheritance; no rule of ours. |
| `google-build-explicit-make-pair` | enabled by glob |  |
| `google-build-namespaces` | enabled by glob |  |
| `google-build-using-namespace` | enabled by glob |  |
| `google-default-arguments` | enabled by glob |  |
| `google-explicit-constructor` | enabled by glob |  |
| `google-global-names-in-headers` | enabled by glob |  |
| `google-objc-avoid-nsobject-new` | enabled by glob |  |
| `google-objc-avoid-throwing-exception` | enabled by glob |  |
| `google-objc-function-naming` | enabled by glob |  |
| `google-objc-global-variable-declaration` | enabled by glob |  |
| `google-readability-avoid-underscore-in-googletest-name` | enabled by glob |  |
| `google-readability-braces-around-statements` | enabled by glob |  |
| `google-readability-casting` | enabled by glob |  |
| `google-readability-function-size` | enabled by glob |  |
| `google-readability-namespace-comments` | enabled by glob |  |
| `google-readability-todo` | enabled by glob |  |
| `google-runtime-float` | enabled by glob |  |
| `google-runtime-int` | enabled by glob |  |
| `google-runtime-operator` | enabled by glob |  |
| `google-upgrade-googletest-case` | enabled by glob |  |
| `linuxkernel-must-check-errs` | off | Linux kernel coding rules; dcfs is a userspace daemon. |
| `llvm-else-after-return` | off | Same finding as readability-else-after-return, enabled. |
| `llvm-formatv-string` | off | LLVM's own rules; dcfs is not LLVM code. |
| `llvm-header-guard` | off | LLVM's header guard form; Google style and the DCFS_ macro rule fix ours. |
| `llvm-include-order` | off | LLVM's include order; Google's is enforced by google-build and style 1. |
| `llvm-namespace-comment` | off | Same finding as google-readability-namespace-comments, enabled. |
| `llvm-prefer-isa-or-dyn-cast-in-conditionals` | off | LLVM project's own style; ours is Google style (docs/style.md). |
| `llvm-prefer-register-over-unsigned` | off | LLVM project's own style; ours is Google style (docs/style.md). |
| `llvm-prefer-static-over-anonymous-namespace` | off | LLVM project's own style; ours is Google style (docs/style.md). |
| `llvm-qualified-auto` | off | Same finding as readability-qualified-auto, enabled. |
| `llvm-redundant-casting` | off | LLVM's own rules; dcfs is not LLVM code. |
| `llvm-twine-local` | off | LLVM project's own style; ours is Google style (docs/style.md). |
| `llvm-type-switch-case-types` | off | LLVM's own rules; dcfs is not LLVM code. |
| `llvm-use-new-mlir-op-builder` | off | LLVM project's own style; ours is Google style (docs/style.md). |
| `llvm-use-ranges` | off | Same finding as modernize-use-ranges, which is off for style 1.2. |
| `llvm-use-vector-utils` | off | LLVM's own rules; dcfs is not LLVM code. |
| `llvmlibc-callee-namespace` | off | LLVM libc project rules; dcfs is not part of it. |
| `llvmlibc-implementation-in-namespace` | off | LLVM libc project rules; dcfs is not part of it. |
| `llvmlibc-inline-function-decl` | off | LLVM libc project rules; dcfs is not part of it. |
| `llvmlibc-restrict-system-libc-headers` | off | LLVM libc project rules; dcfs is not part of it. |
| `misc-anonymous-namespace-in-header` | enabled by glob |  |
| `misc-confusable-identifiers` | enabled by glob |  |
| `misc-const-correctness` | off | Google style does not require const locals; the check wants every local const. |
| `misc-coroutine-hostile-raii` | enabled by glob |  |
| `misc-definitions-in-headers` | enabled by glob |  |
| `misc-explicit-constructor` | off | The new name of google-explicit-constructor, which stays on under its own; with both, one finding is counted twice. |
| `misc-header-include-cycle` | enabled by glob |  |
| `misc-include-cleaner` | enabled by glob |  |
| `misc-misleading-bidirectional` | enabled by glob |  |
| `misc-misleading-identifier` | enabled by glob |  |
| `misc-misplaced-const` | enabled by glob |  |
| `misc-multiple-inheritance` | enabled by glob |  |
| `misc-new-delete-overloads` | enabled by glob |  |
| `misc-no-recursion` | enabled by glob |  |
| `misc-non-copyable-objects` | enabled by glob |  |
| `misc-non-private-member-variables-in-classes` | off | Google style allows structs with public data and classes with protected data in tests. |
| `misc-override-with-different-visibility` | enabled by glob |  |
| `misc-predictable-rand` | enabled by glob |  |
| `misc-redundant-expression` | enabled by glob |  |
| `misc-static-assert` | enabled by glob |  |
| `misc-static-initialization-cycle` | enabled by glob |  |
| `misc-throw-by-value-catch-by-reference` | enabled by glob |  |
| `misc-unconventional-assign-operator` | enabled by glob |  |
| `misc-uniqueptr-reset-release` | enabled by glob |  |
| `misc-unused-alias-decls` | enabled by glob |  |
| `misc-unused-parameters` | enabled by glob |  |
| `misc-unused-using-decls` | enabled by glob |  |
| `misc-use-anonymous-namespace` | enabled by glob |  |
| `misc-use-internal-linkage` | enabled by glob |  |
| `modernize-avoid-bind` | enabled by glob |  |
| `modernize-avoid-c-arrays` | off | the arrays are the shapes of kernel and libfuse structures (uuid[16], name[256]) and buffers handed to syscalls; style 1.2 asks for absl::FixedArray only where the size is known when the buffer is made. |
| `modernize-avoid-c-style-cast` | enabled by glob |  |
| `modernize-avoid-setjmp-longjmp` | enabled by glob |  |
| `modernize-avoid-variadic-functions` | enabled by glob |  |
| `modernize-concat-nested-namespaces` | enabled by glob |  |
| `modernize-deprecated-headers` | enabled by glob |  |
| `modernize-deprecated-ios-base-aliases` | enabled by glob |  |
| `modernize-loop-convert` | enabled by glob |  |
| `modernize-macro-to-enum` | enabled by glob |  |
| `modernize-make-shared` | enabled by glob |  |
| `modernize-make-unique` | enabled by glob |  |
| `modernize-min-max-use-initializer-list` | enabled by glob |  |
| `modernize-pass-by-value` | enabled by glob |  |
| `modernize-raw-string-literal` | enabled by glob |  |
| `modernize-redundant-void-arg` | enabled by glob |  |
| `modernize-replace-auto-ptr` | enabled by glob |  |
| `modernize-replace-disallow-copy-and-assign-macro` | enabled by glob |  |
| `modernize-replace-random-shuffle` | enabled by glob |  |
| `modernize-return-braced-init-list` | enabled by glob |  |
| `modernize-shrink-to-fit` | enabled by glob |  |
| `modernize-type-traits` | enabled by glob |  |
| `modernize-unary-static-assert` | enabled by glob |  |
| `modernize-use-auto` | off | Google style allows auto only where it helps the reader; the check wants it wherever a type is spelled twice. |
| `modernize-use-bool-literals` | enabled by glob |  |
| `modernize-use-constraints` | enabled by glob |  |
| `modernize-use-default-member-init` | enabled by glob |  |
| `modernize-use-designated-initializers` | enabled by glob |  |
| `modernize-use-emplace` | enabled by glob |  |
| `modernize-use-equals-default` | enabled by glob |  |
| `modernize-use-equals-delete` | enabled by glob |  |
| `modernize-use-integer-sign-comparison` | enabled by glob |  |
| `modernize-use-nodiscard` | off | style 1.2 puts [[nodiscard]] on results the caller must handle, not on every const getter. |
| `modernize-use-noexcept` | enabled by glob |  |
| `modernize-use-nullptr` | enabled by glob |  |
| `modernize-use-override` | enabled by glob |  |
| `modernize-use-ranges` | off | style 1.2 uses absl::c_* container algorithms, not std::ranges. |
| `modernize-use-scoped-lock` | enabled by glob |  |
| `modernize-use-starts-ends-with` | enabled by glob |  |
| `modernize-use-std-bit` | enabled by glob |  |
| `modernize-use-std-format` | off | style 1.2 formats with absl::StrFormat, StrCat and PrintF, not std::format. |
| `modernize-use-std-numbers` | enabled by glob |  |
| `modernize-use-std-print` | enabled by glob |  |
| `modernize-use-string-view` | enabled by glob |  |
| `modernize-use-structured-binding` | enabled by glob |  |
| `modernize-use-trailing-return-type` | off | Google style writes the return type first. |
| `modernize-use-transparent-functors` | enabled by glob |  |
| `modernize-use-uncaught-exceptions` | enabled by glob |  |
| `modernize-use-using` | enabled by glob |  |
| `mpi-buffer-deref` | off | MPI; dcfs does not use it. |
| `mpi-type-mismatch` | off | MPI; dcfs does not use it. |
| `objc-assert-equals` | off | Objective-C; dcfs has none. |
| `objc-avoid-nserror-init` | off | Objective-C; dcfs has none. |
| `objc-dealloc-in-category` | off | Objective-C; dcfs has none. |
| `objc-forbidden-subclassing` | off | Objective-C; dcfs has none. |
| `objc-missing-hash` | off | Objective-C; dcfs has none. |
| `objc-nsdate-formatter` | off | Objective-C; dcfs has none. |
| `objc-nsinvocation-argument-lifetime` | off | Objective-C; dcfs has none. |
| `objc-property-declaration` | off | Objective-C; dcfs has none. |
| `objc-super-self` | off | Objective-C; dcfs has none. |
| `openmp-exception-escape` | off | OpenMP; dcfs does not use it. |
| `openmp-use-default-none` | off | OpenMP; dcfs does not use it. |
| `performance-avoid-endl` | enabled by glob |  |
| `performance-enum-size` | off | no rule of ours; shrinking an enum's underlying type changes layout for no measured gain. |
| `performance-faster-string-find` | off | The old name of performance-prefer-single-char-overloads, which is on. |
| `performance-for-range-copy` | enabled by glob |  |
| `performance-implicit-conversion-in-loop` | enabled by glob |  |
| `performance-inefficient-algorithm` | enabled by glob |  |
| `performance-inefficient-string-concatenation` | enabled by glob |  |
| `performance-inefficient-vector-operation` | enabled by glob |  |
| `performance-move-const-arg` | enabled by glob |  |
| `performance-move-constructor-init` | enabled by glob |  |
| `performance-no-automatic-move` | enabled by glob |  |
| `performance-no-int-to-ptr` | enabled by glob |  |
| `performance-noexcept-destructor` | enabled by glob |  |
| `performance-noexcept-move-constructor` | enabled by glob |  |
| `performance-noexcept-swap` | enabled by glob |  |
| `performance-prefer-single-char-overloads` | enabled by glob |  |
| `performance-string-view-conversions` | enabled by glob |  |
| `performance-trivially-destructible` | enabled by glob |  |
| `performance-type-promotion-in-math-fn` | enabled by glob |  |
| `performance-unnecessary-copy-initialization` | enabled by glob |  |
| `performance-unnecessary-value-param` | enabled by glob |  |
| `performance-use-std-move` | enabled by glob |  |
| `portability-avoid-pragma-once` | enabled by glob |  |
| `portability-no-assembler` | off | The new name of hicpp-no-assembler, which was never on: the findings are macro expansions, the tree has no assembler. |
| `portability-restrict-system-includes` | enabled by glob |  |
| `portability-simd-intrinsics` | enabled by glob |  |
| `portability-std-allocator-const` | enabled by glob |  |
| `portability-template-virtual-member-function` | enabled by glob |  |
| `readability-ambiguous-smartptr-reset-call` | enabled by glob |  |
| `readability-avoid-const-params-in-decls` | enabled by glob |  |
| `readability-avoid-nested-conditional-operator` | enabled by glob |  |
| `readability-avoid-return-with-void-value` | enabled by glob |  |
| `readability-avoid-unconditional-preprocessor-if` | enabled by glob |  |
| `readability-braces-around-statements` | off | Google style allows a short if or loop body on one line without braces; google-readability-braces-around-statements enforces the Google form. |
| `readability-const-return-type` | enabled by glob |  |
| `readability-container-contains` | enabled by glob |  |
| `readability-container-data-pointer` | enabled by glob |  |
| `readability-container-size-empty` | enabled by glob |  |
| `readability-convert-member-functions-to-static` | enabled by glob |  |
| `readability-delete-null-pointer` | enabled by glob |  |
| `readability-duplicate-include` | enabled by glob |  |
| `readability-else-after-return` | enabled by glob |  |
| `readability-enum-initial-value` | enabled by glob |  |
| `readability-function-cognitive-complexity` | enabled by glob |  |
| `readability-function-size` | enabled by glob |  |
| `readability-identifier-length` | off | short names (i, fd, n) are idiomatic in small scopes; Google style asks for descriptive names, not a minimum length. |
| `readability-identifier-naming` | enabled by glob |  |
| `readability-implicit-bool-conversion` | enabled by glob |  |
| `readability-inconsistent-declaration-parameter-name` | enabled by glob |  |
| `readability-inconsistent-ifelse-braces` | enabled by glob |  |
| `readability-isolate-declaration` | enabled by glob |  |
| `readability-magic-numbers` | off | The same check as `cppcoreguidelines-avoid-magic-numbers`, which is on; with both names enabled one diagnostic carries both names and `tools/style_checks.py` counts it once per name. |
| `readability-make-member-function-const` | enabled by glob |  |
| `readability-math-missing-parentheses` | enabled by glob |  |
| `readability-misleading-indentation` | enabled by glob |  |
| `readability-misplaced-array-index` | enabled by glob |  |
| `readability-named-parameter` | off | Google style allows leaving an unused parameter unnamed. |
| `readability-non-const-parameter` | enabled by glob |  |
| `readability-operators-representation` | enabled by glob |  |
| `readability-qualified-auto` | enabled by glob |  |
| `readability-redundant-access-specifiers` | enabled by glob |  |
| `readability-redundant-casting` | enabled by glob |  |
| `readability-redundant-control-flow` | enabled by glob |  |
| `readability-redundant-declaration` | enabled by glob |  |
| `readability-redundant-function-ptr-dereference` | enabled by glob |  |
| `readability-redundant-inline-specifier` | enabled by glob |  |
| `readability-redundant-lambda-parameter-list` | enabled by glob |  |
| `readability-redundant-member-init` | off | It calls the `= {}` redundant by which an aggregate's field says it may be left out of a designated initializer (-Wmissing-designated-field-initializers). |
| `readability-redundant-nested-if` | enabled by glob |  |
| `readability-redundant-parentheses` | enabled by glob |  |
| `readability-redundant-preprocessor` | enabled by glob |  |
| `readability-redundant-qualified-alias` | enabled by glob |  |
| `readability-redundant-smartptr-get` | enabled by glob |  |
| `readability-redundant-string-cstr` | enabled by glob |  |
| `readability-redundant-string-init` | enabled by glob |  |
| `readability-redundant-typename` | enabled by glob |  |
| `readability-reference-to-constructed-temporary` | enabled by glob |  |
| `readability-simplify-boolean-expr` | enabled by glob |  |
| `readability-simplify-subscript-expr` | enabled by glob |  |
| `readability-static-accessed-through-instance` | enabled by glob |  |
| `readability-static-definition-in-anonymous-namespace` | enabled by glob |  |
| `readability-string-compare` | enabled by glob |  |
| `readability-suspicious-call-argument` | enabled by glob |  |
| `readability-trailing-comma` | off | New in 23. A comma after the last entry of each list of more than one line is no rule of ours, and it asks for 1,301 of them (F4104). |
| `readability-trivial-switch` | off | Split from hicpp-multiway-paths-covered, which was never on: a switch on an errno or enum with one or two cases reads well. |
| `readability-uniqueptr-delete-release` | enabled by glob |  |
| `readability-uppercase-literal-suffix` | off | Google style has no rule on the case of a literal suffix. |
| `readability-use-anyofallof` | enabled by glob |  |
| `readability-use-concise-preprocessor-directives` | enabled by glob |  |
| `readability-use-std-min-max` | enabled by glob |  |
| `zircon-temporary-objects` | off | Zircon kernel rules; dcfs is not Fuchsia code. |
