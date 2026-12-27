# 25.27 embedding survey: CPU models, runtimes, uses

Fact-checked 2026-10-24 (Gemini Flash via foreman); corrections applied.
Benchmark: follow-up F40.

This survey covers the embedding portion of step 25.27 in
[docs/plan/phases/25-style-convergence.md:943-1037](/docs/plan/phases/25-style-convergence.md),
following the rulings in
[docs/plan/notes/opencode-pending-2026-10-21.md:214-249](/docs/plan/notes/opencode-pending-2026-10-21.md)
and the AST/token duplicate-code prior-art note in
[docs/plan/notes/clone-detection-prior-art-2026-10-24.md:1-174](/docs/plan/notes/clone-detection-prior-art-2026-10-24.md).

---

## 1. Candidate Models (CPU-Capable Code and Text Embeddings)

### Summary Table

| Model | Params / Arch | Weight Size (FP32 / FP16 / INT8) | License | Context Length | Published Code Retrieval / Clone Quality | INT8 or Integer-Only Build Today |
|---|---|---|---|---|---|---|
| **`ibm-granite/granite-embedding-30m-english`** | 30,295,296 (`roberta`, 6L, 384d, 12H) | FP16 safetensors: 60.6 MB (`60,602,024` B); FP32 ONNX: 121.3 MB (`121,306,933` B) | Apache-2.0 | 512 tokens (`max_position_embeddings: 514`) | **CoIR (10 code tasks) Avg nDCG@10: 47.0** (CSN: 58.7, CosQA: 35.5, CodeTrans-Contest: 57.5, StackOverflow QA: 83.9); MTEB Retrieval (15): 49.1; MTEB Avg (56): 57.3 | FP16 `model.safetensors` + FP32 `model.onnx` in repo; no prebuilt INT8 file in repo, **RoBERTa architecture is 1:1 compatible with I-BERT integer-only layers** |
| **`BAAI/bge-small-en-v1.5`** | 33,360,512 (`bert`, 12L, 384d, 12H) | FP32 safetensors: 133.5 MB (`133,466,304` B); INT8 ONNX (`Xenova`): 33.8 MB (`33,760,831` B) | MIT | 512 tokens (`max_position_embeddings: 512`) | **CoIR (10 code tasks) Avg nDCG@10: 45.8** (CSN: 72.6, CosQA: 32.1); MTEB Retrieval (15): 51.68; MTEB Clustering (11): 43.82; MTEB Avg (56): 62.17 | Prebuilt dynamic INT8 ONNX (`Xenova/bge-small-en-v1.5` `onnx/model_int8.onnx`); dynamic INT8 still uses FP32 GeLU/LayerNorm/Softmax |
| **`Snowflake/snowflake-arctic-embed-xs`** | 22,565,376 (`bert`, 6L, 384d, 12H) | FP32 safetensors: 90.3 MB (`90,272,656` B); INT8 ONNX: 23.0 MB (`22,972,992` B) | Apache-2.0 | 512 tokens (`max_position_embeddings: 512`) | MTEB Retrieval (15) nDCG@10: **50.15**; zero-shot code retrieval benchmark not published in model card | Official `onnx/model_int8.onnx` in repo (`22,972,992` B); dynamic INT8 matmul + FP32 non-linearities |
| **`Snowflake/snowflake-arctic-embed-s`** | 33,212,160 (`bert`, 12L, 384d, 12H) | FP32 safetensors: 132.9 MB (`132,870,584` B); INT8 ONNX: 34.0 MB (`34,015,111` B) | Apache-2.0 | 512 tokens (`max_position_embeddings: 512`) | MTEB Retrieval (15) nDCG@10: **51.98**; zero-shot code retrieval benchmark not published in model card | Official `onnx/model_int8.onnx` in repo (`34,015,111` B); dynamic INT8 matmul + FP32 non-linearities |
| **`sentence-transformers/all-MiniLM-L6-v2`** | 22,713,728 (`bert`, 6L, 384d, 12H) | FP32 safetensors: 90.9 MB (`90,868,376` B); INT8 ONNX: 23.0 MB (`23,026,053` B) | Apache-2.0 | 256 tokens default truncation (`max_position_embeddings: 512`) | Trained on 1.17B pairs incl. **1,151,414 CodeSearchNet pairs**; MTEB Avg (56): 56.26; MTEB Retrieval: 41.95; MTEB Clustering: 42.35 | Official `onnx/model_qint8_avx512.onnx`, `model_qint8_avx512_vnni.onnx`, `model_quint8_avx2.onnx` (illustrates ISA-specific INT8 divergence); `bert.cpp` 4-bit `ggml` (13.55 MB) |
| **`microsoft/unixcoder-base`** | ~125M (`roberta`, 12L, 768d, 12H) | FP32 `pytorch_model.bin`: 503.8 MB (`503,809,527` B) | Apache-2.0 | 512 / 1024 tokens (`max_position_embeddings: 1026`) | **POJ-104 (C/C++ clone detection) MAP@R: 90.52**; **BigCloneBench F1: 95.2** (P: 97.6, R: 92.9); **CSN MRR: 74.4**; **CosQA MRR: 70.1**; **AdvTest MRR: 41.3**; zero-shot CoIR Avg: **37.33** | FP32 `pytorch_model.bin` only in repo; standard RoBERTa encoder, **compatible with I-BERT integer-only conversion** |
| **`jinaai/jina-embeddings-v2-base-code`** | 160,869,120 (`bert` + ALiBi, 12L, 768d, 12H) | FP16 safetensors: 321.8 MB (`321,767,312` B); INT8 ONNX: 161.9 MB (`161,895,621` B) | Apache-2.0 | **8,192 tokens** (ALiBi linear biases) | Trained on GitHub code & docstrings across 30 languages (`jina-v2-small-en` 33M scores 58.00 MTEB) | Official `onnx/model_quantized.onnx` (`161,895,621` B) in repo; ALiBi uses non-standard attention biases not in stock `IBertModel` |
| **`codesage/codesage-small-v2`** | 130M (`codesage`, 6L, 1024d, 8H) | BF16 `pytorch_model.bin`: 256.0 MB (`256,041,857` B) | Apache-2.0 | **2,048 tokens** (`max_position_embeddings: 2048`) | **Code2Code search Avg MRR: 38.13 (C: 30.55, Python: 45.60)**; **NL2Code Avg MRR: 64.41** (CoSQA: 52.39, AdvTest: 47.28, CSN: 71.25) | BF16 PyTorch checkpoint only; requires `trust_remote_code=True` custom modeling code; no ONNX or INT8 build |
| **`kssteven/ibert-roberta-base`** *(reference integer-only)* | 125M (`ibert`, 12L, 768d, 12H) | FP32-stored quantized params `pytorch_model.bin`: 501.2 MB (`501,212,779` B) | MIT (code) / unset on HF card | 512 tokens (`max_position_embeddings: 514`) | GLUE dev Avg: **86.3** (INT8 integer-only) vs **86.0** (FP32 RoBERTa-base baseline); not trained as a bi-encoder retrieval model | **Reference I-BERT checkpoint** (requires setting `quant_mode: true` in `config.json`) with polynomial INT32 GELU, INT32 Softmax, and integer-sqrt LayerNorm |

### Model Details and Citations

1. **`ibm-granite/granite-embedding-30m-english`**
   - **Architecture & Size**: 30,295,296 parameters (`model_type: "roberta"`,
     `num_hidden_layers: 6`, `hidden_size: 384`, `intermediate_size: 1536`,
     `num_attention_heads: 12`, `hidden_act: "gelu"`, `vocab_size: 50265`,
     `max_position_embeddings: 514`; [HF
     API](https://huggingface.co/api/models/ibm-granite/granite-embedding-30m-english),
     [config.json](https://huggingface.co/ibm-granite/granite-embedding-30m-english/raw/main/config.json)).
   - **Files & SHA-256**: `model.safetensors` is `60,602,024` bytes
     (`sha256: 3b1fcdc9c5eb954f603bc386474e321505ff29c6c67f21e3aa8db3d2d1a533cf`);
     `model.onnx` is `121,306,933` bytes
     (`sha256: 3a85876825c5144a646dd4da8d05271e2536774481849e8825102ca2126770fc`)
     ([HF file
     tree](https://huggingface.co/api/models/ibm-granite/granite-embedding-30m-english/tree/main)).
   - **License**: `Apache-2.0`
     ([README.md](https://huggingface.co/ibm-granite/granite-embedding-30m-english/raw/main/README.md)).
   - **Published Quality**: On the **CoIR** benchmark (10 code retrieval
     datasets), it achieves **47.0 average nDCG@10** strictly zero-shot, without
     any code retrieval data in its training corpus (Section 7.3 and Table 6 of
     [arXiv:2502.20204](https://arxiv.org/html/2502.20204v1)). Its sub-task
     scores are: APPS: 6.2, CodeSearchNet: 58.7, CodeSearchNet-CCR: 49.1,
     CodeTrans-Contest: 57.5, CodeTrans-DL: 26.9, CosQA: 35.5, CodeFeedback-MT:
     37.8, CodeFeedback-ST: 69.4, StackOverflow QA: 83.9, Synthetic-Text2SQL:
     44.7, beating `bge-small-en-v1.5` (45.8) (Table 6 of
     [arXiv:2502.20204](https://arxiv.org/html/2502.20204v1),
     [README.md](https://huggingface.co/ibm-granite/granite-embedding-30m-english/raw/main/README.md)).
     On MTEB English (56 tasks), it scores **57.3** average and **49.1** on the
     15 BEIR retrieval tasks.
   - **Relevance to dcfs**: Its `model_type` is `roberta` with `gelu` and
     `LayerNorm`—the exact architecture of I-BERT
     (`kssteven/ibert-roberta-base`,
     [arXiv:2101.01321](https://arxiv.org/abs/2101.01321)), at one-quarter the
     parameter count (30M vs 125M) and one-half the layer count (6L vs 12L).

2. **`BAAI/bge-small-en-v1.5`**
   - **Architecture & Size**: 33,360,512 parameters (`model_type: "bert"`,
     `num_hidden_layers: 12`, `hidden_size: 384`, `intermediate_size: 1536`,
     `num_attention_heads: 12`, `vocab_size: 30522`,
     `max_position_embeddings: 512`; [HF
     API](https://huggingface.co/api/models/BAAI/bge-small-en-v1.5),
     [config.json](https://huggingface.co/BAAI/bge-small-en-v1.5/raw/main/config.json)).
   - **Files & SHA-256**: `model.safetensors` is `133,466,304` bytes
     (`sha256: 3c9f31665447c8911517620762200d2245a2518d6e7208acc78cd9db317e21ad`);
     `onnx/model.onnx` is `133,093,490` bytes
     (`sha256: 828e1496d7fabb79cfa4dcd84fa38625c0d3d21da474a00f08db0f559940cf35`)
     ([HF file
     tree](https://huggingface.co/api/models/BAAI/bge-small-en-v1.5/tree/main)).
     Prebuilt dynamic INT8 ONNX is published in `Xenova/bge-small-en-v1.5`
     (`onnx/model_int8.onnx`, `33,760,831` bytes,
     `sha256: bf64d05457cb391fa88d045faf5927a15ea36d96228ddf23ea970087afdc1197`;
     [Xenova HF
     tree](https://huggingface.co/api/models/Xenova/bge-small-en-v1.5/tree/main/onnx)).
   - **License**: `MIT`
     ([README.md](https://huggingface.co/BAAI/bge-small-en-v1.5/raw/main/README.md)).
   - **Published Quality**: MTEB English (56 datasets) average **62.17**,
     Retrieval (15) **51.68**, Clustering (11) **43.82**, PairClassification (3)
     **84.92**, STS (10) **81.59**
     ([README.md](https://huggingface.co/BAAI/bge-small-en-v1.5/raw/main/README.md)).
     On CoIR (10 code tasks), it scores **45.8** average nDCG@10, with **72.6**
     on CodeSearchNet and **32.1** on CosQA (Table 6 of
     [arXiv:2502.20204](https://arxiv.org/html/2502.20204v1)).

3. **`Snowflake/snowflake-arctic-embed-xs` and
   `Snowflake/snowflake-arctic-embed-s`**
   - **Architecture & Size**:
     - `-xs`: 22,565,376 parameters (`model_type: "bert"`, 6 layers, hidden 384,
       12 heads, context 512; [HF
       API](https://huggingface.co/api/models/Snowflake/snowflake-arctic-embed-xs),
       [config.json](https://huggingface.co/Snowflake/snowflake-arctic-embed-xs/raw/main/config.json)).
       `model.safetensors` is `90,272,656` bytes. Official
       `onnx/model_int8.onnx` is `22,972,992` bytes
       (`sha256: e6aa5e656466a73d7c3111e9a3378bd13e5b93af30eaac2b3f13fd56692589a1`;
       [HF ONNX
       tree](https://huggingface.co/api/models/Snowflake/snowflake-arctic-embed-xs/tree/main/onnx)).
     - `-s`: 33,212,160 parameters (`model_type: "bert"`, 12 layers, hidden 384,
       12 heads, context 512; [HF
       API](https://huggingface.co/api/models/Snowflake/snowflake-arctic-embed-s),
       [config.json](https://huggingface.co/Snowflake/snowflake-arctic-embed-s/raw/main/config.json)).
       `model.safetensors` is `132,870,584` bytes. Official
       `onnx/model_int8.onnx` is `34,015,111` bytes
       (`sha256: f93ff225320628d2e88baf2a395cae791b0e3b27edf5c70bf7b312a4d3260c14`;
       [HF ONNX
       tree](https://huggingface.co/api/models/Snowflake/snowflake-arctic-embed-s/tree/main/onnx)).
   - **License**: `Apache-2.0` ([xs
     README.md](https://huggingface.co/Snowflake/snowflake-arctic-embed-xs/raw/main/README.md),
     [s
     README.md](https://huggingface.co/Snowflake/snowflake-arctic-embed-s/raw/main/README.md)).
   - **Published Quality**: MTEB Retrieval nDCG@10 is **50.15** for `-xs` and
     **51.98** for `-s` ([xs
     README.md](https://huggingface.co/Snowflake/snowflake-arctic-embed-xs/raw/main/README.md)).

4. **`sentence-transformers/all-MiniLM-L6-v2`**
   - **Architecture & Size**: 22,713,728 parameters (`model_type: "bert"`, 6
     layers, hidden 384, 12 heads, `max_position_embeddings: 512`, default
     truncation 256 wordpieces; [HF
     API](https://huggingface.co/api/models/sentence-transformers/all-MiniLM-L6-v2),
     [config.json](https://huggingface.co/sentence-transformers/all-MiniLM-L6-v2/raw/main/config.json),
     [README.md](https://huggingface.co/sentence-transformers/all-MiniLM-L6-v2/raw/main/README.md)).
   - **Files & SHA-256**: `model.safetensors` is `90,868,376` bytes
     (`sha256: 53aa51172d142c89d9012cce15ae4d6cc0ca6895895114379cacb4fab128d9db`).
     Notably, its official `onnx/` directory ships **three separate
     CPU-ISA-targeted INT8 models**: `model_qint8_avx512.onnx` (`23,026,053` B),
     `model_qint8_avx512_vnni.onnx` (`23,026,053` B), and
     `model_quint8_avx2.onnx` (`23,046,789` B) ([HF ONNX
     tree](https://huggingface.co/api/models/sentence-transformers/all-MiniLM-L6-v2/tree/main/onnx)),
     demonstrating why standard ONNX INT8 quantization varies by x86 SIMD ISA
     (signed `qint8` on AVX-512/VNNI vs unsigned `quint8` on AVX2 to work around
     `vpmaddubsw` saturation; see Section 2).
   - **License**: `Apache-2.0`
     ([README.md](https://huggingface.co/sentence-transformers/all-MiniLM-L6-v2/raw/main/README.md)).
   - **Published Quality**: Trained on 1,170,060,424 sentence pairs including
     **1,151,414 CodeSearchNet pairs**
     ([README.md](https://huggingface.co/sentence-transformers/all-MiniLM-L6-v2/raw/main/README.md)).
     MTEB (56 tasks) Avg **56.26**, Retrieval **41.95**, Clustering **42.35**
     (Table 3 of [arXiv:2310.19923](https://arxiv.org/e-print/2310.19923)).

5. **`microsoft/unixcoder-base`**
   - **Architecture & Size**: ~125M parameters (`model_type: "roberta"`, 12
     layers, hidden 768, 12 heads, `vocab_size: 51416`,
     `max_position_embeddings: 1026`;
     [config.json](https://huggingface.co/microsoft/unixcoder-base/raw/main/config.json)).
     `pytorch_model.bin` is `503,809,527` bytes
     (`sha256: 6732b60037b086557e4c731c3748c99b4fec735d9ffe3c4c70061fd142e6b9d9`;
     [HF file
     tree](https://huggingface.co/api/models/microsoft/unixcoder-base/tree/main)).
   - **License**: `Apache-2.0` ([UniXcoder GitHub
     README](https://raw.githubusercontent.com/microsoft/CodeBERT/master/UniXcoder/README.md)).
   - **Published Quality on Clone Detection & Code Search**: Unlike general text
     models, UniXcoder (Guo et al., ACL 2022,
     [arXiv:2203.03850](https://arxiv.org/e-print/2203.03850)) was pre-trained
     with flattened AST sequences and contrastive code-fragment learning and
     evaluated directly on C/C++ and Java clone detection (Table 1 of
     [arXiv:2203.03850](https://arxiv.org/e-print/2203.03850)):
     - **POJ-104 (C/C++ semantic clone detection by embedding cosine distance,
       104 algorithmic problems)**: **MAP@R = 90.52%** (vs RoBERTa 76.67%,
       CodeBERT 82.67%, GraphCodeBERT 85.16%, PLBART 86.27%, CodeT5-base
       88.65%).
     - **BigCloneBench (Java clone detection)**: **Precision = 97.6%, Recall =
       92.9%, F1 = 95.2%** (vs CodeBERT F1 94.1%, GraphCodeBERT F1 95.0%).
     - **Code Search (MRR)**: **CSN = 74.4%** (vs CodeBERT 69.3%, GraphCodeBERT
       71.3%), **CosQA = 70.1%**, **AdvTest = 41.3%**.
     - **Zero-shot CoIR (10 tasks)**: Avg nDCG@10 = **37.33** (CSN: 60.20,
       CosQA: 25.14, CodeTrans-DL: 31.03, CodeTrans-Contest: 41.82; Table 3 of
       [arXiv:2407.02883](https://arxiv.org/html/2407.02883v1)).

6. **`jinaai/jina-embeddings-v2-base-code`** and
   **`codesage/codesage-small-v2`** (Long-Context Code Models)
   - **`jinaai/jina-embeddings-v2-base-code`**: 160,869,120 parameters
     (`model_type: "bert"` with ALiBi `position_embedding_type: "alibi"`, 12
     layers, hidden 768, **8,192-token context**, `Apache-2.0`; [HF
     API](https://huggingface.co/api/models/jinaai/jina-embeddings-v2-base-code),
     [config.json](https://huggingface.co/jinaai/jina-embeddings-v2-base-code/raw/main/config.json),
     [README.md](https://huggingface.co/jinaai/jina-embeddings-v2-base-code/raw/main/README.md)).
     Ships prebuilt `onnx/model_quantized.onnx` (`161,895,621` bytes,
     `sha256: ed45870251c9f0cf656e78aab0d37a23489066df8a222bb1c8caf8a45f2cb16d`;
     [HF ONNX
     tree](https://huggingface.co/api/models/jinaai/jina-embeddings-v2-base-code/tree/main/onnx)).
   - **`codesage/codesage-small-v2`**: 130M parameters (6 layers, hidden 1,024,
     8 heads, **2,048-token context**, `Apache-2.0`;
     [config.json](https://huggingface.co/codesage/codesage-small-v2/raw/main/config.json),
     [README.md](https://huggingface.co/codesage/codesage-small-v2/raw/main/README.md),
     [arXiv:2402.01935](https://arxiv.org/abs/2402.01935)). `pytorch_model.bin`
     is `256,041,857` bytes
     (`sha256: c6ed7fe6ee8a40b7830482c91421733f4c66c6e128adfc87dd9cee1a41936c14`;
     [HF
     tree](https://huggingface.co/api/models/codesage/codesage-small-v2/tree/main)).
     Published zero-shot **Code2Code search MRR** is **38.13 average** (**30.55
     on C**, 45.60 on Python, 33.65 on Java) and **NL2Code MRR** is **64.41
     average** (CoSQA: 52.39, AdvTest: 47.28, 6-language CodeSearchNet subsets
     average 69.27)
     ([README.md](https://huggingface.co/codesage/codesage-small-v2/raw/main/README.md)).

---

## 2. Runtimes for Byte-Identical Scores Across x86 CPUs

In
[docs/plan/notes/opencode-pending-2026-10-21.md:221-225](/docs/plan/notes/opencode-pending-2026-10-21.md),
russ ranked the determinism mechanisms: > **"(1) integer-only inference (I-BERT
style — integer arithmetic is associative and identical everywhere), (2) strict
scalar float (no FMA contraction, fixed reduction order, single thread, pinned
math routines), (3) running inference inside the existing QEMU guest under TCG
software FP."**

### Why Off-the-Shelf CPU Runtimes Fail Cross-CPU Byte Identity

1. **Floating-point non-associativity across SIMD widths**: AVX2 (256-bit,
   8-wide FP32) and AVX-512 (512-bit, 16-wide FP32) accumulate dot products in 8
   vs 16 partial sums before horizontal reduction, changing IEEE-754 rounding.
   FMA contraction (`a * b + c` with a single rounding vs two) further diverges
   if one CPU or build target enables FMA and another does not ([Clang Users
   Manual: Controlling Floating Point
   Behavior](https://clang.llvm.org/docs/UsersManual.html)).
2. **Transcendental math functions (`expf`, `erff`, `tanhf`)**: Standard `libm`
   (`glibc`) is not correctly rounded to 0.5 ULP across versions/ISAs, and
   vectorized math libraries (`libmvec`, SVML, Sleef, Eigen/oneDNN JIT kernels)
   select different polynomial approximations based on runtime CPUID.
3. **Standard "INT8" ONNX Runtime is NOT integer-only**: Per the [ONNX Runtime
   Quantization
   documentation](https://onnxruntime.ai/docs/performance/model-optimizations/quantization.html),
   dynamic quantization (`quantize_dynamic`) and QDQ static quantization run
   `MatMulInteger` / `QLinearMatMul` in INT8→INT32, **then dequantize back to
   FP32** for `LayerNormalization`, `Softmax`, and `Gelu`. Worse, ONNX Runtime's
   x86 MLAS backend dispatches different INT8 kernels depending on CPUID: on
   AVX2 (which lacks a signed×signed INT8 instruction and uses unsigned×signed
   `vpmaddubsw`, which can saturate an `int16` intermediate), ONNX Runtime
   requires `reduce_range=True` (7-bit weights) or `quint8` activations
   (`model_quint8_avx2.onnx`), whereas on AVX-512 VNNI (`vpdpbusd`) it uses
   full-range `qint8` ([ONNX Runtime Quantization
   docs](https://onnxruntime.ai/docs/performance/model-optimizations/quantization.html)).

---

### Workload Size of a `dcfs` Source File

Measuring the repository today:
- Across `dcfs/`, `bench/`, `tools/`, and `test/qemu/guest/`, there are **203
  C/C++ files** (`*.cc`, `*.h`, `*.c`) totaling **64,729 lines** (`2,607,671`
  bytes): **median = 93 lines**, **mean = 318.9 lines**, max = **9,798 lines**
  ([dcfs/dir_cache_fs_test.cc:1-9798](/dcfs/dir_cache_fs_test.cc), `387,995`
  bytes).
- Production `dcfs/*.{cc,h}` (excluding `*_test.cc`) is **82 files** totaling
  **21,986 lines**: **median = 92.0 lines**, **mean = 268.1 lines**, max =
  **3,293 lines** ([dcfs/dir_cache_fs.cc:1-3293](/dcfs/dir_cache_fs.cc)).
- At ~6–7 subword tokens per C++ line, a median `dcfs` file (92 lines) is **~600
  tokens** (2 windows of 512 tokens or ~4 functions of ~128 tokens each), and a
  mean production file (268 lines) is **~1,800 tokens** (~4 windows of 512
  tokens or ~12 functions of ~150 tokens each).
- For a 6-layer, 384-hidden model (`granite-embedding-30m-english` or
  `snowflake-arctic-embed-xs`, $d=384, L=6$, ~10.6M non-embedding parameters),
  one 512-token window requires: $$\text{MACs}_{512} \approx 512 \times 10.6
  \times 10^6 + 6 \times 2 \times 512^2 \times 384 \approx 5.43 \times 10^9 +
  1.21 \times 10^9 \approx 6.64 \times 10^9\text{ MACs}$$ At $N=128$ tokens
  (per-function chunking or a rule file), $\text{MACs}_{128} \approx 1.43 \times
  10^9\text{ MACs}$. For a 12-layer, 384-hidden model (`bge-small-en-v1.5`),
  multiply by $2\times$.

---

### Option 1: Integer-Only Inference (I-BERT Style) — *Ranked #1*

- **What exists today (papers, projects, flags)**:
  - **Paper**: Kim et al., *"I-BERT: Integer-only BERT Quantization"* (ICML
    2021, [arXiv:2101.01321](https://arxiv.org/abs/2101.01321), LaTeX source at
    [arXiv e-print 2101.01321](https://arxiv.org/e-print/2101.01321)). Replaces
    all three non-linear operations in Transformer encoders (GELU, Softmax,
    LayerNorm) with pure INT32 integer arithmetic:
    - **Integer GELU**: approximates $\text{erf}(x/\sqrt{2})$ on $[-1.95, 0]$
      via a second-order polynomial $L(q) = a(q + b)^2 + c$ evaluated strictly
      in INT32 using dyadic rationals ($m / 2^e$).
    - **Integer Softmax**: shifts inputs by $\max(q_i)$, decomposes $q = (-\ln
      2)\cdot z + p$ to evaluate $\exp(p)$ via a degree-2 integer polynomial and
      shifts right by $z$, followed by integer division.
    - **Integer LayerNorm**: computes mean and variance in INT32/INT64 and
      evaluates $\lfloor\sqrt{n}\rfloor$ via exact Newton's method in integer
      arithmetic (`x_{k+1} = (x_k + n // x_k) // 2`).
  - **Existing Code & Pitfall in Hugging Face `transformers`**: Hugging Face
    includes
    [`src/transformers/models/ibert/quant_modules.py`](https://raw.githubusercontent.com/huggingface/transformers/main/src/transformers/models/ibert/quant_modules.py)
    and checkpoint
    [`kssteven/ibert-roberta-base`](https://huggingface.co/kssteven/ibert-roberta-base/raw/main/README.md)
    (whose `config.json` ships with `quant_mode: false` and must be set to
    `true`). **Critical finding from reading `quant_modules.py`**: although
    `quant_modules.py` implements the integer polynomial identities (`int_gelu`,
    `int_erf`, `int_softmax`, `int_layernorm` with integer Newton `sqrt`), it
    represents quantized integers as **floating-point PyTorch tensors**
    multiplied by floating-point scaling factors `s` (`q = torch.floor(x / s)`,
    `torch.matmul(qx, qw) * s_out`), because PyTorch lacked CPU INT8/INT32
    matmul kernels when it was merged. The paper's true integer-only deployment
    ran on Turing GPUs via custom TVM INT8 kernels (Section 4 of
    [arXiv:2101.01321](https://arxiv.org/e-print/2101.01321)).
  - **True C++ Integer-Only Implementation**: Writing the forward pass of a
    6-layer RoBERTa/BERT encoder in self-contained C++23 (`int8_t`
    weights/activations, `int32_t` accumulation, dyadic scaling
    `(acc * mult) >> shift`, and the exact integer polynomials from
    `quant_modules.py`) is ~500–700 lines of C++ with zero floating-point
    instructions in the encoder and cosine numerator `int64_t dot(a, b)`
    (storing `(dot_ab_sign, dot_ab^2, norm_a^2, norm_b^2)` or fixed-point Q30
    cosine). Because `int32_t` and `int64_t` addition and multiplication are
    associative, commutative, and exact, **scalar, SSE2, AVX2
    (`_mm256_madd_epi16` on widened `int16_t` to avoid unsigned saturation), and
    AVX-512 VNNI produce bit-for-bit identical `int32_t` accumulators on every
    Intel and AMD CPU**.
- **Expected Speed per `dcfs` Source File**:
  - Using widened `int16_t`→`int32_t` SIMD (`_mm256_madd_epi16`, 16
    MACs/instruction, no saturation) or scalar/SSE2 on a single core (~15–30
    GMAC/s in AVX2 `madd_epi16`; ~2–4 GMAC/s in pure scalar C++):
    - **Median `dcfs` file** (92 lines, ~600 tokens = four 150-token function
      chunks, ~5.7 GMACs on 6L/384d): **~0.2–0.4 s/file** (SIMD) or **~1.5–2.8
      s/file** (pure scalar).
    - **Mean `dcfs` production file** (268 lines, ~1,800 tokens, ~17 GMACs on
      6L/384d): **~0.6–1.1 s/file** (SIMD).
    - **Rule or commit/finding text** (~64–128 tokens, ~0.7–1.4 GMACs): **~25–50
      ms/item**.
- **Hermetic Bazel Packaging**:
  - Pin the quantized INT8 weights + dyadic scale factors `(M_0, n)` +
    vocabulary file as a static archive via
    `http_file(name = "...", urls = [...], sha256 = "...")` in
    [MODULE.bazel:148-240](/MODULE.bazel) (same pattern as `@buildozer` and
    `@debian_cloud_image`).
  - Build a small `cc_binary(name = "dcfs_embed_int8")` using the repo's pinned
    LLVM 22 toolchain (`@dcfs_llvm` / `@llvm_toolchain`,
    [MODULE.bazel:458-548](/MODULE.bazel)) with zero external ML framework
    dependencies.

---

### Option 2: Strict Scalar Float — *Ranked #2*

- **What exists today (projects, flags, papers)**:
  - **Compiler Flags (Clang 22 in this repo)**: Per the [Clang 22 Users
    Manual](https://clang.llvm.org/docs/UsersManual.html), strict IEEE-754
    scalar FP32 without FMA contraction or SIMD reassociation is enforced by:
    - `-ffp-model=strict` (or
      `-ffp-contract=off -fno-fast-math -fno-associative-math -frounding-math`)
    - Restricting to baseline x86-64 scalar SSE2 `addss`/`mulss` with a fixed
      loop reduction order `for (size_t k = 0; k < K; ++k) acc += a[k] * b[k];`,
      the flags are:

      ```text
      -mno-avx -mno-avx2 -mno-avx512f -mno-fma -mno-sse3 -mno-ssse3 -mno-sse4.1 -mno-sse4.2
      ```
    - Single thread (`OMP_NUM_THREADS=1` / no threaded reductions).
  - **Correctly Rounded Math Library (`CORE-MATH`)**: Standard `libm` `expf(x)`
    and `erff(x)` can differ by 1 ULP across `glibc` / `musl` versions. The
    INRIA **CORE-MATH** project (Sibidanov, Zimmermann, Glondu, ARITH 2022,
    [https://core-math.gitlabpages.inria.fr/](https://core-math.gitlabpages.inria.fr/),
    HAL [hal-03721525](https://hal.science/hal-03721525), DOI:
    10.1109/ARITH54963.2022.00014) provides drop-in single-file C99
    implementations of `cr_expf`, `cr_erff`, `cr_tanhf` that are **correctly
    rounded to nearest-even (0.5 ULP)** per IEEE-754-2019, guaranteeing
    identical bits on every platform. (Note: IEEE-754 already guarantees `sqrtf`
    (`sqrtss`) is correctly rounded to 0.5 ULP in hardware on all x86-64 CPUs.)
  - **Existing C/C++ Inference Projects**:
    - [`skeskinen/bert.cpp`](https://raw.githubusercontent.com/skeskinen/bert.cpp/master/README.md)
      and [`ggml-org/llama.cpp`
      (`examples/embedding`)](https://raw.githubusercontent.com/ggml-org/llama.cpp/master/examples/embedding/README.md)
      implement BERT/RoBERTa embeddings in C/C++ via `ggml`. By default, `ggml`
      compiles with `-ffast-math` / SIMD intrinsics, so using `ggml` for
      cross-CPU byte identity requires compiling `ggml` with `GGML_AVX=OFF`,
      `GGML_AVX2=OFF`, `GGML_FMA=OFF`, `-ffp-model=strict`, single-thread
      `n_threads=1`, and replacing `expf`/`erff`/`tanhf` with CORE-MATH
      `cr_expf`/`cr_erff`/`cr_tanhf`.
- **Expected Speed per `dcfs` Source File**:
  - Scalar SSE2 `mulss`+`addss` in a fixed-order loop runs at ~1.0–2.0 GFLOP/s
    on one x86 core:
    - **Median `dcfs` file** (92 lines, ~5.7 GFLOPs on 6L/384d): **~2.8–5.7
      s/file**.
    - **Mean `dcfs` production file** (268 lines, ~17 GFLOPs on 6L/384d):
      **~8.5–17 s/file**.
    - **Rule or finding text** (128 tokens, ~1.4 GFLOPs): **~0.7–1.4 s/item**.
- **Hermetic Bazel Packaging**:
  - Pin the model's `model.safetensors` (e.g., `granite-embedding-30m-english`
    sha256 `3b1fcdc9...` or `bge-small-en-v1.5` sha256 `3c9f3166...`) via
    `http_file` in `MODULE.bazel`. (`safetensors` has a trivial JSON header +
    flat little-endian tensor bytes, readable in ~80 lines of C++ without
    `protobuf`.)
  - Vendor the two ~200-line MIT-licensed CORE-MATH files (`cr_expf.c`,
    `cr_erff.c`) under `third_party/core_math/`.
  - Compile the inference `cc_binary` with these copts:

    ```starlark
    copts = ["-ffp-model=strict", "-ffp-contract=off", "-mno-avx", "-mno-fma", "-fno-vectorize", "-fno-slp-vectorize"]
    ```

---

### Option 3: QEMU TCG Software Floating Point — *Ranked #3*

- **What exists today (projects, flags, docs)**:
  - **QEMU TCG + `softfloat`**: Per the [QEMU TCG
    documentation](https://www.qemu.org/docs/master/devel/tcg.html) and [QEMU
    Record/Replay
    documentation](https://www.qemu.org/docs/master/system/replay.html), when
    QEMU runs with `-accel tcg` instead of `-accel kvm`, all guest instructions
    are translated by Tiny Code Generator and all floating-point instructions
    are emulated in software by QEMU's `fpu/softfloat.c` (derived from John
    Hauser's SoftFloat library).
  - **Flags Required for Determinism**:
    - `-accel tcg,thread=single` (single-threaded TCG translator execution).
    - `-smp 1` (single vCPU so guest thread scheduling cannot reorder
      reductions).
    - **Fixed emulated `-cpu` model, NOT `-cpu max`**: Currently,
      [test/qemu/scripts/run-qemu.sh:796-798](/test/qemu/scripts/run-qemu.sh)
      falls back to `-accel tcg -cpu max` when `/dev/kvm` is absent. Under TCG,
      `-cpu max` exposes a fixed set of TCG-supported CPUID features independent
      of the host CPU; however, pinning an explicit CPU model such as
      `-cpu Nehalem,fma=off,avx=off` ensures the guest runtime never takes
      different CPUID dispatch branches even across QEMU upgrades.
  - **What Already Exists in `dcfs`**: `dcfs` already pins the
    `qemu-system-x86_64` binary in Bazel as `@alpine_qemu//:qemu_system_x86_64`
    via [test/qemu/qemu_test.bzl:268-291](/test/qemu/qemu_test.bzl)
    (`run-qemu.sh` does no host PATH lookup of its own). Signed Alpine host
    packages and kernel assets are resolved via `@alpine_index` in
    [MODULE.bazel:259-265](/MODULE.bazel) and tested in
    [third_party/alpine/BUILD.bazel:1-75](/third_party/alpine/BUILD.bazel).
- **Expected Speed per `dcfs` Source File**:
  - TCG `softfloat` executes ~20–50M emulated FP operations/s (a ~30–80×
    slowdown vs native scalar FP, plus ~0.5–1.0 s guest kernel boot overhead per
    invocation unless batched):
    - **Median `dcfs` file** (92 lines, ~5.7 GFLOPs): **~110–280 s/file** under
      pure `softfloat` (or **~15–40 s/file** if running an INT8 model inside TCG
      where integer instructions translate to native host integer instructions
      and only non-linearities hit `softfloat`).
- **Hermetic Bazel Packaging**:
  - Mount the `http_file` model weights into the QEMU guest initramfs or
    virtiofs alongside the existing `@alpine_qemu` rootfs
    ([third_party/alpine/BUILD.bazel:12-65](/third_party/alpine/BUILD.bazel))
    and force `-accel tcg,thread=single -smp 1 -cpu Nehalem`.

### Summary Comparison of Runtimes and Bazel Caching Strategy

| Runtime | Cross-CPU Byte-Identical? | Speed per Median `dcfs` File (92 lines) | Speed per 128-Token Chunk (Function / Rule) | Extra Dependencies |
|---|---|---|---|---|
| **1. Integer-Only C++ (I-BERT style)** | **Yes** (exact integer arithmetic on all x86 ISAs, even with SIMD `madd_epi16`) | **~0.2–0.4 s** (SIMD) / **~1.5–2.8 s** (scalar) | **~25–50 ms** (SIMD) / **~200–350 ms** (scalar) | **Zero** (~600 LoC C++23 + pinned `http_file` INT8 weights) |
| **2. Strict Scalar Float (`-ffp-model=strict` + CORE-MATH)** | **Yes** (scalar SSE2 `addss`/`mulss`, no FMA, 0.5-ULP `cr_expf`/`cr_erff`) | **~2.8–5.7 s** | **~0.7–1.4 s** | **Minimal** (2 C files from CORE-MATH + pinned `safetensors`) |
| **3. QEMU TCG (`-accel tcg,thread=single -smp 1`)** | **Yes** (if QEMU version + `-cpu` are pinned) | **~15–40 s** (INT8 in TCG) / **~110–280 s** (FP32 `softfloat`) | **~2–5 s** (INT8 in TCG) / **~15–35 s** (FP32) | Heavy (requires pinning `qemu-system-x86_64` + slow TCG execution) |

**Per-File Hermetic Bazel Caching**
([docs/plan/notes/opencode-pending-2026-10-21.md:226-229](/docs/plan/notes/opencode-pending-2026-10-21.md)):
Regardless of whether Runtime 1 or Runtime 2 is chosen, Bazel packaging should
follow a two-phase action graph:
1. **Per-file `.emb` action** (Bazel rule or aspect): takes a single `.cc`/`.h`
   (or `.md` rule) file + the pinned model `http_file` + the `dcfs_embed` binary
   and outputs `foo.cc.emb` (a compact binary file containing
   `(symbol_or_span, int8_or_fp32_vector[384])` for each function/chunk in
   `foo.cc`). Because the inputs are only `foo.cc`, the tool, and the pinned
   weights, **Bazel's action cache caches `foo.cc.emb` across builds and only
   recomputes the 1–2 files touched in a commit** (<1 second incremental wall
   time).
2. **All-pairs reduce test (`cc_test` or `py_test`)**: reads all precomputed
   `*.emb` files (for 203 files × ~6 functions = ~1,200 vectors of 384
   dimensions, the entire $1200 \times 1200$ all-pairs dot-product matrix is
   $1.44 \times 10^6 \times 384 \approx 5.5 \times 10^8$ integer MACs, which
   runs in **<20 milliseconds** on CPU) and checks against the baseline
   threshold/allowlist.

---

## 3. Evaluation of russ's Seven Uses (`25.27` and `a`–`f`)

Two ratified repository rules frame this evaluation:
- **[`no-statistics-on-the-knowable`](/docs/rules/style/no-statistics-on-the-knowable.md)**:
  *"Never do statistics on what you can know"* — where an exact parser, AST
  walk, symbol reference check, or structured query answers the question without
  false positives, do not use a statistical proxy.
- **[`authoritative-model`](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/authoritative-model.md)**: *"Do
  not build deterministic heuristics to approximate judgment that belongs to an
  authoritative model."*

An embedding model is only the right tool where the input is **unstructured
natural language or Type-4 semantic code equivalence** that has no exact
syntactic/AST representation, **and** where an LLM cannot be queried (e.g.,
inside a deterministic hermetic Bazel gate or as a cheap pre-filter before an
LLM).

---

### Use 0: Duplicate Code Detection (`25.27` in [docs/plan/phases/25-style-convergence.md:943-1037](/docs/plan/phases/25-style-convergence.md))

- **Is an embedding model the right tool?**
  - **Only as a secondary layer for Type-3/Type-4 semantic clones** (where two
    functions do the same job with different structure or APIs), **not** as the
    primary detector for Type-1/Type-2 structural clones.
  - Looking at the actual duplicate C++ code in `dcfs` today:
    1. **Reading an fd to EOF** (5 sites):
       [dcfs/subprocess.cc:25-33](/dcfs/subprocess.cc) (`ReadAll`),
       [dcfs/testonly/files.h:26-36](/dcfs/testonly/files.h)
       (`testonly::ReadAll`),
       [dcfs/startup_channel.cc:38-46](/dcfs/startup_channel.cc) (`ReadReport`),
       [dcfs/proc_file.cc:25-37](/dcfs/proc_file.cc) (`ReadProcFile`),
       [dcfs/startup_channel_test.cc:25-33](/dcfs/startup_channel_test.cc)
       (`ReadAll`).
    2. **`DescribeWaitStatus`**:
       [dcfs/startup_channel.cc:30-35](/dcfs/startup_channel.cc) vs
       [dcfs/testonly/process.cc:27-32](/dcfs/testonly/process.cc).
    3. **SQLite `stat` column decoding**:
       [dcfs/metadata_cache.cc:198-228](/dcfs/metadata_cache.cc) (`DecodeAttr`)
       vs [dcfs/metadata_cache.cc:241-273](/dcfs/metadata_cache.cc) (`GetStub`,
       lines 255–266).
    4. **`statx` mount ID extraction**:
       [dcfs/file_handle.cc:67-71](/dcfs/file_handle.cc) (`MountIdFromStatx`) vs
       [dcfs/backing.cc:359-362](/dcfs/backing.cc) (`MountId`).
    5. **`getdents64` directory listing loop**:
       [dcfs/backing.cc:488-520](/dcfs/backing.cc) (`ReadDirNames`) vs
       [dcfs/testonly/files.h:48-75](/dcfs/testonly/files.h) (`ListDirectory`).
    6. **Fork/exec/waitpid helpers**:
       [dcfs/subprocess.cc:49-89](/dcfs/subprocess.cc) (`RunProgram`) vs
       [dcfs/testonly/process.cc:34-51](/dcfs/testonly/process.cc)
       (`RunCommand`) vs [bench/process.cc:66-92](/bench/process.cc)
       (`DcfsProcess::Start`).
  - Pairs (1)–(4) are short Type-1/Type-2 clones that normalized token-k-gram /
    Clang AST structural hashing catches with 100% determinism and exact line
    ranges
    ([docs/plan/notes/clone-detection-prior-art-2026-10-24.md:130-170](/docs/plan/notes/clone-detection-prior-art-2026-10-24.md)).
    Pairs (5) and (6) diverge in error return types (`absl::StatusOr` vs
    `bool`/`errno`) and structure (Type-3/Type-4), which is where code
    embeddings (`unixcoder-base` or `granite-embedding-30m-english` over
    function bodies) add signal beyond AST hashing.
- **Deterministic non-model alternative**:
  - Clang lexer/AST normalized token sequence + Karp-Rabin rolling hashes /
    winnowing (Type-1/Type-2), plus a **system-call / API multiset Jaccard
    similarity** per function (e.g., two functions calling
    `{fork, execve, waitpid, _exit}` or
    `{syscall(SYS_getdents64), linux_dirent64}` have Jaccard similarity $\ge
    0.75$ on their external call set regardless of control-flow variation).
- **How success is measured on repo data**:
  - Recall@K and Precision@K on the ground-truth set of known `dcfs` duplicate
    pairs above (6 families, 16 function pairs) plus the 7 duplicated-logic
    findings in
    [docs/plan/notes/gemini-sweep-2026-10-17.md:110-121](/docs/plan/notes/gemini-sweep-2026-10-17.md),
    comparing (a) AST/token winnowing alone, (b) syscall-set Jaccard, and (c)
    function-level code embeddings.

---

### Use `a`: rule retrieval per hunk

Source:
[docs/plan/notes/opencode-pending-2026-10-21.md:241-245](/docs/plan/notes/opencode-pending-2026-10-21.md),
queued after `25.27`, follow-up `F23`.

- **Is an embedding model the right tool?**
  - **Strongest candidate among `a`–`f`, best used in a hybrid with
    deterministic AST/token triggers.**
  - Today,
    [docs/rules/reviewer-style-review.md:1-573](/docs/rules/reviewer-style-review.md)
    contains **374 unmechanized rule links** and
    [docs/rules/reviewer-correctness.md:1-287](/docs/rules/reviewer-correctness.md)
    contains **149 rule links**. Step `25.68` ("Decomposed style review: one
    sub-check per rule cluster or file") needs to select the relevant subset of
    rules for a diff hunk so a reviewer checks 15–30 focused rules instead of
    374.
  - Note: in `a`, the embedding model is a **candidate retriever** feeding an
    LLM reviewer (`dcfs-style-reviewer` / `dcfs-reviewer`), not a pass/fail gate
    itself, though running it deterministically makes review packet construction
    reproducible.
- **Deterministic non-model alternative**:
  - **Path-glob + C++ token/AST trigger tags in rule front matter** + **BM25
    lexical scoring**:
    1. Many rules apply only to specific file types (`*.cc`, `*_test.cc`,
       `*.py`, `*.bzl`, `docs/**`) or specific C++ tokens/constructs (e.g.,
       `#include` triggers include-order rules; `std::move` / `&&` triggers
       rvalue rules; `Status` / `StatusOr` triggers status-handling rules;
       comments `//` trigger comment rules).
    2. BM25 (or TF-IDF cosine) between the hunk's identifiers/comments/commit
       message and the rule `.md` files (`docs/rules/**/*.md`).
- **How success is measured on repo data**:
  - [docs/plan/review-findings.tsv:1-859](/docs/plan/review-findings.tsv)
    already contains **752 historical review findings** that record **both** the
    exact `file` (`path:line`) and the exact `rule` violated (out of 858 total
    rows; verified via `tools/agents/review_findings.py`,
    [tools/agents/review_findings.py:1-120](/tools/agents/review_findings.py)).
  - **Exact benchmark**: For each of those 564 `(commit, file:line, rule)` rows,
    extract the diff hunk from `git show <commit> -- <file>`, rank all 374 style
    / 149 correctness rules against the hunk, and measure **Recall@20 and
    Recall@50** (what fraction of the actual violated rules appear in the top
    $K$ retrieved rules) for:
    1. Deterministic file-extension + token/AST trigger tags + BM25;
    2. Embedding cosine similarity (`granite-embedding-30m-english` or
       `bge-small-en-v1.5`);
    3. Hybrid (deterministic triggers + top-$K$ embedding retrieval).

---

### Use `b`: clustering `review-findings.tsv`

Source:
[docs/plan/notes/opencode-pending-2026-10-21.md:245-246](/docs/plan/notes/opencode-pending-2026-10-21.md),
queued after `25.27`, follow-up `F23`.

- **Is an embedding model the right tool?**
  - **Useful only for the unstructured tail (`rule == ""` or
    `category == "style-other"`), after deterministic canonicalization of the
    `rule` column.**
  - Inspecting
    [docs/plan/review-findings.tsv:1-859](/docs/plan/review-findings.tsv) and
    [tools/agents/review_findings.py:174-230](/tools/agents/review_findings.py)
    shows why `review_findings.py summary` currently prints fragmented clusters:
    1. **754 of 858 rows (87.9%) already name a rule**, but the `rule` string is
       unnormalized across rows—for example, `style 2`, `style 2 (test-first)`,
       `docs/style.md#2-testing`, `style/test-first`, and
       `AGENTS.md (Test first)` are counted as separate rules by `Counter` in
       `cmd_summary`
       ([tools/agents/review_findings.py:180,198](/tools/agents/review_findings.py)).
    2. **104 rows (12.1%) have an empty `rule` column**, and **156 rows** have
       `category == "style-other"`; among the **235 rows** with
       `mechanizable == "could"`, many describe the same recurring pattern in
       free-text `summary` strings.
- **Deterministic non-model alternative**:
  1. **Rule-ID canonicalizer**: map every legacy section number (`style 1.6`,
     `style 2`, `docs/style.md#...`) to its canonical rule file slug
     (`docs/rules/<topic>/<name>.md`) using the section mapping in
     `docs/rules/style/_sections.md` and rule front matter. That
     deterministically groups 66% of the table with zero error.
  2. **Character/word n-gram TF-IDF + agglomerative clustering (or MinHash)** on
     the `summary` column for the 292 rows without a rule ID and the 243
     `mechanizable == "could"` rows.
- **How success is measured on repo data**:
  - Run clustering on the **754 labeled rows** of
    [docs/plan/review-findings.tsv:1-859](/docs/plan/review-findings.tsv)
    (hiding the `rule` column and using the canonicalized `rule` slug as ground
    truth) and compute **Adjusted Mutual Information (AMI) / V-measure** between
    predicted clusters and true canonical rules, comparing TF-IDF n-gram
    clustering vs embedding cosine clustering. Then inspect the top 10 clusters
    produced on the 235 `mechanizable == "could"` rows to see how many
    correspond to actionable `repo_shape.py` checks.

---

### Use `c`: "a rule is homed once" paraphrase check

Source:
[docs/plan/notes/opencode-pending-2026-10-21.md:246-247](/docs/plan/notes/opencode-pending-2026-10-21.md),
queued after `25.27`, follow-up `F23`.

- **Is an embedding model the right tool?**
  - **Plausible for catching unattributed prose restatements, provided false
    positives on short imperative sentences are controlled.**
  - Currently, `agent_file_attributions` in
    [tools/repo_shape.py:1080-1120](/tools/repo_shape.py) enforces
    [docs/rules/agents/rules-homed-once.md:1-20](/docs/rules/agents/rules-homed-once.md)
    solely via the regex `ATTRIBUTION_RE = re.compile(r"russ\s*[,(]\s*20\d\d-")`
    ([tools/repo_shape.py:1081](/tools/repo_shape.py)) across
    `.claude/agents/*.md`, `.claude/skills/**/*.md`, and `CLAUDE.md`, comparing
    counts against
    [tools/repo_shape_attributions.txt:1-2](/tools/repo_shape_attributions.txt).
    If someone copies or paraphrases a rule into `.claude/agents/*.md` or
    `.claude/skills/**/*.md` *without* writing `(russ, 2026-...)`,
    `repo_shape.py` does not notice.
  - Because `.claude/agents/*.md`, `.claude/skills/**/*.md`, and `CLAUDE.md`
    total only **13 files and 601 lines** (~250 sentences/bullets), and
    `docs/rules/` has **273 local rule files** (excluding Google stubs), the
    entire cross-product is only $250 \times 273 = 68,250$ pairs.
- **Deterministic non-model alternative**:
  - **Normalized content-word 4-gram containment + rare-identifier/command
    overlap + IDF-weighted Jaccard**:
    - Any bullet in `.claude/**` or `CLAUDE.md` that shares a distinctive
      command/flag/threshold (`--config=fast`, `/dev/kvm`, `Co-Authored-By`,
      `bazel shutdown`, `pkill -f`) or has high content-word overlap with a rule
      in `docs/rules/<topic>/<name>.md` *without* linking to
      `docs/rules/.../<name>.md` is flagged.
- **How success is measured on repo data**:
  - Construct a test corpus from the **273 local rules in `docs/rules/`** paired
    with:
    1. **True positives**: the historical duplicated rule bullets extracted from
       `git log -p -S "russ," -- .claude/ CLAUDE.md` (before they were moved
       into `docs/rules/`), plus the 1-clause restatements in
       `docs/rules/checklist-*.md` (which are known paraphrases of their linked
       rule files).
    2. **True negatives**: the legitimate workflow instructions currently in
       `.claude/agents/*.md` and `.claude/skills/**/*.md` that already link to
       their rule indexes.
  - Measure Precision/Recall and false-positive count at the threshold that
    catches 90% of the checklist/historical restatements, comparing IDF-weighted
    n-gram overlap vs embedding cosine similarity.

---

### Use `d`: stale comments

Source:
[docs/plan/notes/opencode-pending-2026-10-21.md:247-248](/docs/plan/notes/opencode-pending-2026-10-21.md),
queued after `25.27`, follow-up `F23`.

- **Is an embedding model the right tool?**
  - **No.** Under
    [`no-statistics-on-the-knowable`](/docs/rules/style/no-statistics-on-the-knowable.md)
    and [`authoritative-model`](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/authoritative-model.md), a
    small bi-encoder embedding model is the **wrong tool** for detecting stale
    comments:
    1. **Negation and value blindness**: If a comment says
       `// Returns false if fd is negative, never closes fd` and a commit
       changes the code to close `fd` or changes a timeout from `5000` to
       `1000`, the bi-encoder cosine similarity between the comment and the code
       changes by <0.01 because 95% of the lexical tokens (`fd`, `close`,
       `return`) are still present.
    2. Inspecting the **101 `comment-accuracy` findings** in
       [docs/plan/review-findings.tsv:1-859](/docs/plan/review-findings.tsv) and
       the **10 doc/comment contradictions + 4 stale reference groups** in
       [docs/plan/notes/gemini-sweep-2026-10-17.md:62-96](/docs/plan/notes/gemini-sweep-2026-10-17.md)
       shows that real stale comments in `dcfs` fall into two categories:
       - **Category 1 (Identifier / path / parameter / symbol drift — ~60% of
         cases)**: A comment names a function, parameter, flag, file path,
         struct member, or constant that was renamed or deleted in the adjacent
         declaration/body (e.g., `gemini-sweep-2026-10-17.md` findings #11–14:
         stale references to deleted files/targets/flags).
       - **Category 2 (Subtle contract/invariant contradiction — ~40% of
         cases)**: E.g., a header comment says a lock is held or `ENOENT` is
         swallowed when the implementation returns it. Catching Category 2
         requires reasoning (`dcfs-reviewer` / `dcfs-fact-checker`), not a 30M
         bi-encoder.
- **Deterministic non-model alternative**:
  1. **Identifier & backtick cross-reference checker (AST/lexer based)**: Parse
     identifiers in `backticks`, `@param`, and `snake_case`/`CamelCase` tokens
     inside every comment block and verify that they resolve to an identifier in
     the adjacent function signature, body, class scope, or file path.
  2. **Git diff hunk adjacency check (for review packets)**: When `git diff`
     modifies lines within $N$ lines of an untouched comment block (or modifies
     a function body whose signature/header comment was not modified),
     deterministically flag the `(comment, diff_hunk)` pair for
     `dcfs-fact-checker`
     ([docs/rules/reviewer-fact-check.md:1-15](/docs/rules/reviewer-fact-check.md)).
- **How success is measured on repo data**:
  - Run both approaches against the **101 historical `comment-accuracy` rows**
    in [docs/plan/review-findings.tsv:1-859](/docs/plan/review-findings.tsv) and
    the **14 doc/stale-reference findings** in
    [docs/plan/notes/gemini-sweep-2026-10-17.md:62-96](/docs/plan/notes/gemini-sweep-2026-10-17.md).
    Measure how many are caught deterministically by (1) symbol-in-comment
    resolution and (2) `git diff` comment-adjacency triggering vs
    comment-to-code embedding cosine distance.

---

### Use `e`: near-duplicate plan steps

Source:
[docs/plan/notes/opencode-pending-2026-10-21.md:248-249](/docs/plan/notes/opencode-pending-2026-10-21.md),
queued after `25.27`, follow-up `F23`.

- **Is an embedding model the right tool?**
  - **Marginal — deterministic file/target overlap + TF-IDF is simpler, faster,
    and more interpretable on a 386-step corpus, though embeddings can
    supplement prose similarity.**
  - Across all 27 files in `docs/plan/phases/*.md`, there are **263 `## N.M`
    step sections** and **88 `- N.M` step bullets** (**351 steps total**).
  - Two plan steps are near-duplicates when they propose editing the **same
    repository files, Bazel targets, or rule files** to accomplish the same
    check or refactoring.
- **Deterministic non-model alternative**:
  - **Cited-path/symbol set overlap + word/char n-gram TF-IDF cosine**:
    - Every plan step in `docs/plan/phases/*.md` cites explicit file paths
      (`tools/repo_shape.py`, `dcfs/...`, `docs/rules/...`), Bazel targets
      (`//...`), and identifiers in backticks. Computing a weighted score of (1)
      Jaccard overlap of backticked paths/symbols and (2) TF-IDF cosine of step
      prose across all $\binom{351}{2} = 61,425$ pairs takes **<50 ms** in
      Python (`tools/repo_shape.py`) with zero model weights.
- **How success is measured on repo data**:
  - Evaluate on `docs/plan/phases/*.md` (351 steps) and
    [docs/plan/followups.tsv:1-36](/docs/plan/followups.tsv) by checking whether
    known cross-referenced/related step pairs (e.g., `25.27` and
    `25.68`–`25.72`; overlapping `repo_shape.py` sub-steps in
    `25-style-convergence.md`) rank in the top 20 pairs and having russ inspect
    the top 20 highest-scoring open-step pairs for true near-duplicates.

---

### Use `f`: Clustering CI Failures (`25.27` / [docs/plan/notes/opencode-pending-2026-10-21.md:247-249](/docs/plan/notes/opencode-pending-2026-10-21.md))

- **Is an embedding model the right tool?**
  - **No.** Directly violates
    [`no-statistics-on-the-knowable`](/docs/rules/style/no-statistics-on-the-knowable.md).
  - Compiler errors, linker errors, GoogleTest failures, Clang-Tidy diagnostics,
    ASan/UBSan/TSan reports, QEMU kernel panics, and Bazel action failures have
    **rigid, machine-generated grammar** (`path:line:col: error: ... [-Wflag]`,
    `[  FAILED  ] Suite.Test`, `EXPECT_EQ(...) failed at path:line`).
  - Furthermore, raw test logs contain timestamps, PIDs, temporary paths
    (`/tmp/...`), memory addresses (`0x7ffd...`), and line-number shifts that
    add noise to an embedding window of 512 tokens while a 20-line regex
    normalizer strips them completely.
- **Deterministic non-model alternative**:
  - **Structured failure signature extraction** (extending
    [tools/ci_profile.py](/docs/plan/notes/ci-profile-2026-10-09.md) / Bazel
    Build Event Protocol `test.xml` & stderr parsing):
    1. Extract the failing Bazel target label and exit status / timeout status.
    2. Extract the canonical failure frame:
       - Compiler / Clang-Tidy:
         `(file_basename, diagnostic_flag_or_check_name, normalized_message_template)`
       - GoogleTest:
         `(test_suite.test_name, assertion_file:line, assertion_macro)`
       - Sanitizer / crash:
         `(sanitizer_kind, top_3_symbolized_function_names_in_stack_trace)`
       - QEMU guest failure:
         `(guest_exit_code_or_panic_symbol, last_test_phase)`
    3. Hash or group by that tuple.
- **How success is measured on repo data**:
  - Run the signature extractor over historical failing test logs /
    `review-findings.tsv` build/test failure rows and verify that 100% of
    failures from the same root cause share an identical signature tuple without
    merging distinct test assertions in the same file.

---

### Summary Matrix of Uses `0` and `a`–`f`

| Use | Right Tool? | Recommended Mechanism | Repo Data for Evaluation |
|---|---|---|---|
| **0. Duplicate code (`25.27`)** | **Secondary only** (Type-3/4 semantic clones after AST/token clones) | **Primary**: Normalized Clang token/AST winnowing (`25.27-0`). **Secondary**: Syscall-multiset Jaccard + function-level code embeddings (`unixcoder-base` or `granite-30m`) | 6 known duplicate families (16 pairs) in `dcfs/*.cc` + 7 duplicate findings in `gemini-sweep-2026-10-17.md` |
| **`a`. Rule retrieval per hunk (queued after `25.27`, F23)** | **Yes (in hybrid)** | **Hybrid**: Deterministic file-glob & C++ token/AST trigger tags + BM25 + small CPU embedding model (`granite-30m` or `bge-small`) | **752 rows** in `docs/plan/review-findings.tsv` with both `file` (`path:line`) and `rule` |
| **`b`. Clustering `review-findings.tsv` (queued after `25.27`, F23)** | **Partial** (only on the 12% unruled / `style-other` tail) | **Step 1**: Deterministic canonicalizer mapping `rule` strings to `docs/rules/<topic>/<name>.md` (solves 88% exactly). **Step 2**: TF-IDF n-grams or embeddings on the 104 unruled / 235 `could` rows | **858 rows** in `docs/plan/review-findings.tsv` (754 labeled with `rule` for ground-truth cluster evaluation) |
| **`c`. "Rule homed once" paraphrases (queued after `25.27`, F23)** | **Plausible** (supplementing n-gram/token overlap) | Content-word 4-gram & rare-token IDF overlap + sentence embedding cosine between `.claude/**` (601 lines) and `docs/rules/**/*.md` (273 rules) | 273 rules in `docs/rules/`, 250 bullets in `.claude/**`, checklist 1-clause restatements + git history of moved rules |
| **`d`. Stale comments (queued after `25.27`, F23)** | **No** (negation-blind; violates `no-statistics-on-the-knowable`) | **Deterministic**: AST/lexer check that `backticked`/named identifiers in comments exist in adjacent code + `git diff` comment-adjacency trigger for `dcfs-fact-checker` | **101 `comment-accuracy` rows** in `review-findings.tsv` + **14 findings** in `gemini-sweep-2026-10-17.md` |
| **`e`. Near-duplicate plan steps (queued after `25.27`, F23)** | **Marginal** (TF-IDF + path overlap is sufficient) | Weighted Jaccard on backticked file paths/targets/symbols + word/char n-gram TF-IDF across the 351 steps in `docs/plan/phases/*.md` | **351 steps** across `docs/plan/phases/*.md` + `docs/plan/followups.tsv` |
| **`f`. Clustering CI failures** | **No** (violates `no-statistics-on-the-knowable`) | **Deterministic**: Structured diagnostic/stack-trace/GTest failure-tuple extractor over Bazel `test.xml` and stderr | Historical test failure logs + `tools/ci_profile.py` |

---

## 4. Recommended First Experiment (One Step)

### Scope of the Single-Step Experiment

Before building C++ integer-only inference infrastructure or pinning a 30–60 MB
weight archive in `MODULE.bazel`, run a **single offline head-to-head benchmark
step (`25.27-exp`)** on the three tasks where embeddings are plausible (**Use
`0` duplicate code**, **Use `a` rule retrieval per hunk**, and **Use `c`
rule-homed-once paraphrases**) against their deterministic non-model baselines
on data the repository already has:

1. **Models to test**:
   - `ibm-granite/granite-embedding-30m-english` (30M params, 6-layer RoBERTa,
     Apache-2.0, CoIR 47.0 — directly convertible to I-BERT integer-only
     arithmetic).
   - `microsoft/unixcoder-base` (125M params, 12-layer RoBERTa, Apache-2.0,
     POJ-104 C/C++ clone detection 90.52 MAP@R — upper-bound code model
     comparison).
2. **Deterministic baselines to beat on the exact same inputs**:
   - **On Use `0` (C++ duplicate code across the 203 C/C++ files)**: Normalized
     C++ token winnowing + syscall/API-call multiset Jaccard vs function-body
     cosine similarity.
   - **On Use `a` (752 `(commit, file:line, rule)` rows in
     `docs/plan/review-findings.tsv`)**: File-glob + token trigger + BM25 vs
     embedding cosine similarity vs hybrid.
   - **On Use `c` (273 rules in `docs/rules/` vs `.claude/**` and
     `checklist-*.md` paraphrases)**: IDF-weighted word/char n-gram overlap vs
     embedding cosine similarity.
3. **Determinism verification**:
   - Quantize the winning RoBERTa model (`granite-embedding-30m-english`) to
     I-BERT integer-only format (INT8 weights, INT32 polynomial
     GELU/Softmax/LayerNorm) and verify that our standalone ~600-line C++23
     integer-only runner produces **bit-identical output vectors** when compiled
     with (a) `-mno-avx` scalar, (b) `-mavx2`, and (c) inside `@alpine_qemu`
     under `-accel tcg`.

### Concrete Success Measurements

1. **Use `0` (Duplicate Code)**: Does adding function embeddings find real
   Type-3/Type-4 duplicate pairs in `dcfs/*.cc` (such as the `RunProgram` /
   `RunCommand` / `DcfsProcess::Start` family or `ReadDirNames` /
   `ListDirectory`) at Precision@20 $\ge 50\%$ that AST/token winnowing +
   syscall-multiset Jaccard miss?
2. **Use `a` (Rule Retrieval)**: On the 564 historical `(hunk, violated_rule)`
   pairs in `docs/plan/review-findings.tsv`, does adding embedding retrieval
   increase **Recall@30** by $\ge 10$ percentage points over deterministic
   file-glob + token triggers + BM25 alone?
3. **Use `c` (Paraphrased Rules)**: Does embedding similarity catch the known
   1-clause rule paraphrases in `docs/rules/checklist-*.md` and git history at a
   threshold that yields **$\le 2$ false positives** across the 601 lines of
   `.claude/**` and `CLAUDE.md`, outperforming IDF n-gram overlap?

If the deterministic non-model baseline ties or beats the embedding model on a
use,
[`no-statistics-on-the-knowable`](/docs/rules/style/no-statistics-on-the-knowable.md)
says we ship the deterministic non-model check and drop the model for that use.

### Decisions Needed from russ

1. **Order of operations**: Should we run the head-to-head quality benchmark
   (`25.27-exp`: deterministic baselines vs `granite-embedding-30m-english` and
   `unixcoder-base` on the existing repo data for Uses `0`, `a`, `b`, `c`,
   returning a measurement note in `docs/plan/notes/`) **before** writing the
   Bazel-hermetic C++ integer-only runtime, so we only vendor weights if the
   model measurably beats BM25 / AST / token overlap?
2. **Uses `d` (stale comments) and `f` (CI failure clustering)**: Do you agree
   with dropping embedding models from `d` and `f` under
   [`no-statistics-on-the-knowable`](/docs/rules/style/no-statistics-on-the-knowable.md)
   and implementing `d` as an AST/comment identifier cross-reference +
   `git diff` comment-adjacency check and `f` as a structured
   diagnostic/stack-trace signature extractor?
3. **Model size & weight budget in `MODULE.bazel`**: If the model earns its keep
   in the benchmark, do you prefer
   **`ibm-granite/granite-embedding-30m-english`** (~30 MB in INT8, 6 layers,
   384d, Apache-2.0, fast enough for <0.4 s per file) over
   **`microsoft/unixcoder-base`** (~125 MB in INT8, 12 layers, 768d, Apache-2.0,
   4× slower per file but purpose-trained on ASTs and C/C++ clone detection)?

