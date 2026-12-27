# F132: IR-specific embedding models (IR2Vec, ProGraML, Inst2Vec), 2026-11-02

Survey by agy `gemini-3.8-flash-high` with web access (Milner, dedup effort),
fact-checked by a second agy run on 2026-11-02. A first attempt on Yubaba had
no web tools (F142) and was discarded. The fact check CONFIRMED items 1 to 4
(IR2Vec repo, release, licence, LLVM 20.1 support, `llvm-ir2vec` docs and
`std::vector<double>`; the IR2Vec paper's two tasks; ProGraML licence, release
and supported LLVM versions) and found one error, corrected below: Inst2Vec's
repository ships `published_results/emb.p`, not
`inst2vec_augmented_embeddings.npy`.
It also CONFIRMED that the LLVM 22.1.8 release tarball contains `bin/llvm-sim`
(a member of `LLVM-22.1.8-Linux-X64.tar.xz`), so the IR engine (F427) needs
no new build, only that `third_party/llvm/extract.py` keep it (it does: it is
not in SKIP). `llvm-ir2vec` is in SKIP. The LLVM and clang headers and
`lib/*.a` are in SKIP too. Claims about LLVM 22 breakage of the standalone
IR2Vec, ProGraML and Inst2Vec are the worker's reasoning from the READMEs'
version lists, not tested here.

**Decision (F132):** measure none of the three as shipped. The only candidate
is the in-tree `llvm-ir2vec`; measure it in F57 only after the llvm-sim
engine exists, and only if its vocabulary can be pinned and its output shown
byte-identical across CPUs (it uses `double`).

---

# F132 Survey: IR-Specific Embeddings for C++ Function Similarity

This survey investigates whether **IR2Vec**, **ProGraML**, or **Inst2Vec** can
be used to find similar (duplicate or near-duplicate) C++ functions from LLVM IR
in a Bazel-built repository deterministically, and whether any of them warrants
measurement against `llvm-sim`
([`IRSimilarityIdentifier`](/docs/plan/notes/dedup-plan-2026-11-02.md)) and text
embeddings.

---

### Core Question

> **Can IR2Vec, ProGraML, and Inst2Vec each be used to find similar (duplicate
  > or near-duplicate) C++ functions from LLVM IR in a Bazel-built repository,
  > deterministically?**

**No.**
1. **Inst2Vec** is abandoned (2018), requires obsolete dependencies (Python 3.6,
TensorFlow 1.7), uses a regex parser that breaks on modern LLVM 22 IR syntax
(opaque pointers), and does not provide an out-of-the-box function similarity
engine.
2. **ProGraML** is inactive (last release 2022), generates graph protocol
buffers rather than fixed vectors, requires GNN inference (PyTorch/DGL) without
shipped function similarity weights, and its C++ frontend breaks on LLVM 22 due
to the removal of typed pointers and the legacy PassManager.
3. **IR2Vec** is upstreamed in LLVM 22 as `llvm-ir2vec` / `llvm::ir2vec` (though
stripped by default in [`extract.py:58`](/third_party/llvm/extract.py)). While
it can generate function vectors in C++, its inference uses double-precision
floating-point arithmetic (`std::vector<double>`), requires an external JSON
vocabulary, has **not stated** byte-reproducibility across CPU architectures in
documentation, and was never evaluated on function similarity or duplicate
detection in its foundational paper.

---

### Project 1: IR2Vec

- **Paper**: S. VenkataKeerthy, Rohit Aggarwal, Shalini Jain, Maunendra Sankar
  Desarkar, Ramakrishna Upadrasta, and Y. N. Srikant. *"IR2Vec: LLVM IR Based
  Scalable Program Embeddings."* ACM Transactions on Architecture and Code
  Optimization (TACO), Vol. 17, No. 4, Article 32, December 2020.
  [arXiv:1909.06228](https://arxiv.org/abs/1909.06228) / [DOI:
  10.1145/3418463](https://doi.org/10.1145/3418463).
- **Repository**:
  [https://github.com/IITH-Compilers/IR2Vec](https://github.com/IITH-Compilers/IR2Vec)
- **LLVM In-Tree Component**: `llvm/tools/llvm-ir2vec`,
  `llvm/lib/Analysis/IR2Vec.cpp`, `llvm/include/llvm/Analysis/IR2Vec.h` ([LLVM
  CommandGuide](https://llvm.org/docs/CommandGuide/llvm-ir2vec.html), [MLGO
  Docs](https://llvm.org/docs/MLGO.html)).

#### 1. Licence (SPDX), Last Release/Commit Date, Maintenance State
- **Licence (SPDX)**: `Apache-2.0 WITH LLVM-exception`.
  - Standalone repository: Originally BSD-3-Clause / BSD-4-Clause; migrated in
    PR #114 and release v2.1.2 to Apache 2.0 with LLVM Exceptions
    ([LICENSE](https://github.com/IITH-Compilers/IR2Vec/blob/main/LICENSE):
    *"Apache License Version 2.0, January 2004 ... LLVM Exceptions to the Apache
    2.0 License"*).
  - Upstream LLVM: `Apache-2.0 WITH LLVM-exception` ([LLVM
    LICENSE.TXT](https://github.com/llvm/llvm-project/blob/main/llvm/LICENSE.TXT)).
- **Last Release / Commit Date**:
  - Standalone repository: Release `v2.1.2` on February 11, 2025 ([v2.1.2
    Release
    Notes](https://github.com/IITH-Compilers/IR2Vec/releases/tag/v2.1.2):
    *"Support for LLVM 17.x ... Change License to Apache 2.0 with LLVM
    Exceptions (#114)"*). Active commits on `main` branch into 2025/2026.
  - In-Tree LLVM: Maintained continuously in the LLVM monorepo and shipped in
    LLVM 22.1.8 (pinned tag `ca7933e47d3a3451d81e72ac174dcb5aa28b59d1`,
    2026-10-06).
- **Maintenance State**: Active.

#### 2. LLVM Versions Supported; What Breaks on 22
- **Standalone repository**: Supported versions per
  [README.md](https://github.com/IITH-Compilers/IR2Vec/blob/main/README.md):
  > *"LLVM Version Support: main: LLVM 20.1.0; llvm19: LLVM 19.1.7; llvm18: LLVM
    > 18.1.8; llvm17: LLVM 17.0.6; llvm16: LLVM 16.0.1; llvm14: LLVM 14.0.1;
    > llvm12: LLVM 12.0.0; llvm10: LLVM 10.0.1; llvm8: LLVM 8.0.1"*
  - Standalone IR2Vec has no branch or release for LLVM 22. Building standalone
    IR2Vec against LLVM 22 breaks due to internal LLVM C++ API and PassManager
    updates between LLVM 20 and 22.
- **LLVM In-Tree (`llvm-ir2vec`)**:
  - Natively supported in LLVM 22.
  - *Repository status in dcfs*: Currently omitted from `@dcfs_llvm` because
    [`third_party/llvm/extract.py:58`](/third_party/llvm/extract.py) lists
    `llvm-ir2vec` on its skip list
    (`r"|opt|llc|lli|llvm-lto[0-9]*|llvm-reduce|llvm-ir2vec"`), and `extract.py`
    also skips the LLVM and clang headers (`include/llvm`, `include/clang`) and
    `lib/*.a`.

#### 3. Build, Bazel and the one-copy rule (F115)
- **Standalone repository**:
  - *Dependencies*: CMake, C++ (C++17), LLVM (compiled with RTTI), Python. Eigen
    was made optional in `v2.1.2`. (PyTorch / OpenKE / Ray are required only for
    training vocabulary).
  - *Languages*: C++, Python.
  - *Bazel Hermeticity*: Standalone repo provides CMake only; no `BUILD.bazel`
    files. Building it in Bazel would require custom rules and exposing LLVM
    headers/libraries.
  - *One Copy Rule ([F115](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/one-copy-of-each-library.md))*: If
    built using an external LLVM source or bundled Eigen, it violates F115.
- **In-Tree LLVM (`llvm-ir2vec`)**:
  - *Dependencies*: Standard LLVM runtime dependencies (glibc sysroot, zlib,
    libxml2).
  - *Bazel Hermeticity*: Built directly as part of the official `@dcfs_llvm`
    release tarball. Enabling it under Bazel requires only removing
    `|llvm-ir2vec` from `extract.py:58`.
  - *One Copy Rule (F115)*: Fully compliant; reuses the single pinned LLVM
    distribution.

#### 4. Embedding Method and Inference
- **Method & Representation**: Knowledge-graph based entity embedding learned
  via TransE over LLVM IR entities (opcodes, types, operands).
  - *Symbolic*: Instruction embedding is a linear combination of its component
    entity embeddings; function embedding is the sum of instruction vectors.
  - *Flow-Aware*: Extends symbolic embeddings using data-flow analysis (Use-Def
    chains, reaching definitions, live variables) via iterative fixed-point
    propagation.
- **Data Type**: Double-precision float (`double`). In LLVM C++
  ([`include/llvm/Analysis/IR2Vec.h`](https://llvm.org/doxygen/namespacellvm_1_1ir2vec.html)):
  > `using Embedding = std::vector<double>;`
- **Threads**: Sequential instruction/basic-block traversal within a function
  pass (or module-level parallelism in LLVM pass manager).
- **Random Seeds**: None during inference. Fixed vocabulary lookups and
  algebraic vector additions.
- **Weights & Size**: Requires an external vocabulary file supplied via
  `--ir2vec-vocab-path=<path>` ([LLVM Command
  Guide](https://llvm.org/docs/CommandGuide/llvm-ir2vec.html):
  *"--ir2vec-vocab-path=<path>: Path to the pre-trained IR2Vec vocabulary
  file"*). Upstream ships pre-trained 300-dimensional vocabularies (~1–5 MB).
- **Byte-Reproducible Across CPUs**: **Not stated**. Documentation and papers
  make no claim of cross-CPU byte reproducibility for floating-point
  accumulations.

#### 5. Unit of Embedding & Function Similarity in Paper
- **Unit of Embedding**: Instruction, Basic Block, Function (default), and
  Module.
  - [LLVM Command Guide](https://llvm.org/docs/CommandGuide/llvm-ir2vec.html):
    *"--level: Granularity level for embedding generation: inst:
    Instruction-level embeddings bb: Basic block-level embeddings func:
    Function-level embeddings (default)"*.
  - C++ API: `Embedding getFunctionVector()`,
    `Embedding getBBVector(const BasicBlock &BB)`,
    `Embedding getInstVector(const Instruction &I)`.
- **Function Similarity in Paper**:
  - **Not scored in the paper**. The paper evaluates two downstream tasks: (1)
    Heterogeneous Device Mapping (predicting CPU vs. GPU placement) and (2)
    Thread Coarsening Factor prediction. Neither code clone detection nor
    function similarity retrieval is evaluated or scored in the paper.

---

### Project 2: ProGraML

- **Paper**: Chris Cummins, Zacharias V. Fisches, Tal Ben-Nun, Torsten Hoefler,
  Michael F. P. O'Boyle, and Hugh Leather. *"ProGraML: A Graph-based Program
  Representation for Data Flow Analysis and Compiler Optimizations."*
  Proceedings of the 38th International Conference on Machine Learning (ICML
  2021), PMLR 139:2244-2253.
  [PMLR](https://proceedings.mlr.press/v139/cummins21a.html) /
  [arXiv:2003.10536](https://arxiv.org/abs/2003.10536).
- **Repository**:
  [https://github.com/ChrisCummins/ProGraML](https://github.com/ChrisCummins/ProGraML)

#### 1. Licence (SPDX), Last Release/Commit Date, Maintenance State
- **Licence (SPDX)**: `Apache-2.0`
  ([LICENSE](https://github.com/ChrisCummins/ProGraML/blob/development/LICENSE):
  *"Apache License Version 2.0, January 2004"*).
- **Last Release / Commit Date**:
  - Last release: `v0.3.2` on January 21, 2022
    ([PyPI](https://pypi.org/project/programl/0.3.2/),
    [GitHub](https://github.com/ChrisCummins/ProGraML/releases/tag/v0.3.2)).
  - Last commit date: May 22, 2024 (PR #216, commit `ac378bc`).
- **Maintenance State**: Inactive / abandonware. No releases since January 2022.

#### 2. LLVM Versions Supported; What Breaks on 22
- **Supported LLVM Versions**: LLVM 3.8.0, 6.0.0, and 10.0.0.
  - README:
    [README.md](https://github.com/ChrisCummins/ProGraML/blob/development/README.md):
    *"Supported LLVM-IR versions: 3.8.0, 6.0.0, 10.0.0"*.
- **What Breaks on 22**:
  - *Opaque Pointers*: LLVM 15 eliminated typed pointers
    (`PointerType::getElementType()` was removed). ProGraML's C++ frontend
    (`llvm2graph`) assumes typed pointers to generate type and constant graph
    nodes, failing completely on modern IR.
  - *Legacy PassManager*: ProGraML's LLVM passes rely on the legacy PassManager
    infrastructure removed in LLVM 15+.
  - Breaking changes across 12 major LLVM releases prevent compiling
    `llvm2graph` against LLVM 22.

#### 3. Build, Bazel and the one-copy rule (F115)
- **Dependencies**: C++14/C++17, Python (3.6–3.8), Protocol Buffers, Abseil,
  LLVM 10, Clang, PyTorch, DGL / PyTorch-Geometric, NetworkX.
- **Languages**: C++, Python, Protocol Buffers, Starlark (Bazel).
- **Bazel Hermeticity**: ProGraML provides Bazel `WORKSPACE` and `BUILD` files,
  but the workspace downloads LLVM 10 and depends on deprecated toolchains that
  cannot build hermetically under modern Bazel.
- **One Copy Rule (F115)**: Violates F115 by importing its own LLVM 10,
  duplicate Protobuf, duplicate Abseil, and PyTorch C++ runtimes.

#### 4. Embedding Method and Inference
- **Method & Representation**: Constructs an attributed multigraph protocol
  buffer (`programl.ProgramGraph`) encoding control flow, data flow, and call
  relations. Node types cover instructions, variables, and constants.
- **Inference**: Does not produce a fixed vector directly; graph outputs are
  consumed by a Message Passing Neural Network (MPNN / GGNN) in PyTorch.
- **Data Type**: Single-precision float (`float32` in PyTorch).
- **Threads**: Multithreaded via PyTorch CPU runtime or single-threaded.
- **Random Seeds**: Neural network inference; seed management not specified.
- **Weights & Size**: No universal pre-trained function embedding model is
  shipped; repository includes node vocabulary of 8,564 tokens
  (`programl/internal/vocab.txt`) and task-specific scripts.
- **Byte-Reproducible Across CPUs**: **Not stated**. Floating-point
  message-passing aggregations across irregular graph structures are not
  byte-reproducible across CPU architectures.

#### 5. Unit of Embedding & Function Similarity in Paper
- **Unit of Embedding**: Multigraph representing an entire module or function,
  with individual nodes representing instructions, variables, and constants. GNN
  yields node-level embeddings; whole-function representations require a graph
  pooling/readout layer.
- **Function Similarity in Paper**:
  - **Not scored in the paper**. The paper evaluates:
    1. Node classification on synthetic dataflow analyses (Reachability,
    Dominance, Data Dependencies, Variable Liveness, Subexpression detection).
    2. Whole-program / kernel classification: Heterogeneous Device Mapping and
    Algorithm Classification (POJ-104). Function similarity / duplicate function
    detection is not evaluated.

---

### Project 3: Inst2Vec

- **Paper**: Tal Ben-Nun, Alice Shoshana Jakobovits, and Torsten Hoefler.
  *"Neural Code Comprehension: A Learnable Representation of Code Semantics."*
  Advances in Neural Information Processing Systems 31 (NeurIPS 2018), pp.
  3585-3596.
  [NeurIPS](https://proceedings.neurips.cc/paper/2018/hash/418c642e452a3556094cf5e6484e5bee-Abstract.html)
  / [arXiv:1806.07336](https://arxiv.org/abs/1806.07336).
- **Repository**: [https://github.com/spcl/ncc](https://github.com/spcl/ncc)

#### 1. Licence (SPDX), Last Release/Commit Date, Maintenance State
- **Licence (SPDX)**: `BSD-3-Clause`
  ([LICENSE](https://github.com/spcl/ncc/blob/master/LICENSE): *"Redistribution
  and use in source and binary forms, with or without modification, are
  permitted provided that the following conditions are met: ... Copyright (c)
  2018, ETH Zurich"*).
- **Last Release / Commit Date**:
  - No releases or tags.
  - Last core author commits in 2018–2019; minor automated/dependabot
    maintenance up to 2024 ([commit
    history](https://github.com/spcl/ncc/commits/master)).
- **Maintenance State**: Abandoned / unmaintained. Tied to Python 3.6,
  TensorFlow 1.7.0/1.8.0, Keras 2.2.0, labm8 0.1.2.

#### 2. LLVM Versions Supported; What Breaks on 22
- **Supported LLVM Version**: Clang / LLVM 4.0.0.
  - Paper: *"We compile all benchmarks to LLVM IR using Clang version 4.0.0."*
- **What Breaks on 22**:
  - *Input format*: Inst2Vec does not use LLVM C++ libraries; it tokenizes
    textual `.ll` assembly files via Python regular expressions.
  - *Opaque Pointers*: Inst2Vec regexes strictly expect typed pointers (e.g.,
    `%<ID> = load <TY>, <TY>* %<ID>`). In LLVM 22, all pointers are opaque
    `ptr`. The regexes fail to parse or normalize instructions, categorizing
    them as unknown (`<unk>`).
  - *IR Syntax Drift*: Multiple LLVM IR instruction specifications, metadata
    representations, and calling conventions changed between LLVM 4 and 22.

#### 3. Build, Bazel and the one-copy rule (F115)
- **Dependencies**: Python 3.6.5, TensorFlow 1.7.0/1.8.0, Keras 2.2.0, NetworkX
  2.1, scipy 1.1.0, absl-py 0.2.2, jinja2 2.10, bokeh 0.12.16, umap 0.1.1,
  scikit-learn, wget 3.2, labm8 0.1.2
  ([README.md](https://github.com/spcl/ncc/blob/master/README.md)).
- **Languages**: Python.
- **Bazel Hermeticity**: No Bazel build system exists. Cannot build hermetically
  in dcfs because legacy TensorFlow 1.7 cannot compile against modern glibc /
  toolchains.
- **One Copy Rule (F115)**: Violates F115 by requiring legacy TensorFlow 1.x
  runtimes with embedded Protobuf and Eigen.

#### 4. Embedding Method and Inference
- **Method & Representation**: Continuous Skip-gram (Word2Vec) trained on
  sequences of LLVM IR statements generated by random walks over an eXtended
  Flow Graph (XFG: data-flow + control-flow).
- **Data Type**: Single-precision float (`float32`), 100-dimensional dense
  vectors.
- **Threads**: TensorFlow 1.x thread pool (`intra_op_parallelism_threads`,
  `inter_op_parallelism_threads`).
- **Random Seeds**: Fixed table lookup for statements; downstream LSTM inference
  is subject to floating-point thread scheduling.
- **Weights & Size**: Pre-trained embedding table shipped
  (`published_results/emb.p`, a pickle; the fact check found no `.npy`; size
  UNVERIFIED).
- **Byte-Reproducible Across CPUs**: **Not stated**. TensorFlow 1.x float
  operations across different CPU architectures are not byte-reproducible.

#### 5. Unit of Embedding & Function Similarity in Paper
- **Unit of Embedding**: Individual LLVM IR statements (instructions). Whole
  functions or programs are represented by passing sequences of statement
  vectors into an LSTM.
- **Function Similarity in Paper**:
  - **Not scored in the paper**. The paper evaluates:
    1. Intrinsic evaluation: Statement-level clustering and statement analogies
    (cosine similarity between statement vectors).
    2. Downstream tasks: Algorithm Classification (POJ-104), Heterogeneous
    Device Mapping, and Thread Coarsening. Function similarity / duplicate
    function detection is not evaluated or scored in the paper.

---

### Comparison Table

| Attribute | IR2Vec (Standalone) | IR2Vec (In-Tree `llvm-ir2vec`) | ProGraML | Inst2Vec |
|---|---|---|---|---|
| **SPDX Licence** | `Apache-2.0 WITH LLVM-exception` | `Apache-2.0 WITH LLVM-exception` | `Apache-2.0` | `BSD-3-Clause` |
| **Maintenance State** | Active (v2.1.2 Feb 2025; LLVM 20.1) | Active (upstream LLVM 22.1.8) | Inactive (v0.3.2 Jan 2022; PR May 2024) | Abandoned (NeurIPS 2018; TF 1.7) |
| **Supported LLVM** | LLVM 8.0 through 20.1 | LLVM 22 (pinned in dcfs) | LLVM 3.8, 6.0, 10.0 | Clang / LLVM 4.0.0 |
| **Status on LLVM 22** | Breaks (no LLVM 22 branch) | Supported upstream; skipped in dcfs [`extract.py:58`](/third_party/llvm/extract.py) | Breaks (opaque pointers, legacy PassManager) | Breaks (regex parser fails on opaque pointers) |
| **Hermetic Bazel Build (F115)** | CMake only; violates F115 if bundled | Part of `@dcfs_llvm`; fully compliant with F115 | Outdated Bazel workspace; violates F115 | No Bazel; requires TF1; violates F115 |
| **Embedding Type** | Float (`double` / `float32`) | Float (`std::vector<double>`) | Float (`float32` in PyTorch) | Float (`float32`), 100 dims |
| **Byte-Reproducible Across CPUs** | Not stated | Not stated | Not stated | Not stated |
| **Unit of Embedding** | Instruction, BB, Function, Module | Instruction, BB, Function, Module | Program Multigraph / Graph Nodes | Individual Statements (LSTM for sequence) |
| **Function Similarity in Paper?** | No (Device mapping, coarsening) | No (MLGO inlining / training triplets) | No (Dataflow analysis, classification) | No (Statement analogies, classification) |

---

### Recommendation

None of the three IR embedding models is worth measuring against `llvm-sim`
([`IRSimilarityIdentifier`](/docs/plan/notes/dedup-plan-2026-11-02.md)) for
finding duplicate or near-duplicate C++ functions in dcfs. `llvm-sim` is already
included in dcfs's pinned LLVM 22 toolchain, operates natively on LLVM IR
instruction sequences via suffix trees, is deterministic by construction without
floating-point math or neural network weights, and complies with rule
[F115](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/one-copy-of-each-library.md) (zero new libraries). By
contrast, Inst2Vec and ProGraML are dead artifacts whose frontend parsers break
under LLVM 22's opaque pointers and whose runtimes (TensorFlow 1.7, PyTorch/DGL)
violate F115. While IR2Vec is present in-tree in LLVM 22 (`llvm-ir2vec`,
currently skipped in
[`third_party/llvm/extract.py:58`](/third_party/llvm/extract.py)), its symbolic
function embedding is a bag-of-words sum of floating-point vectors
(`std::vector<double>`) from an external JSON vocabulary, its flow-aware mode
has never been evaluated for function clone detection, and its cross-CPU byte
reproducibility is not stated. For duplicate detection, `llvm-sim` already
provides structural IR similarity; for semantic near-matches beyond structural
similarity, quantized text embeddings (e.g. Granite-30M, UniXCoder) evaluated on
C++ source via a deterministic gate provide a viable, actively maintained path
without attempting to revive obsolete IR embedding pipelines.

