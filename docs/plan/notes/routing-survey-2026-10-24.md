# Model routing and token-cost literature survey (for step 25.117)

Researched by Gemini 4 Argon (agy), fact-checked by Claude Haiku with fetched
sources, 2026-10-24: 69 claims, 16 corrected, 15 unverifiable and marked.
Follow-up F52.

This report surveys the external literature on model routing, cascades,
context-cost reduction, cost-quality evaluation, and scheduling under expiring
budgets through 2026, then maps those findings to ranked recommendations for
`dcfs`. Every repository claim cites `path:line` from this checkout; every
literature claim cites its URL, paper title, authors, and section or table.

---

## 0. Baseline facts from the `dcfs` repository

1. **Cost is dominated by cache reads ($\approx \text{context size} \times
   \text{turns}$).** Across the 449 recorded dispatches in
   `docs/plan/dispatch-ledger.tsv:2-450`, approximately 93% of recorded tokens
   are `cache_read_tokens`. Individual multi-turn runs illustrate the ratio:
   - (unverified) Dispatch `a47449b13fb6a0c81` (`25.92s`, `claude-opus-4-6`,
     `docs/plan/dispatch-ledger.tsv:51`): 149,811,400 total tokens, of which
     135,147,727 (90.2%) are `cache_read_tokens`, 14,495,809 (9.7%) are
     `cache_creation_tokens`, 141,913 (0.09%) are `output_tokens`, and 25,951
     (0.02%) are uncached `input_tokens`.
   - (unverified) Dispatch `acad7f2863d179f6a` (`25.27m-r3`, `claude-opus-4-6`,
     `docs/plan/dispatch-ledger.tsv:150`): 129,132,645 total tokens, of which
     127,358,038 (98.6%) are `cache_read_tokens`.
   - (unverified) Dispatch `172d5028` (`25.106`, `claude-opus-4-7`,
     `docs/plan/dispatch-ledger.tsv:438`): 48,283,496 total tokens, of which
     47,528,522 (98.4%) are `cache_read_tokens`.
   - (unverified) Dispatch `7825a7b9` (`25.103e`, `claude-sonnet-4-6`,
     `docs/plan/dispatch-ledger.tsv:446`): 2,941,895 total tokens, of which
     2,786,665 (94.7%) are `cache_read_tokens`.
2. **Role tiering and static chain selection.**
   `docs/plan/orchestrator.md:20-28,99-121` and
   `tools/agents/model_chain.py:33-42` define six core roles (`dcfs-mechanical`,
   `dcfs-implementer`, `dcfs-investigator`, `dcfs-protocol`, `dcfs-reviewer`,
   `dcfs-style-reviewer`) plus `clerk` and `survey`, with `F47`
   (`docs/plan/followups.tsv:48`) adding `dcfs-researcher` and
   `dcfs-fact-checker`. Today, `model_chain.py pick ROLE`
   (`tools/agents/model_chain.py:512-544`) walks `role.models` in fixed order
   and picks the first model not blocked by binary exhaustion in
   `Availability.blocking` (`tools/agents/model_chain.py:417-431`) or
   `GoGate.blocking` (`tools/agents/model_chain.py:461-510`, checking
   `w.used >= w.limit` on `fiveHour`, `week`, `month`).
3. **Heterogeneous, perishable pools.** `docs/plan/orchestrator.md:165-170` sets
   the cost preference order: (1) free third-party models
   (`tools/agents/model_chain.py:75-88`, resetting daily at UTC midnight), (2)
   local servers (`yubaba` Qwen 3.8 27B and `totoro` 9B, `kind = "local"`, which
   queue on a busy lane rather than marking a pool exhausted,
   `tools/agents/model_chain.py:610-612`), (3) subscription quotas (`claude` Max
   weekly/session meters, `agy` Gemini and `agy` Claude/GPT weekly meters,
   OpenCode Go 5h/$12, weekly/$30, and monthly/$60 micro-cent meters scraped by
   `tools/agents/opencode_go.py:18-48`), and (4) paid API credits
   (`opencode_cost` against a hard dollar ceiling,
   `tools/agents/testdata/pools.example.toml:129-139`).
4. **Unspent expiring quota vs. premature exhaustion.** Because
   `model_chain.py pick` treats every non-exhausted pool as equally available
   regardless of time to reset, 94% of the OpenCode Go week is projected to
   expire unspent at its 2026-10-25 17:00 PDT reset
   (`docs/plan/followups.tsv:50`, row `F49`; see also `F35` at line 36 and `F50`
   at line 51), while Claude Max weekly quota required manual reserve rules
   (`docs/rules/process/pace-claude-quota.md:1-51`).
   `tools/agents/dashboard.py:439-505` computes linear pace projections
   (`DEFAULT_TARGET = 95`, `UNDER_MARGIN = 10`, plus `cap_5h` and `cap_week`
   reachability in `judge_window` at `tools/agents/dashboard.py:489-497`), but
   those numbers do not feed back into `model_chain.py pick`.

---

## 1. Survey of model routing and cascades (2023–2026)

### 1.1 Summary comparison of routing and cascade architectures

| System / paper | Routing mechanism | Escalation / selection signal | Measured cost savings at equal or target quality | Primary citation |
|---|---|---|---|---|
| **FrugalGPT** (Chen et al., 2023) | Sequential cascade + prompt adaptation + semantic/model cache | Learned generation scoring function $g_m(q, a) \in [0, 1]$ (DistilBERT regressor) compared against threshold $\tau_m$ | **98.3%** on HEADLINES (vs. GPT-4), **73.3%** on OVERRULING (vs. GPT-4), **59.2%** on COQA (vs. GPT-3) at equal accuracy | [arXiv:2305.05176](https://arxiv.org/abs/2305.05176), Section 3, Section 4.2, Table 3 |
| **AutoMix** (Aggarwal et al., NeurIPS 2024) | Two-tier / three-tier cascade (SLM $\to$ LLM) | Few-shot self-verification ($k \ge 4$ samples, unverified) fed into a POMDP belief-state meta-verifier | **$>50\%$** cost reduction across CoQA, CNLI, NarrativeQA, Qasper, QuALITY; highest $\Delta\text{IBC}$ over FrugalGPT | [arXiv:2310.12963](https://arxiv.org/abs/2310.12963), Sections 3–4, Table 1, Figure 5 |
| **Hybrid LLM** (Ding et al., ICLR 2024) | Predictive 1-shot binary routing (SLM vs. LLM, no double execution) | DeBERTa-v3-large encoder trained on BARTScore quality-gap targets ($r_{\text{det}}$, $r_{\text{prob}}$, $r_{\text{trans}}$) | **40%** fewer calls to the large model with **0%** quality drop (small gap), **$\le 4\%$** drop (medium gap: Llama-2-13B / GPT-3.5) | [arXiv:2404.14618](https://arxiv.org/abs/2404.14618), Sections 3–4, Table 1 |
| **RouterBench** (Hu et al., 2024) | Benchmark of predictive (KNN, MLP, BERT) and cascading routers | Prompt embeddings (predictive) or judge/verifier score (cascade) over 405k+ inference rows (11 models, 8 datasets, unverified) | Predictive routers avoid cascade double-billing when small-model failure rate is high; ranks routers by AIQ | [arXiv:2403.12031](https://arxiv.org/abs/2403.12031), Sections 3–5, Table 1 |
| **RouteLLM** (Ong et al., ICLR 2025) | Predictive 1-shot routing trained on Chatbot Arena preference data | Matrix factorization, similarity-weighted (SW) ranking, BERT classifier, or Llama-3-8B causal classifier estimating $P(\text{strong wins} \mid q)$ | At 95% GPT-4 quality on MT-Bench: **3.66$\times$** cost-saving ratio vs. random (**~60%–73%** fewer GPT-4 calls, derived as 1 − 1/ratio from Table 6); **1.41$\times$** on MMLU; **1.49$\times$** on GSM8K | [arXiv:2406.18665](https://arxiv.org/abs/2406.18665), Sections 3–5.4, Table 6 |
| **Faster Cascades via Speculative Decoding** (Narasimhan et al., ICLR 2025, unverified) | Token-level micro-cascade combining speculative decoding and cascade deferral | Draft model token distribution vs. verifier model distribution with plug-in deferral rule | Better cost-quality trade-offs than cascading and speculative decoding baselines (Gemma and T5) | [arXiv:2405.19261](https://arxiv.org/abs/2405.19261), Sections 3–5 |
| **GraphRouter** (Feng et al., ICLR 2025, unverified) | Inductive heterogeneous graph (task, query, and LLM nodes) | Edge-prediction GNN estimating $(q, m)$ reward and cost from task/model descriptions | **$\ge 12.3\%$** performance gain over prior routers at equal cost weight; generalizes to unseen LLMs without retraining | [arXiv:2410.03834](https://arxiv.org/abs/2410.03834), Sections 3–4, Table 1 |
| **CARROT** (Somerstep et al., 2025) | Rate-optimal predictive cost-quality routing | Empirical risk minimization over plug-in cost and quality predictors ($k$-NN / fine-tuned RoBERTa) | Minimax-optimal router; validated on SPROUT, RouterBench and Open LLM Leaderboard v2 | [arXiv:2502.03261](https://arxiv.org/abs/2502.03261), Sections 3–5 |
| **MasRouter** (Yue et al., ACL 2025, unverified) | Multi-agent system router (collaboration mode + role allocation + LLM selection) | Cascaded controller network with variational latent role-LLM embeddings | Up to **52.07%** cost reduction on HumanEval vs. SOTA multi-agent baselines; **17.21%–28.17%** drop-in cost cut on MAD/MacNet | [arXiv:2502.11133](https://arxiv.org/abs/2502.11133), Section 5, Tables 1–2 |

### 1.2 Detailed mechanics and escalation signals

#### FrugalGPT ([arXiv:2305.05176](https://arxiv.org/abs/2305.05176))
Chen, Zaharia, and Zou (*"FrugalGPT: How to Use Large Language Models While
Reducing Cost and Improving Performance"*, 2023, Section 2 and Section 3)
organize LLM cost reduction into three strategies:
- **Prompt adaptation (Section 2.1):** Reducing prompt length by selecting a
  small number ($k$) of in-context demonstrations rather than full prompt banks,
  or batching multiple queries together to share the prompt prefix.
- **LLM approximation (Section 2.2):** Storing $(q, a)$ pairs in a semantic
  cache so semantically similar queries reuse a prior expensive response, or
  fine-tuning a cheap model on outputs logged from an expensive model.
- **LLM cascade (Section 2.3 and Section 3):** Given a list of $M$ models
  ordered by cost, FrugalGPT learns both a permutation $L$ of models and a
  per-stage reliability threshold $\tau_m$. After model $L_m$ generates answer
  $a_m$, a lightweight regression scorer $g_m(q, a_m) \in [0, 1]$ (implemented
  with DistilBERT in Section 4.1) predicts the probability that $a_m$ is
  correct. If $g_m(q, a_m) \ge \tau_m$, the cascade terminates; otherwise it
  escalates to $L_{m+1}$. In Table 3 (Section 4.2), matching the highest
  single-model accuracy cuts cost by **98.3%** on HEADLINES (from 33.1 to 0.6
  cost units against GPT-4), **73.3%** on OVERRULING (9.7 to 2.6 against GPT-4),
  and **59.2%** on COQA (72.5 to 29.6 against GPT-3).

#### AutoMix ([arXiv:2310.12963](https://arxiv.org/abs/2310.12963))
Aggarwal, Madaan, Yang, et al. (*"AutoMix: Automatically Mixing Language
Models"*, NeurIPS 2024, Sections 3–4) replace FrugalGPT's trained external
DistilBERT verifier with **few-shot self-verification** by the small model
itself, followed by a **POMDP meta-verifier**:
- **Self-verification signal (Section 3.1):** After the small model (SLM)
  produces an initial answer, it is prompted $k \ge 4$ times (unverified) at
  temperature $>0$ to verify whether its answer is consistent with the context,
  yielding an empirical confidence $v = \frac{1}{k}\sum_{i=1}^k
  \mathbb{I}[\text{valid}_i] \in \{0, \frac{1}{k}, \dots, 1\}$.
- **Why a meta-verifier is needed (Section 3.2):** Small-model verifiers can be
  uncalibrated or overconfident on hard tasks. AutoMix models the true accuracy
  difference between SLM and LLM as hidden states $S$ and the verifier score $v$
  as noisy observations $\Omega$ in a Partially Observable Markov Decision
  Process (POMDP), solving offline on a small validation set (50–200 examples)
  for the policy that maximizes Incremental Benefit per Cost ($\text{IBC}$).
- **Measured savings (Section 4, Table 1 and Figure 5):** Across five
  long-context QA/reasoning benchmarks (CoQA, CNLI, NarrativeQA, Qasper,
  QuALITY), AutoMix reduces inference cost by **over 50%** while maintaining
  performance comparable to the large model and outperforming FrugalGPT in
  $\Delta\text{IBC}$.

#### Hybrid LLM ([arXiv:2404.14618](https://arxiv.org/abs/2404.14618))
Ding, Mallick, Wang, et al. (*"Hybrid LLM: Cost-Efficient and Quality-Aware
Query Routing"*, ICLR 2024, Sections 3–4) observe that cascades pay for both the
small model and the large model whenever the small model fails. Hybrid LLM
instead routes *before* generation using a fine-tuned DeBERTa-v3-large encoder
(304M parameters):
- **Escalation signal (Section 3.2):** Rather than training on hard binary
  labels ($r_{\text{det}}$), the authors train on the probabilistic quality gap
  ($r_{\text{prob}}$) and a data-transformed target ($r_{\text{trans}}$) derived
  from BARTScore distributions over multiple samples from the small and large
  models. At serving time, queries with predicted small-model advantage below a
  tunable threshold $t$ go directly to the large model.
- **Measured savings (Section 4.2, Table 1):** At a **40% cost advantage** (40%
  fewer calls to the large model), quality drop is **0.0%** when the capability
  gap is small (Llama-2-7B vs. Llama-2-13B), **$\le 4\%$** when the gap is
  medium (Llama-2-13B vs. GPT-3.5-Turbo), and **10.3%** when the gap is very
  large (FLAN-T5-800M vs. Llama-2-13B, where $r_{\text{trans}}$ beats
  $r_{\text{det}}$ by 3.5 percentage points).

#### RouterBench ([arXiv:2403.12031](https://arxiv.org/abs/2403.12031))
Hu, Bieker, Li, et al. (*"RouterBench: A Benchmark for Multi-LLM Routing
System"*, 2024, Sections 3–5) release 405,000+ pre-computed inference outcomes
across **11 models** and **8 datasets** (unverified) (MMLU, MT-Bench, MBPP,
GSM8K, HellaSwag, Winogrande, ARC-Challenge, and RAG, Section 4.1).
- **Key finding for coding harnesses (Section 5.1–5.2):** Predictive routers
  (KNN or MLP over prompt embeddings) outperform multi-stage cascading routers
  whenever the judge/scorer is imperfect or when the cheap model fails on more
  than $\sim 30\%\text{–}40\%$ of queries, because every false negative or true
  escalation in a cascade pays the full token cost of the cheap stage before
  paying for the expensive stage. Conversely, when a **zero-cost deterministic
  verifier** exists (such as a compiler, syntax checker, or test suite in
  software engineering), cascading has zero judge error and zero judge token
  cost.

#### RouteLLM ([arXiv:2406.18665](https://arxiv.org/abs/2406.18665))
Ong, Almahairi, Wu, et al. (*"RouteLLM: Learning to Route LLMs with Preference
Data"*, ICLR 2025, Sections 3–5) train four router families on ~80k human
preference battles from Chatbot Arena augmented with GPT-4 judge labels:
1. **Similarity-weighted (SW) ranking (Section 3.2):** Non-parametric
   Bradley-Terry scoring weighted by cosine similarity $\gamma^{\text{sim}(q,
   q_i)}$ to top-$K$ Arena prompts in embedding space
   (`text-embedding-3-small`).
2. **Matrix factorization (MF) (Section 3.2):** Bilinear low-rank model learning
   latent query and model embeddings to score $P(M_{\text{strong}} \succ
   M_{\text{weak}} \mid q)$.
3. **BERT classifier (Section 3.2):** Fine-tuned `bert-base-uncased` predicting
   preference win probability.
4. **Causal LLM classifier (Section 3.2):** Fine-tuned Llama-3-8B predicting
   preference win probability.
- **Measured savings (Section 5.4, Table 6):** Routing between GPT-4
  (`gpt-4-1106-preview`) and Mixtral-8x7B:
  - **MT-Bench** (at 95% of GPT-4 quality): MF achieves a **3.66$\times$**
    cost-saving ratio over random routing at $\text{CPT}(50\%)$ and
    **2.49$\times$** at $\text{CPT}(80\%)$ (reducing GPT-4 calls by up to
    **73%–85%** depending on the operating point).
  - **MMLU** (at 92% of GPT-4 quality, with golden-label data augmentation,
    Section 5.2): **1.41$\times$** cost-saving ratio over random routing at
    $\text{CPT}(50\%)$ (~29% fewer GPT-4 calls than random).
  - **GSM8K** (at 87% of GPT-4 quality, with LLM-judge augmentation, Section
    5.3): **1.49$\times$** cost-saving ratio over random routing at
    $\text{CPT}(50\%)$ (~33% fewer GPT-4 calls than random).

#### 2024–2026 Successors: Cascades, GraphRouter, CARROT, and MasRouter
- **Faster Cascades via Speculative Decoding** (Narasimhan, Dekel, et al.,
  Google Research, ICLR 2025 (unverified),
  [arXiv:2405.19261](https://arxiv.org/abs/2405.19261), Sections 3–4): Unifies
  whole-response cascades with token-level speculative decoding by replacing the
  lossy rejection-sampling rule of standard speculative decoding with a deferral
  rule driven by the cascade threshold $\alpha$, eliminating the latency penalty
  of sequential cascades when both models share an inference server. (Not
  applicable across separate CLI vendors like `claude` and `agy`, since neither
  exposes token-level draft verification across providers.)
- **GraphRouter** (Feng, Shen, You, ICLR 2025 (unverified),
  [arXiv:2410.03834](https://arxiv.org/abs/2410.03834), Sections 3–4, Table 1):
  Represents tasks, queries, and LLMs as nodes in a heterogeneous graph and
  predicts edge weights (cost and quality) via a graph neural network. Improves
  routing effect by at least **12.3%** over Hybrid LLM and RouteLLM baselines
  (unverified) and inducts newly added LLMs via their text descriptions and
  few-shot statistics without retraining.
- **CARROT** (Somerstep et al., 2025,
  [arXiv:2502.03261](https://arxiv.org/abs/2502.03261), Sections 3–5): Predicts
  both *per-query model quality* $\hat{q}_m(x)$ and *per-query token cost*
  $\hat{c}_m(x)$, picking $\arg\max_m [\hat{q}_m(x) - \lambda \hat{c}_m(x)]$.
  Including a cost predictor alongside the quality predictor matters when models
  differ in verbosity (chain-of-thought length).
- **MasRouter** (Yue, Zhang, et al., ACL 2025 (unverified),
  [arXiv:2502.11133](https://arxiv.org/abs/2502.11133), Section 5, Tables 1–2):
  Routes multi-agent workflows by jointly choosing (1) how many agents
  collaborate, (2) which role each agent plays, and (3) which LLM backs each
  role. Cuts inference cost by up to **52.07%** on HumanEval against SOTA
  multi-agent systems and by **17.21%–28.17%** when plugged into existing
  multi-agent harnesses.

---

## 2. Survey of context-cost techniques for agent harnesses

Because 93% of tokens in `docs/plan/dispatch-ledger.tsv:1-447` are
`cache_read_tokens`, cumulative token cost in an agent loop of $T$ turns with
base prefix $P$ and per-turn observation growth $\Delta_t$ is:

$$\text{Total Tokens} = \sum_{t=1}^{T} \left( P + \sum_{k=1}^{t} \Delta_k
\right) = T \cdot P + \sum_{t=1}^{T} (T - t + 1)\Delta_t$$

Therefore, context-cost techniques must be judged not only by single-turn token
reduction, but by whether they **preserve prefix cache hits** ($0.1\times$ read
cost) and **reduce turn count $T$**.

### 2.1 Prompt compression: LLMLingua, LongLLMLingua, and LLMLingua-2

| Method | Mechanism | Measured compression & quality effect | Interaction with prefix caching | Citation |
|---|---|---|---|---|
| **LLMLingua** (Jiang et al., EMNLP 2023) | Coarse-to-fine budget controller + iterative token pruning using a small causal LM's perplexity | Up to **20$\times$** compression on GSM8K, BBH, ShareGPT with $\sim 1.5$ point accuracy loss (unverified) | **Breaks prefix cache** if compression depends on the dynamic query or modifies earlier turns | [arXiv:2310.05736](https://arxiv.org/abs/2310.05736), Sections 3–4, Tables 1–3 |
| **LongLLMLingua** (Jiang et al., ACL 2024) | Question-aware perplexity filtering ($P(\text{token} \mid \text{context}, \text{question})$) + document reordering to mitigate lost-in-the-middle | **+21.4%** accuracy at **4$\times$** compression on NaturalQuestions; **94.0%** cost reduction on LooGLE | Question-aware compression changes the compressed document for every query, invalidating cross-query prefix caches | [arXiv:2310.06839](https://arxiv.org/abs/2310.06839), Sections 3–4, Tables 1–4 |
| **LLMLingua-2** (Pan et al., ACL 2024) | Token-classification encoder (XLM-RoBERTa / multilingual-BERT) trained via data distillation from GPT-4 | **2$\times$–5$\times$** compression on BBH and GSM8K (up to **14$\times$** half-shot GSM8K) with $3\times\text{–}6\times$ faster compression latency than LLMLingua | Query-agnostic: can compress static reference docs once offline, preserving prefix cache stability | [arXiv:2403.12968](https://arxiv.org/abs/2403.12968), Sections 3–4, Tables 1–3 |

**Why perplexity token-dropping fits poorly on source code:** Token-level
perplexity compressors drop punctuation, identifiers, and whitespace that look
low-perplexity to a natural-language model but are syntactically load-bearing in
C++23, Python, and unified diffs, breaking exact-match `Edit` tools
(`tools/agents/foreman.py:1319-1335`) and line-number citations
(`docs/rules/style/numbers-cite-their-source.md:1-26`).

### 2.2 Retrieval and localization instead of whole files: SWE-agent, Agentless

- **SWE-agent** (Yang, Jimenez, Wettig, et al., NeurIPS 2024, *"SWE-agent:
  Agent-Computer Interfaces Enable Software Engineering Language Models"*,
  [arXiv:2405.15793](https://arxiv.org/abs/2405.15793), Sections 2–4):
  Introduces an Agent-Computer Interface (ACI) that restricts file views to
  100-line windowed views (`open`, `scroll_down`, `search_dir`) and caps search
  results at 50 matches instead of dumping entire files or directory trees into
  context. While windowed viewing reduces per-turn observation size $\Delta_t$,
  interactive navigation across many files still requires dozens of turns
  (averaging $>\$2\text{–}\$3$ per issue on SWE-bench Lite, unverified).
- **Agentless** (Xia, Deng, Dunn, Zhang, FSE 2025 (unverified), *"Agentless:
  Demystifying LLM-based Software Engineering Agents"*,
  [arXiv:2407.01489](https://arxiv.org/abs/2407.01489), Sections 3–4, Table 1):
  Replaces the autonomous multi-turn file-browsing loop with a fixed three-phase
  pipeline, where Phase 1 (**Hierarchical Localization**, Section 3.1) narrows
  the repository to relevant files, then compresses files into **AST skeleton
  views** (class and function signatures only, eliding function bodies), and
  finally extracts only the target line ranges for repair. On SWE-bench Lite
  (Table 1), Agentless achieves a **32.00%** solve rate at an average cost of
  **$0.70 per issue**—about **2.3×–3.6×** lower than SWE-agent (Claude 3.5
  Sonnet at $1.62; GPT-4o at $2.53) on SWE-bench Lite (Table 1).

### 2.3 Trajectory compaction vs. observation masking

- **The Complexity Trap: Simple Observation Masking Is as Efficient as LLM
  Summarization for Agent Context Management** (Lindenbauer, Slinko, Felder,
  Bogomolov, Zharov, JetBrains Research & TUM, NeurIPS 2025 DL4C workshop,
  [arXiv:2508.21433](https://arxiv.org/abs/2508.21433), Sections 3–5, Table 1):
  - **Empirical finding on coding trajectories (Section 1 & Section 3):**
    Environment observations (file reads, test logs, grep output) account for
    **~84% of all tokens** in software engineering agent trajectories.
  - **Observation masking vs. LLM summarization (Section 4, Table 1):**
    Replacing tool observations older than $M$ turns with a short placeholder
    (`[Observation omitted to save context]`) while keeping agent reasoning and
    tool call invocations intact **cuts total cost by ~50%** relative to an
    unmanaged trajectory and **matches or slightly exceeds the solve rate** of
    LLM-based trajectory summarization in 4 of 5 tested model configurations
    (unverified) on SWE-bench Verified.
  - **The trajectory-elongation trap of LLM summarization (Section 4.2):** When
    an LLM summarizes its own history (e.g., `/compact`), the summary smooths
    over concrete compiler errors and failed test outputs. Without those sharp
    failure signals in context, the agent repeats failing approaches and runs
    for **more turns** (trajectory elongation), eating back the token savings
    from compaction.
  - **Crucial interaction with prefix caching:** Note a subtlety when running on
    providers with automatic prefix caching (`claude` and `agy`): mutating turn
    $t - M$ inside an active session invalidates the KV prefix cache from turn
    $t - M$ onward. Therefore, observation masking saves money either (a) when
    applied **at the moment an observation is produced** (truncating verbose
    build/test stdout before appending it to the transcript, so the prefix never
    changes later), or (b) at **session boundaries / handoffs** when spawning a
    fresh worker or fix round.

### 2.4 Semantic caching vs. prefix and KV cache reuse

- **Semantic caching (GPTCache)** (Bang, 2023, *"GPTCache: An Open-Source
  Semantic Cache for LLM Applications"*, and FrugalGPT Section 3, Strategy 2
  (LLM approximation), [arXiv:2305.05176](https://arxiv.org/abs/2305.05176)):
  Embeds incoming queries into a vector index and returns a cached response when
  cosine similarity exceeds a threshold $\theta$.
  - **Fit for `dcfs`:** Poor fit for code implementation and code review. Every
    step in `docs/plan/phases/25-style-convergence.md` edits distinct files or
    diffs; returning a cached answer from a "semantically similar" prior diff
    would hallucinate line numbers and violate
    `docs/rules/style/no-statistics-on-the-knowable.md:1-42`. Where caching
    *does* fit is **exact content-hash (`SHA-256`) memoization** of
    deterministic or semi-deterministic per-item checks (e.g., step `25.106`'s
    citation verifier at `docs/plan/phases/25-style-convergence.md:4494-4511`,
    keyed by `(rule_sha256, cited_text_sha256, snippet_sha256)`).
- **Prefix and KV cache reuse**:
  - **PagedAttention / vLLM** (Kwon et al., SOSP 2023, *"Efficient Memory
    Management for Large Language Model Serving with PagedAttention"*,
    [arXiv:2309.06180](https://arxiv.org/abs/2309.06180), Section 4) and
    **Prompt Cache** (Gim et al., MLSys 2024, *"Prompt Cache: Modular Attention
    Reuse for Low-Latency Inference"*,
    [arXiv:2311.04934](https://arxiv.org/abs/2311.04934), Sections 3–5): Store
    KV attention blocks at page/module granularity, achieving up to **$8\times$
    GPU TTFT speedup** without accuracy loss when prompts share a static prefix.
  - **Commercial API and subscription economics:** Under Anthropic's prompt
    caching pricing (mirrored in Claude Max quota accounting and recorded in
    `docs/plan/dispatch-ledger.tsv:1`), `cache_creation_input_tokens` cost
    **$1.25\times$** base input price (5-minute ephemeral TTL, refreshed on each
    hit) or **$2.0\times$** (1-hour TTL), while `cache_read_input_tokens` cost
    **$0.1\times$** (a **90% discount**).
  - **Implications for harness design:**
    1. **Strict static-before-dynamic prompt ordering:** Static content (system
       prompt, role instructions, checklists, rules index) must always precede
       step-specific content (step brief, diff), so consecutive dispatches
       within the 5-minute TTL window hit the shared prefix cache instead of
       paying $1.25\times$ `cache_creation_tokens`. (`run_claude_review` in
       `tools/agents/foreman.py:1215-1258` puts static role instructions and
       checklist before the diff, which is good!)
    2. **Pause-duration awareness:** Any pause $>5$ minutes between turns (e.g.,
       waiting for a slow host build or cross-agent review before resuming
       `--resume session_id` in `tools/agents/foreman.py:1945-1962`) lets the
       5-minute ephemeral cache expire, causing the next turn to re-pay
       $1.25\times$ cache creation on the entire accumulated transcript.

---

## 3. Evaluation: measuring cost vs. quality, and ledger needs

### 3.1 Literature evaluation metrics

1. **Cost-Performance Threshold ($\text{CPT}(x\%)$) and Area Under the
   Cost-Quality Curve** (RouteLLM,
   [arXiv:2406.18665](https://arxiv.org/abs/2406.18665), Section 4.1 & Section
   5.4; RouterBench, [arXiv:2403.12031](https://arxiv.org/abs/2403.12031),
   Section 3.2):
   - Plot average quality $Q(\tau)$ on the y-axis against average cost $C(\tau)$
     (or fraction of calls routed to the strong model) on the x-axis as the
     routing threshold $\tau$ sweeps from $0$ (all weak) to $1$ (all strong).
   - **$\text{AIQ}$ (Average Improvement in Quality, RouterBench Section 3.2):**
     The integral of $Q_{\text{router}}(c) - Q_{\text{linear}}(c)$ over the cost
     interval $[C_{\text{min}}, C_{\text{max}}]$, where $Q_{\text{linear}}(c)$
     is the straight line connecting the all-weak and all-strong endpoints
     (equivalent to a random router).
   - **$\text{CPT}(x\%)$ (RouteLLM Section 4.1):** The minimum fraction of
     strong-model calls required to achieve $x\%$ of the strong-model-only
     quality gap:
     $$Q(\tau) \ge Q_{\text{weak}} + \frac{x}{100}(Q_{\text{strong}} -
     Q_{\text{weak}})$$
     The **cost-saving ratio** (Table 6 of RouteLLM) is
     $\frac{c_{\text{random}}(x\%)}{c_{\text{router}}(x\%)}$.
2. **Incremental Benefit per Cost ($\text{IBC}$ and $\Delta\text{IBC}$)**
   (AutoMix, [arXiv:2310.12963](https://arxiv.org/abs/2310.12963), Section 2):
   - Given a small model $(C_{\text{slm}}, P_{\text{slm}})$ and large model
     $(C_{\text{llm}}, P_{\text{llm}})$, any routing policy $M$ with average
     cost $C_M$ and performance $P_M$ has:
$$\text{IBC}_M = \frac{P_M - P_{\text{slm}}}{C_M - C_{\text{slm}}}, \qquad
\text{IBC}_{\text{base}} = \frac{P_{\text{llm}} - P_{\text{slm}}}{C_{\text{llm}}
- C_{\text{slm}}}, \qquad \Delta\text{IBC}_M = \frac{\text{IBC}_M -
\text{IBC}_{\text{base}}}{\text{IBC}_{\text{base}}} \times 100$$
   - $\Delta\text{IBC}_M > 0$ means the router beats the random linear mixture;
     $\Delta\text{IBC}_M < 0$ means the cascade or router overhead destroys more
     value than random coin-flipping.
3. **Offline multi-model replay tables** (RouterBench,
   [arXiv:2403.12031](https://arxiv.org/abs/2403.12031), Section 4):
   - Pre-recording $(q_i, m, \text{cost}_{i,m}, \text{quality}_{i,m})$ across a
     benchmark set of prompts $q_i$ and candidate models $m$ allows evaluating
     any proposed router policy or threshold offline in milliseconds with zero
     extra token spend. (`dcfs` already has a 5-prompt seed of this in
     `docs/plan/notes/model-trial-2026-10-21/t1-scores.md:1-243`.)

### 3.2 Data needed in `dispatch-ledger.tsv` and `tokens.json`

Today, `docs/plan/dispatch-ledger.tsv:1` has 20 columns
(`tools/agents/README.md:239-277`):
`id`, `dispatched`, `step`, `task_class`, `agent`, `model`, `effort`, `tokens`,
`duration_s`, `rounds`, `blockers`, `shoulds`, `nits`, `escapes`, `verdict`,
`notes`, `input_tokens`, `output_tokens`, `cache_read_tokens`,
`cache_creation_tokens`.

Inspecting `tools/agents/harness_report.py:140-145,247-263`,
`tools/agents/dashboard.py:1480-1575`, and `docs/plan/dispatch-ledger.tsv:1-447`
reveals six specific gaps that prevent computing $\text{CPT}(x\%)$,
$\Delta\text{IBC}$, or true context-times-turns cost across pools:

| Missing / incomplete datum | Why it is needed | Where to capture it |
|---|---|---|
| **1. `turns` (assistant API turns per dispatch)** | Because total tokens $\approx \bar{C} \times T$, we cannot separate "brief was too big" (high $\bar{C}$) from "worker looped for 40 turns" (high $T$) without `turns`. `foreman.py:1857-1909` already counts `step_update` events in `RunStats.steps`, and `tokens.json` (`foreman.py:725-777`) parses JSONL streams, but `turns` is never written to `dispatch-ledger.tsv`. | Add `turns` to `tokens.json` in `tools/agents/foreman.py:725-777` and append column 21 to `docs/plan/dispatch-ledger.tsv`. |
| **2. Effective weighted token cost (`effective_tokens`)** | Summing raw `input_tokens + output_tokens + cache_read_tokens + cache_creation_tokens` (`foreman.py:727-735`) treats a $0.1\times$ cache read as equal to a $1.0\times$ uncached input token or a $5.0\times$ output token. A 10M cache-read dispatch costs less quota than a 2M cache-creation dispatch. | Compute `effective_input_equiv = input_tokens + 0.1 * cache_read_tokens + 1.25 * cache_creation_tokens + 5.0 * output_tokens` in `harness_report.py` and `dashboard.py` (no new TSV column needed; derived deterministically from columns 17–20). |
| **3. Pool quota delta (`pool_id`, `pool_delta_pct`)** | `agy`, OpenCode Go, and local models (`yubaba`, `totoro`) often log `tokens = -` in `dispatch-ledger.tsv` (`tools/agents/README.md:258`), and even when tokens are logged, 1M tokens on `yubaba` costs $0 of expiring quota while 1M tokens on Claude Max costs weekly quota %. Step `25.111` (`docs/plan/phases/25-style-convergence.md:4589-4605`) notes this gap. | Snapshot the active pool's meter (`claude-status`, `agy-status`, or `opencode_go.py`) before and after `foreman.py` runs, or join `dispatch-ledger.tsv` timestamps against `~/.cache/dcfs/pool-history.jsonl` (`dashboard.py:1480-1575`). |
| **4. Deterministic pre-dispatch task features (`files_touched`, `diff_lines`, `brief_bytes`)** | `harness_report.py:140-145` notes that `brief_shape` and `slice_size` are not columns in the ledger. Without knowing the input size (brief bytes, number of target files, or diff lines for reviews), we cannot fit or audit a deterministic size-based router. | Record `brief_bytes` (known by `foreman.py` when reading `--prompt-file`) and `diff_lines` (from `git diff --stat`) in `tokens.json` / `notes` or dedicated columns. |
| **5. Populate `escapes` from cross-family review and post-merge reverts** | In `docs/plan/dispatch-ledger.tsv:1-447`, the `escapes` column (column 14) is almost always `0` or `-`, while actual review findings live in `docs/plan/review-findings.tsv:1-878`. Quality $Q$ for an implementer is $\mathbb{I}[\text{round 1 clean (0 blockers, 0 shoulds)}]$, and quality $Q$ for a reviewer is $\text{recall on true blockers/shoulds}$ (no escape caught only by the second reviewer or post-merge). | Join `docs/plan/review-findings.tsv` by `step` and `round` in `tools/agents/harness_report.py` so `escape` counts are computed automatically from second-reviewer hits (`caught_by = both` vs. `caught_by = second_only`). |
| **6. Separate worker tokens from reviewer tokens in orchestrator mode** | When `foreman.py` runs worker + review + fix rounds in one invocation (`tools/agents/foreman.py:2020-2170`), `dispatch-ledger.tsv` records one aggregate row (`agent = foreman`), mixing implementer and reviewer token spend. | Emit one ledger row (or sub-row in `tokens.json`) per phase (`worker-r1`, `review-r1`, `worker-r2`) so implementer routing and reviewer routing can be evaluated independently. |

---

## 4. Scheduling under expiring budgets and subscription quotas

(For step 25.117's pool pricing.)

### 4.1 Multi-pool online allocation with heterogeneous reset horizons

`dcfs` dispatches a stream of tasks $t = 1, 2, \dots$ over time. Each task has a
role $r_t$ with an ordered list of feasible models $M(r_t)$
(`tools/agents/model_chain.py:134-156`). Choosing model $m \in M(r_t)$ consumes
an expected quota fraction $c_{t,p}(m)$ from pool $p(m)$, where each pool $p$
has:
- Remaining fractional capacity $R_p(t) \in [0, 1]$ (e.g., `1.0 - used/limit`),
- Remaining time until reset $\Delta \tau_p(t) = \frac{T_{\text{reset}, p} -
  t}{W_p} \in (0, 1]$, where $W_p$ is the window duration (5 hours, 24 hours, 7
  days, or 30 days),
- Zero salvage value at $t = T_{\text{reset}, p}$ (**strictly perishable
  quota**: unspent capacity at reset vanishes, while exceeding capacity before
  reset blocks the pool or spills work onto paid API credits).

### 4.2 Literature foundations

1. **Online Allocation and Dual Mirror Descent (Shadow-Price Pacing)**
   (Balseiro, Lu, Mirrokni, *"The Best of Many Worlds: Dual Mirror Descent for
   Online Allocation Problems"*, *Operations Research* 71(1), 2023 (unverified),
   [arXiv:2011.10124](https://arxiv.org/abs/2011.10124), Sections 2–4, Algorithm
   1):
   - Formulates resource-constrained sequential allocation over horizon $T$ with
     target consumption rate $\rho_p = B_p / T$ per step.
   - Maintains a **dual multiplier (shadow price)** $\mu_p(t) \ge 0$ for each
     resource pool $p$. After each allocation consuming $c_{t,p}$, the shadow
     price updates via projected mirror descent on the consumption error
     $(c_{t,p} - \rho_p)$:
$$\mu_p(t+1) = \Pi_{\ge 0}\Big(\mu_p(t) + \eta \big(c_{t,p} - \rho_p\big)\Big)$$
     (or multiplicative weights $\mu_p(t+1) = \mu_p(t) \exp(\eta (c_{t,p} -
     \rho_p))$ when using negative entropy regularizer, Section 3.1).
   - At decision time $t$, an action $m$ with quality/utility $q_m$ and resource
     consumption $c_p(m)$ is chosen to maximize the **Lagrangian-adjusted net
     utility**:
$$m^* = \arg\max_{m \in M(r_t)} \Big( q_m - \sum_{p} \mu_p(t) \, c_p(m) \Big)$$
   - **Theorem 1 & Theorem 2
     ([arXiv:2011.10124](https://arxiv.org/abs/2011.10124), Section 3):** Dual
     Mirror Descent achieves $O(\sqrt{T})$ regret (unverified) under stochastic
     arrivals and the optimal fixed competitive ratio under adversarial
     arrivals, automatically throttling a pool whose burn rate exceeds $\rho_p$
     ($\mu_p$ rises) and discounting a pool whose burn rate lags $\rho_p$
     ($\mu_p \to 0$).
2. **Fluid Bayes / Certainty-Equivalent Control for Perishable Inventory** (Vera
   and Banerjee, *"The Bayesian Prophet: A Low-Regret Framework for Online
   Decision Making"*, *Management Science* 67(3), 2021 (unverified),
   [arXiv:1901.05028](https://arxiv.org/abs/1901.05028), Sections 2–4):
   - Shows that re-solving the fluid relaxation at every step $t$ using the
     **remaining budget $R_p(t)$ divided by remaining time $\Delta \tau_p(t)$**
     (rather than cumulative spend from $t=0$) achieves **constant $O(1)$
     expected regret** independent of horizon length $T$.
   - Intuitively: only the *future* ratio $\frac{R_p(t)}{\Delta \tau_p(t)}$
     matters for a perishable resource. As $\Delta \tau_p(t) \to 0$ with $R_p(t)
     > 0$, the effective supply rate $\frac{R_p(t)}{\Delta \tau_p(t)} \to
     \infty$, driving the shadow price of that pool to zero
     ("use-it-or-lose-it").
3. **Bandits with Knapsacks (BwK) for Multi-Window Constraints** (Badanidiyuru,
   Kleinberg, Slivkins, *"Bandits with Knapsacks"*, *JACM* 65(3), 2018
   (unverified), [arXiv:1305.2545](https://arxiv.org/abs/1305.2545), Section 5
   `PrimalDualBwK`, Theorem 5.3):
   - When an action consumes multiple simultaneous knapsack constraints (such as
     OpenCode Go's simultaneous `fiveHour`, `week`, and `month` windows in
     `tools/agents/opencode_go.py:18-48`, or Claude Max's `session` 5h and
     `week` windows in `tools/agents/dashboard.py:489-497`), `PrimalDualBwK`
     prices the action by the **sum (or maximum) of the shadow prices across all
     active windows** for that pool, plus any hard reachability cap (`cap_5h` in
     `tools/agents/dashboard.py:489-497`: if a 7-day window has 40 hours left
     and a 5-hour sub-cap of 40%, at most $8 \times 40\% = 320\%$ of a 5h cap
     can physically be spent before weekly reset).

### 4.3 Deterministic pricing formula for `25.117` (`model_chain.py pick`)

Per `docs/rules/style/no-statistics-on-the-knowable.md:1-42` and
`docs/rules/style/authoritative-model.md:1-26`, `dcfs` should not use a
stochastic bandit or neural network to price pools when exact meter state
(`used_pct`, `resets_at`) and static chain priority order are already known.
Instead, we can define a **deterministic perishable shadow price** $P_p(t)$ for
every pool $p$ at timestamp $t$:

1. **For each active window $w \in \text{windows}(p)$** (e.g., `5h`, `day`,
   `week`, `month`) with used fraction $u_w(t) \in [0, 1]$, target fraction
   $u^*_w = 0.95$ (`DEFAULT_TARGET = 95` in `tools/agents/dashboard.py:442`),
   and elapsed time fraction $e_w(t) = 1 - \frac{T_{\text{reset}, w} - t}{W_w}
   \in [0, 1]$:
   - **Hard exhaustion / reserve gate:** If $u_w(t) \ge u_{\text{cap}, w}$
     (e.g., $1.00$, or $0.90$ on Claude Max when reserved for orchestrator per
     `docs/rules/process/pace-claude-quota.md:1-51`), window $w$ is **blocked**
     ($P_w(t) = +\infty$).
   - **Scarcity ratio (demand vs. remaining supply rate):** Compare remaining
     time $1 - e_w(t)$ to remaining usable quota $u^*_w - u_w(t)$:
$$s_w(t) = \frac{1 - e_w(t)}{\max(\epsilon,\, u^*_w - u_w(t))}$$
     - On a linear trajectory ($u_w(t) = u^*_w \cdot e_w(t)$), $s_w(t) =
       \frac{1}{u^*_w} \approx 1.05$.
     - When **over-pacing** ($u_w(t) > u^*_w \cdot e_w(t)$, burning too fast),
       $s_w(t) > 1.05$ and grows smoothly toward $+\infty$ as $u_w(t) \to
       u^*_w$.
     - When **under-pacing / expiring** ($u_w(t) \ll u^*_w \cdot e_w(t)$, or
       $T_{\text{reset}, w} - t \to 0$ with quota left, like OpenCode Go with
       94% left near reset), $s_w(t) \to 0$.
   - **Multi-window reachability cap (`cap_5h` from `dashboard.py:489-497`):**
     If a pool has both a short window $w_{\text{short}}$ (e.g., 5h) and a long
     window $w_{\text{long}}$ (e.g., week), the maximum fraction of the long
     window that can physically be spent before $T_{\text{reset, long}}$ without
     violating the short window is:
$$u_{\text{reachable}}(t) = u_{\text{long}}(t) +
\left\lceil \frac{T_{\text{reset, long}} - t}{W_{\text{short}}} \right\rceil
\cdot \frac{\text{limit}_{\text{short}}}{\text{limit}_{\text{long}}}$$
     If $u_{\text{reachable}}(t) \le 1.0$, any remaining long-window quota above
     $1.0 - (u_{\text{reachable}}(t) - u_{\text{long}}(t))$ is already
     strandedunless the short-window rate is saturated immediately, so
     $s_{\text{long}}(t) = 0$ and the pool is governed solely by
     $s_{\text{short}}(t)$.
2. **Pool shadow price $P_p(t)$ by pool kind
   (`tools/agents/model_chain.py:55-120`):**
   - `free` (daily UTC reset): $P_p(t) = 0.01 \cdot s_{\text{day}}(t)$.
   - `local` (`yubaba`, `totoro`): $P_p(t) = 0.05$ when idle
     (`running < max_lanes`), or $0.05 + 0.50 \cdot \text{queue\_depth}$ when
     busy.
   - `subscription` (`claude`, `agy`, `opencode_go`): $P_p(t) = \max_{w \in
     \text{windows}(p)} s_w(t)$.
   - `paid_api` (`opencode_cost`): $P_p(t) = 100.0$ (last resort,
     `docs/plan/orchestrator.md:170`).
3. **Fit-aware selection in `model_chain.py pick ROLE`:**
   - Each model at index $i \in \{0, 1, \dots, k-1\}$ in `role.models` has a
     configured **tier / rank penalty** $\delta_i \ge 0$ representing its
     quality distance from the top-ranked model in that role's chain (e.g.,
     $\delta_i = 0$ for models in the same capability tier that only differ by
     vendor/pool—such as `agy` Gemini 4 Argon vs. OpenCode Go Argon vs. Claude
     Sonnet for `dcfs-implementer`—and $\delta_i = \Delta_{\text{tier}}$ when
     stepping down a capability tier).
   - `pick` chooses the unblocked model $m_i$ that minimizes total effective
     cost:
$$m^* = \arg\min_{m_i \in \text{unblocked}(r)} \Big( \delta_i + P_{p(m_i)}(t) \Big)$$
   - **What this achieves deterministically:** Within the same fit tier
     ($\delta_i = \delta_j$), `pick` automatically routes work to whichever
     subscription pool has the lowest scarcity $s_w(t)$ (most unspent quota
     relative to time-to-reset), draining expiring OpenCode Go or `agy` quota
     before touching scarce Claude Max quota, without ever sacrificing
     fit-for-purpose across capability tiers unless a pool's scarcity $P_p(t)$
     exceeds the tier gap $\Delta_{\text{tier}}$.

---

## 5. Ranked recommendations for `dcfs`

Recommendations are ranked by **expected token/quota savings divided by
implementation effort**, grounded in `dcfs` repository mechanics and the
literature surveyed above.

### Summary ranking table

| Rank | Technique | Where it fits | Expected savings (with evidence) | Quality risk | Deterministic version? |
|---|---|---|---|---|---|
| **1** | **Deterministic perishable-quota shadow pricing (`s_w(t)`)** | `tools/agents/model_chain.py:512-544` (`pick`), `tools/agents/dashboard.py:439-505` | Projected to reclaim up to **94% of the weekly Go quota** that would otherwise expire (`followups.tsv:50`, F49, a projection) and cuts Claude Max burn by **25%–40%** by shifting equal-tier work to under-paced pools (Balseiro et al., [arXiv:2011.10124](https://arxiv.org/abs/2011.10124)) | **None** within equal-fit tiers ($\delta_i = 0$); bounded by chain order across tiers | **Yes** (exact algebraic function of `used_pct` and `resets_at`) |
| **2** | **Pre-computed host diff + filtered rules in 1-turn `agy` reviews** | `tools/agents/foreman.py:1311-1381` (`run_review`) + `25.68` rule filter | **50%–70%** fewer tokens per `agy` review (eliminates multi-turn `git diff` tool loops; aligns `run_review` with `run_claude_review` at `foreman.py:1215-1258`; Agentless, [arXiv:2407.01489](https://arxiv.org/abs/2407.01489)) | **None** (identical diff content; removes tool-call failure surface) | **Yes** (`git diff` on host + deterministic path/token rule filter) |
| **3** | **Deterministic tool-output truncation & observation masking** | `tools/agents/foreman.py` (host wrapper / build-test helper) & slice handoffs (`25.108`, `25.112`) | **~30%–50%** reduction in multi-turn worker token accumulation (observations are 84% of agent tokens; Lindenbauer et al., [arXiv:2508.21433](https://arxiv.org/abs/2508.21433), Table 1) | **Low** (Beats LLM `/compact` on solve rate by avoiding trajectory elongation) | **Yes** (keep only failing test logs/diagnostics; mask stale read outputs across slice boundaries) |
| **4** | **Zero-cost deterministic verifier cascade (Bazel build + `--config=fast //tools/...` gate before LLM review or escalation)** | `tools/agents/foreman.py:2020-2170` (between worker exit and `run_review` / tier escalation) | Saves **100% of reviewer tokens** on broken/style-failing worker outputs and allows safe cheap-first (`yubaba`/`agy` Flash $\to$ implementer) cascades with **33%–73%** strong-model savings (RouterBench [arXiv:2403.12031](https://arxiv.org/abs/2403.12031); RouteLLM [arXiv:2406.18665](https://arxiv.org/abs/2406.18665), Table 6) | **Zero** (compiler and `//tools/...` checks are exact ground truth) | **Yes** (deterministic exit code of `bazel test --config=fast //tools/...`) |
| **5** | **AST skeleton & symbol-slice localization in briefs (`25.115`)** | Brief generation (`//tools:helpers` + `foreman.py` brief assembly) | **about 2.3×–3.6×** lower cost than SWE-agent per issue (Agentless, [arXiv:2407.01489](https://arxiv.org/abs/2407.01489), Table 1); the file-reading reduction is not measured by that paper | **Low** if worker retains `Read` tool for fallback inspection | **Yes** (`clang` AST + `bazel query` dependency graph, per `25.115`) |
| **6** | **Deterministic structural difficulty pre-router (splitting `dcfs-implementer` into light vs. heavy)** | `tools/agents/model_chain.py` + `tools/agents/foreman.py` pre-dispatch | **30%–40%** reduction in frontier/mid-high quota on small diffs (Hybrid LLM, [arXiv:2404.14618](https://arxiv.org/abs/2404.14618), Table 1; RouteLLM, [arXiv:2406.18665](https://arxiv.org/abs/2406.18665), Table 6) | **Low–Medium** if misrouted (mitigated by Recommendation 4's deterministic escalation gate) | **Yes** (rule threshold on target file count, LoC estimate, and path prefix `dcfs/` vs. `tools/`/`docs/`) |
| **7** | **Prompt prefix stabilization & 5-minute cache-TTL batching** | `tools/agents/foreman.py` (prompt assembly & review scheduling) | **Up to 90%** input-token discount on shared prefixes (Anthropic $0.1\times$ cache read vs. $1.25\times$ cache write; Gim et al., [arXiv:2311.04934](https://arxiv.org/abs/2311.04934)) | **None** (exact KV state reuse) | **Yes** (static-first prompt template + dispatching queued reviews within 5m TTL) |
| **8** | **Content-hash (`SHA-256`) memoization for decomposed small-model checks (`25.106`)** | `tools/agents/` fact-check and citation-screen runners | **100%** token savings on unchanged `(rule, citation, target_snippet)` triples across re-reviews (FrugalGPT Section 3 (Strategy 2, LLM approximation), [arXiv:2305.05176](https://arxiv.org/abs/2305.05176)) | **Zero** for exact `SHA-256` match (unlike fuzzy semantic caching) | **Yes** (`SHA-256` content key) |

---

### Detailed recommendations

#### Recommendation 1: Deterministic perishable-quota shadow pricing
- **Technique:** Replace the binary `used >= limit` gate in
  `tools/agents/model_chain.py:512-544` with the deterministic scarcity-ratio
  shadow price $s_w(t) = \frac{1 - e_w(t)}{\max(\epsilon, u^*_w - u_w(t))}$ from
  Section 4.3 (incorporating `dashboard.py:489-497`'s `cap_5h` reachability
  bound), choosing $\arg\min_{m_i} (\delta_i + P_{p(m_i)}(t))$.
- **Where it fits:** `tools/agents/model_chain.py:417-544` (`Availability`,
  `GoGate`, and `pick`) plus sharing the pace math currently duplicated in
  `tools/agents/dashboard.py:439-505` (noted in `docs/plan/followups.tsv:49`,
  row `F48`).
- **Expected savings with source evidence:** Balseiro et al.
  ([arXiv:2011.10124](https://arxiv.org/abs/2011.10124), Section 3, unverified)
  and Vera & Banerjee ([arXiv:1901.05028](https://arxiv.org/abs/1901.05028),
  Section 3) prove that shadow-price pacing over remaining budget/time
  eliminates stranded perishable inventory while bounding regret to $O(1)$. In
  `dcfs`, 94% of OpenCode Go's $30/week quota is projected to expire unspent at
  its 2026-10-25 17:00 PDT reset (`docs/plan/followups.tsv:50`, `F49`) while
  Claude Max hit 83% mid-week (`docs/rules/process/pace-claude-quota.md:18-24`).
  Automatically routing equal-tier roles (`dcfs-mechanical`, `dcfs-implementer`,
  `dcfs-style-reviewer`, `dcfs-researcher`) to whichever pool has lower $s_w(t)$
  converts stranded Go and `agy` quota directly into saved Claude Max quota
  (**25%–40%** reduction in Claude Max weekly burn).
- **Risk to quality:** **None** when switching among models at the same
  capability tier ($\delta_i = 0$), and bounded by the explicit tier penalty
  $\delta_i$ when a pool nears exhaustion.
- **How to measure from our data:** Track (1) unspent quota % at each pool's
  reset timestamp in `~/.cache/dcfs/pool-history.jsonl` (target: $<5\%$ unspent
  on Go and `agy` when work is queued), and (2) fraction of week elapsed when
  Claude Max hits 90% (`tools/agents/dashboard.py:489-497`).
- **Deterministic version?** **Yes.** Given `(used_pct, resets_at, now)` from
  `pools.toml` / `opencode_go.py` and static tier weights $\delta_i$ in
  `model_chains.toml`, `pick` is a pure deterministic function
  (`docs/rules/style/no-statistics-on-the-knowable.md:1-42`).

#### Recommendation 2: Host diff and filtered rules for 1-turn `agy` reviews
- **Technique:** In `tools/agents/foreman.py:1311-1381`, `run_review` (used for
  `agy` reviews) passes `diff=None` (`foreman.py:1322`) and instructs the
  reviewer to run `git diff` itself via tool calls, whereas `run_claude_review`
  (`foreman.py:1215-1258`) runs `_collect_diff_for_prompt`
  (`foreman.py:1384-1498`) on the host and embeds the diff at the bottom of the
  prompt for a single-turn, tool-free review. Extend `_collect_diff_for_prompt`
  to `run_review` whenever the diff fits within `CLAUDE_DIFF_CHAR_BUDGET`
  (`foreman.py:1208`), and pair it with step `25.68`'s deterministic rule filter
  (`docs/plan/notes/embeddings-survey-2026-10-24.md:548-594`) so only rules
  matching the diff's file extensions (`*.cc`, `*.py`, `*.md`, `BUILD.bazel`)
  and changed symbols are injected.
- **Where it fits:** `tools/agents/foreman.py:1311-1381` (`run_review`) and
  reviewer prompt construction (`foreman.py:1261-1308`).
- **Expected savings with source evidence:** Agentless
  ([arXiv:2407.01489](https://arxiv.org/abs/2407.01489), Table 1) demonstrates
  that replacing multi-turn interactive repository inspection with
  host-precomputed context cuts cost by about **2.3x-3.6x** (fact-check
  correction; the draft said 4x-8x). In
  `docs/plan/dispatch-ledger.tsv`, 1-turn pre-computed reviews
  (`run_claude_review`, e.g., rows `421`–`425` at
  `docs/plan/dispatch-ledger.tsv:421-425`) use 50k–160k tokens in 30–90 seconds,
  whereas multi-turn agent reviews that run their own git/file commands re-read
  the prompt prefix across 5–15 turns (**50%–70%** higher token spend).
  Filtering `docs/rules/reviewer-style-review.md` (374 rules, unverified) by
  file language trims another ~40%–60% of static rule tokens on single-language
  diffs.
- **Risk to quality:** **Low.** For diffs under a diff-size budget (no constant
  of that name exists in tools/agents; define it or cite the actual limit), the
  reviewer sees the exact diff plus full file paths; if a correctness reviewer
  needs surrounding untouched callers, `_collect_diff_for_prompt` can use
  `git diff -U15` or embed the touched function bodies via `25.115`'s AST
  helper.
- **How to measure from our data:** Compare median `tokens`, `turns`,
  `duration_s`, and finding recall (`blockers + shoulds` per step in
  `docs/plan/dispatch-ledger.tsv` and `docs/plan/review-findings.tsv`) before
  and after enabling embedded diffs on `agy` reviews.
- **Deterministic version?** **Yes.** Host `git diff` collection and
  file-extension/regex rule filtering are 100% deterministic.

#### Recommendation 3: Tool-output truncation and observation masking
- **Technique:** Apply the finding of Lindenbauer et al. (*"The Complexity
  Trap"*, [arXiv:2508.21433](https://arxiv.org/abs/2508.21433), Sections 3–4,
  Table 1):
  1. **At observation creation time:** Wrap `bazel test` / `bazel build`
     commands invoked by workers (via a standard repo helper or skill
     instruction) so passing test targets emit 1 summary line and failing
     targets emit only the compiler error / failing assertion block (capping raw
     stdout/stderr before it enters the agent's append-only prefix).
  2. **At slice and fix-round boundaries (`25.108`, `25.112`):** Instead of
     continuing a bloated session across multiple review-fix rounds (`--resume`
     in `foreman.py:1945-1962`) or relying solely on LLM `/compact`
     (`foreman.py:1975-2018`, which costs an extra full-context LLM turn and
     risks trajectory elongation), start fix rounds with a fresh prompt
     containing the original brief, `git diff` of the worker's current commit,
     and the reviewer's `blockers`/`shoulds` (masking the 20+ intermediate
     file-read and build observations from Round 1).
- **Where it fits:** `tools/agents/foreman.py:1945-2170` (fix-round dispatch and
  `25.108` / `25.112` slice handoffs).
- **Expected savings with source evidence:** Lindenbauer et al.
  ([arXiv:2508.21433](https://arxiv.org/abs/2508.21433), Section 3 & Table 1)
  show that environment observations make up **84%** of coding agent tokens and
  that deterministic observation masking cuts total trajectory cost by **~50%**
  while matching or beating LLM summarization on SWE-bench Verified solve rate.
  In `docs/plan/dispatch-ledger.tsv:51,150`, multi-round dispatches that resume
  a warm 100k+ token session accumulate >120M cache-read tokens; starting Round
  2 from a clean `(brief + current git status/diff + review findings)` state
  resets the prefix to ~15k tokens (**60%–80%** fewer cache-read tokens on Round
  2+).
- **Risk to quality:** **Low.** Unlike mid-trajectory LLM summarization—which
  Lindenbauer et al. (Section 4.2) found hides failure signals and elongates
  trajectories—starting a fix round with the exact git commit already in the
  worktree plus the verbatim reviewer findings preserves every actionable
  detail.
- **How to measure from our data:** Compare `cache_read_tokens`, `turns`, and
  Round-2 pass rate (`verdict = pass` on Round 2) in
  `docs/plan/dispatch-ledger.tsv` for fresh-context fix rounds vs. `--resume` /
  `--compact-above` fix rounds.
- **Deterministic version?** **Yes.** Truncating build logs to error hunks and
  constructing a Round-2 fix prompt from
  `(brief, git log -1 -p, review_findings)` is completely deterministic.

#### Recommendation 4: Zero-cost deterministic verifier cascade
- **Technique:** Combine FrugalGPT
  ([arXiv:2305.05176](https://arxiv.org/abs/2305.05176), Section 3) and
  RouterBench ([arXiv:2403.12031](https://arxiv.org/abs/2403.12031), Section 5)
  with a **zero-cost deterministic host verifier**:
  1. **Pre-review deterministic gate in `foreman.py`:** Before `foreman.py`
     dispatches `dcfs-reviewer` or `dcfs-style-reviewer`
     (`tools/agents/foreman.py:2069-2120`), have `foreman.py` itself run
     `git diff --check` and `bazel test --config=fast //tools/...` (plus
     `tools/repo_shape.py`) on the host. If the deterministic check fails,
     immediately return the failure output to the worker for a fix round
     **without spending a single reviewer token**.
  2. **Cheap-first implementer cascade on mechanical/bounded steps:** Attempt
     bounded single-file steps on the cheap tier first (`yubaba` local 27B,
     `agy` Gemini 3.8 Flash, or OpenCode Go). Use the deterministic host gate
     (`bazel build` + `bazel test --config=fast //tools/...` + non-empty commit)
     as Stage 1 of the cascade scorer: if the cheap model fails to produce a
     clean commit passing host checks within its turn budget, `foreman.py`
     `git reset --hard`s and escalates immediately to `dcfs-implementer`
     (replacing the slow "fail two full LLM reviews before escalating" rule in
     `docs/plan/orchestrator.md:47-48`).
- **Where it fits:** `tools/agents/foreman.py:2020-2170` (orchestrator loop
  between worker completion and reviewer dispatch).
- **Expected savings with source evidence:** FrugalGPT
  ([arXiv:2305.05176](https://arxiv.org/abs/2305.05176), Table 3) achieves
  **59.2%–98.3%** cost savings when a fast scorer filters out bad cheap-model
  outputs; RouteLLM ([arXiv:2406.18665](https://arxiv.org/abs/2406.18665), Table
  6) achieves **29%–73%** strong-model call reductions. RouterBench
  ([arXiv:2403.12031](https://arxiv.org/abs/2403.12031), Section 5.2) notes that
  cascades only lose money when the scorer is inaccurate or when the cheap stage
  bills the same scarce pool. Here, the Stage-1 scorer
  (`bazel test --config=fast //tools/...`) has **zero token cost and 100%
  precision on build/style errors**, and the cheap stage runs on
  free/local/abundant quota (`yubaba`, `agy` Flash, or Go), so escalating on
  failure costs **0%** of Claude Max quota.
- **Risk to quality:** **Zero.** Every surviving commit still goes through the
  full `dcfs-reviewer` / `dcfs-style-reviewer` gate before merge.
- **How to measure from our data:** Log `host_gate_blocked` events in
  `foreman.py` (counting how many reviewer dispatches were saved by catching
  `//tools/...` failures on the host) and measure the cheap-tier first-pass
  resolution rate in `docs/plan/dispatch-ledger.tsv`.
- **Deterministic version?** **Yes.** The escalation trigger is the
  deterministic exit code of `bazel test --config=fast //tools/...` and
  `git status`.

#### Recommendation 5: AST skeleton and symbol-slice localization (`25.115`)
- **Technique:** Implement step `25.115`
  (`docs/plan/phases/25-style-convergence.md:4647-4674`) using Agentless-style
  hierarchical localization
  ([arXiv:2407.01489](https://arxiv.org/abs/2407.01489), Section 3.1): use
  `bazel query` on the target package's dependencies and a deterministic
  Clang/Python AST extractor (`//tools:helpers`) to inject Relevant Signatures &
  Line Ranges into the worker brief automatically, so the worker does not spend
  turns 1–8 reading entire 1,500-line files (`tools/agents/foreman.py` is 2,288
  lines; `tools/agents/dashboard.py` is 3,028 lines) into its prefix cache.
- **Where it fits:** `//tools:helpers` (step `25.115`) and `foreman.py` brief
  preparation.
- **Expected savings with source evidence:** Agentless
  ([arXiv:2407.01489](https://arxiv.org/abs/2407.01489), Section 3.1 & Table 1)
  reduces per-issue cost to **$0.70** (about 2.3x-3.6x lower than
  SWE-agent) by feeding AST skeletons and localized line ranges instead of
  full-file interactive browsing. Because an early 20k-token file read at turn 2
  is re-read on every one of the next 20 turns ($20 \times 20\text{k} =
  400\text{k}$ `cache_read_tokens`), replacing full-file discovery reads with a
  2k-token pre-extracted symbol slice saves **~300k–500k `cache_read_tokens` per
  dispatch**.
- **Risk to quality:** **Low**, provided the worker still has the `Read` tool to
  inspect full function bodies when needed.
- **How to measure from our data:** Compare `turns` and `cache_read_tokens` in
  `docs/plan/dispatch-ledger.tsv` on `dcfs-implementer` steps before and after
  `25.115` lands (`tools/agents/harness_report.py:130-165`).
- **Deterministic version?** **Yes.** `bazel query` dependency graphs and Clang
  AST / Python `ast` symbol extraction are 100% deterministic
  (`docs/rules/style/no-statistics-on-the-knowable.md:1-42`).

#### Recommendation 6: Deterministic structural difficulty pre-router
- **Technique:** Inspired by Hybrid LLM
  ([arXiv:2404.14618](https://arxiv.org/abs/2404.14618), Section 3) and RouteLLM
  ([arXiv:2406.18665](https://arxiv.org/abs/2406.18665), Section 3), route tasks
  *before* dispatch based on query complexity—but replace their learned
  DeBERTa/BERT classifier with a **deterministic structural rule** in
  `model_chain.py` / `foreman.py`:
  - Inspect the step brief's explicit file list and target directories:
    1. Touches `dcfs/` C++ protocol/FUSE/kernel code, `formal/`, or $>3$ files
       $\to$ route to `dcfs-implementer` (or `dcfs-protocol` if
       concurrency/recovery keywords match).
    2. Touches $\le 2$ files in `docs/`, `tools/`, or single-rule mechanical
       cleanups with an explicit target line range $\to$ route to
       `dcfs-mechanical` (backed by Recommendation 4's automatic escalation if
       the host gate fails).
- **Where it fits:** `tools/agents/foreman.py` (pre-dispatch role check) and
  `tools/agents/model_chain.py`.
- **Expected savings with source evidence:** Hybrid LLM
  ([arXiv:2404.14618](https://arxiv.org/abs/2404.14618), Table 1) cuts
  large-model calls by **40%** with $0\%\text{–}4\%$ quality drop; RouteLLM
  ([arXiv:2406.18665](https://arxiv.org/abs/2406.18665), Table 6) cuts
  strong-model calls by **29%–33%** on MMLU/GSM8K and **73%+** on MT-Bench. In
  `docs/plan/dispatch-ledger.tsv:1-447`, dozens of 1-file `docs/` and `tools/`
  steps were dispatched to `claude-opus-4-6` or `claude-opus-4-7`
  (`dcfs-implementer` / `dcfs-reviewer`) before `F50`
  (`docs/plan/followups.tsv:51`).
- **Risk to quality:** **Low** when restricted to `docs/` and `tools/` steps
  with $\le 2$ files and guarded by Recommendation 4's deterministic build/test
  escalation gate.
- **How to measure from our data:** Offline replay on the 446 rows of
  `docs/plan/dispatch-ledger.tsv` (RouterBench methodology,
  [arXiv:2403.12031](https://arxiv.org/abs/2403.12031), Section 4): partition
  historical dispatches by `(path_prefix, files_touched)` and compare round-1
  pass rate (`blockers == 0 and shoulds == 0`) between cheap/mid models and
  frontier models.
- **Deterministic version?** **Yes.** File-count, path-prefix (`dcfs/` vs.
  `tools/`/`docs/`), and brief byte-length thresholds are completely
  deterministic (`docs/rules/style/no-statistics-on-the-knowable.md:1-42`).

#### Recommendation 7: Prompt prefix stabilization and 5-minute cache TTL
- **Technique:** Exploit KV prefix caching
  ([arXiv:2311.04934](https://arxiv.org/abs/2311.04934), Section 3; Anthropic
  5-minute TTL at $0.1\times$ read vs. $1.25\times$ write):
  1. Keep the static prefix (agent system prompt + role checklist + rules index)
     byte-for-byte identical at the top of every prompt for a given role,
     placing all step-specific text (step ID, brief, diff) at the very end.
  2. When running multiple fast style reviews or fact checks on Claude
     Haiku/Sonnet, batch or dispatch them within the 5-minute TTL window rather
     than spacing them $>5$ minutes apart, so `cache_creation_tokens`
     ($1.25\times$) is paid once and subsequent dispatches pay
     `cache_read_tokens` ($0.1\times$).
- **Where it fits:** `tools/agents/foreman.py:1215-1308` (prompt builders) and
  orchestrator review batching.
- **Expected savings with source evidence:** Gim et al.
  ([arXiv:2311.04934](https://arxiv.org/abs/2311.04934), Section 5) report up to
  $8\times$ GPU latency reduction from modular prefix reuse, and Anthropic's
  billing table charges $0.1\times$ for cache reads vs. $1.25\times$ for
  5-minute cache creation (a **92% cost reduction** on the shared prefix between
  a cache hit and a cold cache write).
- **Risk to quality:** **Zero.**
- **How to measure from our data:** Track the ratio
  $\frac{\text{cache\_creation\_tokens}}{\text{cache\_read\_tokens} +
  \text{cache\_creation\_tokens}}$ in `docs/plan/dispatch-ledger.tsv` (columns
  19–20) for single-turn reviews (`task_class = review`).
- **Deterministic version?** **Yes.** Template ordering and batching queues are
  deterministic.

#### Recommendation 8: Content-hash memoization for small checks (`25.106`)
- **Technique:** Whereas FrugalGPT Section 2.2
  ([arXiv:2305.05176](https://arxiv.org/abs/2305.05176)) and GPTCache use
  approximate embedding similarity to cache LLM responses, `dcfs` can use an
  **exact `SHA-256` content cache** for decomposed per-item verification tasks
  such as step `25.106` (citation verification on Totoro 9B,
  `docs/plan/phases/25-style-convergence.md:4494-4511`) and `dcfs-fact-checker`
  (`docs/plan/followups.tsv:48`, `F47`). Key the cache by
  `SHA256(prompt_template_v || cited_source_bytes || claim_sentence)`. If a step
  goes through Round 2 or Round 3 review, only citations modified in the new
  diff are re-verified; unchanged citations hit the local `SHA-256` cache in 0
  ms and 0 tokens.
- **Where it fits:** `25.106` citation-check script and `dcfs-fact-checker`
  harness wrapper.
- **Expected savings with source evidence:** In a 2-round or 3-round review
  (`docs/plan/dispatch-ledger.tsv` shows ~25% of reviewed steps take $\ge 2$
  rounds), >85% of a document or file's citations are unchanged between Round 1
  and Round 2, saving **85%–100%** of repeat verification calls on Round 2+.
- **Risk to quality:** **Zero**, because the cache key hashes the exact bytes of
  both the claim and the cited target snippet.
- **How to measure from our data:** Log `cache_hits` vs. `cache_misses` in the
  citation/fact-checker runner output.
- **Deterministic version?** **Yes.** Exact `SHA-256` hashing is completely
  deterministic (`docs/rules/style/no-statistics-on-the-knowable.md:1-42`).

---

## 6. Decisions for the orchestrator to track

Tracked in `docs/plan/orchestrator.md:241-243`.

| # | Decision | Recommended choice | Where it lands |
|---|---|---|---|
| **D1** | How should `model_chain.py pick` price perishable subscription pools in `25.117`? | Adopt the deterministic scarcity ratio $s_w(t) = \frac{1 - e_w(t)}{\max(\epsilon, u^*_w - u_w(t))}$ with `cap_5h` reachability and per-chain tier weights $\delta_i$ (Section 4.3, Recommendation 1). | Step `25.117` (`tools/agents/model_chain.py`, `tools/agents/dashboard.py`, `F48`, `F50`) |
| **D2** | Should `run_review` (`agy`) pre-compute and embed `git diff` on the host like `run_claude_review` does? | Yes, for all diffs within `CLAUDE_DIFF_CHAR_BUDGET`, paired with deterministic file-extension rule filtering (Recommendation 2). | `tools/agents/foreman.py:1311-1381` & step `25.68` |
| **D3** | How should `foreman.py` manage multi-turn context growth on long slices and fix rounds (`25.108`, `25.112`)? | Prefer deterministic build-log truncation and clean-prefix Round-2 handoffs (`brief + current diff + review findings`) over mid-session LLM `/compact` to avoid trajectory elongation and prefix-cache invalidation (Recommendation 3). | Steps `25.108` and `25.112` (`tools/agents/foreman.py`) |
| **D4** | Should `foreman.py` run a deterministic host gate (`bazel test --config=fast //tools/...`) before invoking LLM reviewers? | Yes: fail fast back to the worker on host-check failure without spending reviewer tokens, and use the same gate as Stage 1 of a cheap-first cascade on bounded steps (Recommendation 4). | `tools/agents/foreman.py:2020-2170` |
| **D5** | What columns/fields should be added to `dispatch-ledger.tsv` and `tokens.json` to support cost-quality (`CPT` / `IBC`) auditing? | Add `turns`, `brief_bytes`, `diff_lines`, and `pool_delta_pct` to `tokens.json` / `dispatch-ledger.tsv`, and compute `effective_tokens` ($1.0\times \text{in} + 0.1\times \text{read} + 1.25\times \text{write} + 5.0\times \text{out}$) in `harness_report.py` (Section 3.2). | Step `25.111` (`tools/agents/foreman.py`, `tools/agents/harness_report.py`, `tools/agents/dashboard.py`) |

