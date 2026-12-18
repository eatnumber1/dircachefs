# Testing multi-threaded programs soundly: techniques and what fits dcfs

Researched by: Sonnet 5.5 (2026-12-18)

Fact-checked by: Sonnet 5.5 (dcfs-fact-checker), 2026-12-18; corrections
applied

Status: research note for russ to read. Nothing was built or run: no Bazel,
no code, no change to the repository (read only, at main
`4a48bd0fe`). The note answers russ's question
of 2026-12-18 ("Is there existing techniques ... on how to test
multi-threaded programs in a sound and complete way?"; "Yes please. Feel
free to suggest these approaches") and, in section 5, row F1599 (russ,
2026-12-18: "Let's also add a note to attempt a partial order reduction over
all our tests, to find test duplication"). The fact-check is recorded above.

How each source was checked. "Read" means I fetched the paper's text or
the publisher's abstract page and read the sentence quoted or paraphrased.
"Crossref" means title, authors, venue and year were confirmed against the
DOI's record at api.crossref.org (the publisher pages of ACM refused the
fetch, HTTP 403, so for those papers the content claims are from the
abstract in a second source, or are marked "from memory, not verified").
A claim with neither mark is the note's own reasoning. Tool licences are
from the GitHub API's licence field or the README, as stated.

## 1. Summary

- No technique is sound and complete for a real multi-threaded program in
  general. Each is sound and complete only under qualifiers (section 2):
  a fixed input, a terminating program, every source of nondeterminism
  under the tool's control, a chosen set of scheduling points, a bound, and
  a memory model. Stateless model checking with partial-order reduction
  (VeriSoft, DPOR, optimal DPOR) is the one family that states a theorem:
  all deadlocks and assertion violations are found, if the state space is
  finite and acyclic (VeriSoft's theorem, read).
- Everything else trades the guarantee for reach: preemption bounding
  (complete up to the bound), PCT and POS (a probability, not a proof),
  deterministic simulation (reproducible, not exhaustive), a hypervisor
  schedule controller (SKI, Snowboard, Razzer: finds bugs, no proof),
  linearizability checkers (exact for the history they are given), trace
  validation (exact for the run recorded), proof (exact, at the cost of a
  proof).
- For dcfs the finding that shapes the advice: the daemon is
  single-threaded today (`docs/design.md`, "Today"; `dcfs/session_loop.h`;
  F1596's adoption scan thread shares only its inputs and result, section 7),
  so there is no thread interleaving inside it for a controlled scheduler to
  explore. The schedules dcfs has are the environment's: which request the
  kernel delivers next, when a FUSE_INTERRUPT lands, when a disk request
  completes or a timer fires, where a power cut falls. russ's "exact
  equivalence classes" (the cut classes of the deterministic-sqlite note,
  section 12) are already a partial-order-style quotient of those schedules,
  by the disk image they leave. So the useful work is smaller and more
  specific than "adopt DPOR": see section 6 for the order.
- For F1599 (section 5): there is prior work on trace equivalence
  (Mazurkiewicz, Foata) and on redundant-test detection (Rostra, spectra,
  suite reduction), but I found none that applies partial-order reduction
  across the tests of a regression suite. A cheap first attempt can run on
  traces dcfs already records.

## 2. What "sound" and "complete" mean for a test

Usage differs between papers, so I fix one. Loom's README uses it: a tool is
sound if a pass proves the code correct ("there can be a bug in the checked
code even if Loom says there is no bug (not sound)"), and complete if a
failure is a real bug ("false alarms (not complete)"). Verification papers
often use the reverse words (sound = no false alarms). I use Loom's reading
below, and say "no missed bug" and "no false alarm" where it matters.

A test of a multi-threaded program is a pair: an input and a schedule (the
order in which the threads' steps run). A run with one input and one schedule
shows a verdict for that pair only. To say anything wider, a technique must
fix or cover each of these:

1. Input. Stateless model checkers explore schedules, not inputs. CHESS
   says so: it "shifted the onus of generating deterministic inputs to the
   user" (Musuvathi et al. OSDI 2008, section on input nondeterminism, read).
   So the strongest claim is "for this input, over all schedules".
2. Termination and finiteness. VeriSoft's theorem needs the state space to
   be "finite and acyclic"; with cycles a stateless search "will not
   terminate" (Godefroid, POPL 1997, read). Flanagan and Godefroid assume
   no cycles too, and say acyclic spaces are common because most programs
   terminate (POPL 2005, read).
3. Control of every source of nondeterminism. CHESS "takes complete control
   over the scheduling of threads and asynchronous events"; a run is only
   reproducible if time, randomness and I/O are controlled as well (OSDI 2008,
   read). A program that reads the real clock or the network has schedules the
   tool cannot enumerate.
4. Scheduling points. A tool interleaves at the operations it sees (calls
   to synchronisation primitives, atomic accesses, system calls), and treats
   what lies between as atomic. CHESS preempts at synchronisation calls and at
   volatile accesses that take part in a data race (read). Completeness
   at the chosen points says nothing about interleavings between them; the
   usual argument that synchronisation-only points suffice for race-free
   code is Musuvathi and Qadeer's, from memory, not verified here.
5. A bound. Preemption bounding (CHESS) and delay bounding explore every
   schedule with at most b preemptions or delays: complete up to b, silent
   above it. Musuvathi and Qadeer (PLDI 2007) introduced iterative context
   bounding; Emmi, Qadeer and Rakamaric (POPL 2011) delay bounding (both
   Crossref only; the claim "many bugs need few preemptions" is CHESS's own
   intuition, read).
6. A memory model. Interleaving semantics is sequential consistency. Weak
   memory allows behaviours no interleaving produces, so PCT's guarantee does
   not carry over (the PCTWM abstract says so, read), and Loom admits it
   "does not implement the full C11 memory model" and so is neither sound nor
   complete (README, read).
7. Fairness, for livelock. A spin loop never ends under an unfair
   scheduler; CHESS keeps schedules starvation-free (section 4.3, read).
8. The oracle. A schedule explorer needs a property: a crash, an assertion,
   a deadlock, a data race, or a checker such as linearizability. Exhaustive
   schedules with a weak oracle prove little.

What a randomised scheduler can promise is different in kind: a lower bound
on the chance of hitting a bug of a given depth in one run (PCT, section 3.3).

## 3. The techniques

Each entry: source (checked as marked), guarantee, cost, a tool with its
language and licence.

### 3.1 Stateless model checking and systematic concurrency testing

**VeriSoft.** P. Godefroid, "Model Checking for Programming Languages using
VeriSoft", POPL 1997 (Crossref 10.1145/263699.263717; text read from the
author's PDF, patricegodefroid.github.io/public_psfiles/popl97.pdf). It runs
the real C code of several processes, explores the interleavings without
storing states (a "state-less search"), and prunes with sleep sets.
Guarantee, Theorem 1 as read: if the state space is finite and acyclic, all
deadlocks are visited, and if an assertion can fail in some global state then
a state where it fails is visited. Cost: still exponential; the paper's
dining-philosophers example shows a search of a state space of a few thousand
states not finishing in reasonable time without reduction. Tool: VeriSoft
itself (Bell Labs); I did not check its availability or licence.

**CHESS and preemption bounding.** M. Musuvathi, S. Qadeer, T. Ball, G.
Basler, P. A. Nainar, I. Neamtiu, "Finding and Reproducing Heisenbugs in
Concurrent Programs", OSDI 2008 (read, usenix.org legacy PDF). It controls
the thread scheduler of Windows programs, explores schedules with few
preemptions first, reproduces a failing schedule, and keeps schedules fair.
Guarantee: all schedules up to the preemption bound, for one deterministic
input; not a proof above it. Cost: schedule count grows with the bound as
roughly the product of the step count and the bound, per the paper's
approach (from memory, not verified). Tool: CHESS was a Microsoft Research
tool; I did not check that it is still distributed. Its descendants are
Coyote (below) and the controlled-scheduler studies of Thomson, Donaldson and
Betts, "Concurrency Testing Using Controlled Schedulers: An Empirical Study"
(ACM TOPC 2016, Crossref 10.1145/2858651; findings from memory, not
verified).

### 3.2 Partial-order reduction

Two steps are independent if running them in either order gives the same
state and neither enables or disables the other (Flanagan and Godefroid's
Definition 1, read, in the "valid dependency relation" form). A Mazurkiewicz
trace is the class of runs that differ only by swapping adjacent independent
steps. Partial-order reduction explores one run per class.

**DPOR.** C. Flanagan, P. Godefroid, "Dynamic partial-order reduction for
model checking software", POPL 2005 (Crossref 10.1145/1040305.1040315; text
read from the UC eScholarship copy, escholarship.org/uc/item/47c9f29c). It
runs one interleaving, tracks which steps interacted, and adds backtrack
points only where an alternative order of dependent steps may differ.
Guarantee: finds deadlocks and safety violations (assertion failures), under
the acyclic-state-space assumption (read). Cost: can still explore several
runs of one class.

**Optimal DPOR and source sets.** P. Abdulla, S. Aronis, B. Jonsson, K.
Sagonas, "Optimal dynamic partial order reduction", POPL 2014 (Crossref
10.1145/2535838.2535845; abstract read from user.it.uu.se/~parosha). It is
"the first to be provably optimal in that it always explores the minimal
number of executions", with source sets and wakeup trees. The journal version
is "Source Sets" (JACM 2017, Crossref 10.1145/3073408; title as Crossref
gives it, the subtitle is from memory). Cost: wakeup trees can use memory
exponential in program size (a 2024 paper says so; from a search result, the
paper itself not read). Nguyen et al., "Quasi-Optimal Partial Order
Reduction" (arXiv 1802.03950, abstract read; no peer-reviewed venue named on
the page) show Source-DPOR can run exponentially many redundant schedules on
a program with linearly many traces. Kokologiannakis, Marmanis, Gladstein and
Vafeiadis, "Truly stateless, optimal dynamic partial order reduction" (POPL
2022, PACMPL, Crossref 10.1145/3498711, abstract read via Semantic Scholar)
keep optimality with linear memory, for sequential consistency and for TSO,
PSO and RC11.

**Weak memory.** Nidhugg: Abdulla, Aronis, Atig, Jonsson, Leonardsson,
Sagonas, "Stateless Model Checking for TSO and PSO", TACAS 2015 (Crossref
10.1007/978-3-662-46681-0_28). Tool: Nidhugg, C, GPL-3.0 (GitHub API; README
not read for its memory-model list). CDSChecker: Norris and Demsky, OOPSLA
2013 (Crossref 10.1145/2509136.2509514; the title there is "CDSChecker";
the subtitle "checking concurrent data structures written with C/C++
atomics" is from memory). Tool: C++, GPL-2.0, last push 2013 (GitHub API).
GenMC: Kokologiannakis, Raad, Vafeiadis, "Model checking for weakly
consistent libraries", PLDI 2019 (Crossref 10.1145/3314221.3314609). Tool:
GenMC, "a stateless model checker for C/C++ and Rust programs that works on
the level of LLVM Intermediate Representation", Apache-2.0 or MIT, Rust
support experimental (README, read). C11Tester: Luo and Demsky, ASPLOS 2021
(Crossref 10.1145/3445814.3446711), a race detector for C/C++ atomics that
samples rather than enumerates (the title says "race detector"; the
sampling claim is from memory). Relacy: a C++ header-only library by Dmitry
Vyukov (github.com/dvyukov/relacy; GitHub API licence field
"NOASSERTION", licence not verified; the claim that it needs the code to use
its own atomic and mutex types is from memory).

**Other languages.** Loom (Rust, MIT): permutes the concurrent executions of
a test, "uses state reduction techniques", targets C11 without the full
model (README, read). Shuttle (Rust, Apache-2.0, AWS Labs): randomised
(including PCT), "not sound", "not an exhaustive checker" (README, read).
Concuerror: Christakis, Gotovos, Sagonas, "Systematic Testing for Detecting
Concurrency Errors in Erlang Programs", ICST 2013 (Crossref
10.1109/icst.2013.50); tool in Erlang, BSD-2-Clause; the repository
concuerror/concuerror shows a
last push on 2026-06-24 (GitHub API; the 2018 date I first saw was from a
fork), so it is maintained. Coyote: a C# library; it
rewrites the IL and "repeatedly execute[s] the test"; "If a test finds no
bugs, that does not prove the exploration was complete" (README, read);
the API licence field reads NOASSERTION, but the repository's LICENSE
file is the MIT License (read). Java PathFinder: Visser and Mehlitz, "Model
Checking Programs with Java PathFinder", SPIN 2005 (Crossref
10.1007/11537328_5), tool in Java (the GitHub API shows no licence field; the
repository holds LICENSE-2.0.txt, so Apache-2.0, file listing only). Fray (JVM,
Kotlin, Apache-2.0, cmu-pasta/fray,
GitHub API only; no paper checked).

Cost across the family: the input is fixed and every I/O call must be
modelled or made deterministic. A tool that works on LLVM IR (Nidhugg, GenMC)
needs the whole program, libc calls included, as IR or as a model.

### 3.3 Randomised scheduling with a probabilistic guarantee

**PCT.** S. Burckhardt, P. Kothari, M. Musuvathi, S. Nagarakatte, "A
Randomized Scheduler with Probabilistic Guarantees of Finding Bugs", ASPLOS
2010 (Crossref 10.1145/1736020.1736040; text read from the Microsoft
Research PDF; bound and depth definition re-read by the fact-check). Correction
to my memory: the ASPLOS paper has four authors;
the earlier Microsoft Research technical report MSR-TR-2010-3 lists three
(read on its page). Guarantee: "in a single run of a program with n threads
and k steps, our scheduler detects a concurrency bug of depth d with
probability at least 1/(n k^(d-1))", where depth is the minimum number of
scheduling constraints that expose the bug. The caller supplies estimates of
n and k (the prototype uses the last run's step count as k, read). Cost: many
runs; the bound falls fast with d. Tool: Shuttle (above) and Coyote
implement PCT-style schedulers (Shuttle: README, read; Coyote: from memory).

**POS.** X. Yuan, J. Yang, R. Gu, "Partial Order Aware Concurrency
Sampling", CAV 2018 (Crossref 10.1007/978-3-319-96142-2_20; abstract read via
Semantic Scholar): priority-based, "formally ensures that each partial order
will be explored with significant probability", with a better guarantee than
other samplers. It is the successor that samples partial orders, not
schedules. Related: Ozkan, Majumdar, Niksic, Befrouei, Weissenbacher,
"Randomized testing of distributed systems with probabilistic guarantees",
OOPSLA 2018 (PACMPL, Crossref 10.1145/3276530); Mukherjee, Deligiannis,
Biswas, Lal, "Learning-based controlled concurrency testing", OOPSLA 2020
(Crossref 10.1145/3428298; the use of Q-learning is from memory).

**PCTWM.** M. Gao, S. Chakraborty, B. Kulahcioglu Ozkan, "Probabilistic
Concurrency Testing for Weak Memory Programs", ASPLOS 2023 (Crossref
10.1145/3575693.3575729; abstract read via Semantic Scholar). It generalises
PCT to weak memory; its evaluation compares against C11Tester and it
"can detect concurrency bugs more frequently"; I did not read whether a
formal bound is proven.

Qualifier to remember: the bound says nothing about a bug of unknown depth,
and it is a statement about a random choice, so russ's rule 6 (a clock may
decide efficiency, never correctness) is not in tension, but "a verdict is a
function of the target's inputs" is: a seed is an input, so a randomised run
is a deterministic test of one seed, and a pass says nothing about other
seeds.

### 3.4 Deterministic simulation testing

The program runs on a simulator that supplies time, network, disk and
scheduling from one seeded generator, so a run is a function of the seed.

- FoundationDB: Zhou et al., "FoundationDB: A Distributed Unbundled
  Transactional Key Value Store", SIGMOD 2021 (Crossref
  10.1145/3448016.3457559; the simulation section was not read). Its
  documentation (apple.github.io/foundationdb/testing.html, read) says it
  runs "a deterministic simulation of an entire FoundationDB cluster within a
  single-threaded process", with machines, disks, network and failures
  simulated, and that "determinism is crucial in that it allows perfect
  repeatability". Apache-2.0, C++ (GitHub API).
- TigerBeetle's VOPR (docs/internals/vopr.md, read): "all non-deterministic
  parts of the system are stubbed out", time sped up, network and storage
  faults injected, "the seed and Git commit hash can be used to replay back
  the exact simulation". The team also writes tests for "specific cases that
  are hard or slow to replicate through random simulation" (read): a
  statement that random simulation has gaps. Zig, Apache-2.0 (GitHub API).
- Antithesis: a commercial service; "The Antithesis environment is fully
  deterministic" (a deterministic hypervisor), uses a guidance component to
  steer toward new states, and "every bug we find [is] perfectly
  reproducible" (docs page, read; internals not given there). Not a library,
  not open source as far as the page says.
- Rust libraries: madsim (Apache-2.0): a tokio-like runtime whose crates
  are swapped in so that I/O is simulated; "all I/O-related interfaces must
  be mocked" (README, read). Turmoil (MIT): "multiple concurrent hosts within
  a single thread", seeded faults, simulated filesystem and io_uring
  crates (README, read; the README does not explain how determinism is
  achieved).
- Meta's Hermit (GitHub description: "launches linux x86_64 programs in a
  special, hermetically isolated sandbox to control their execution"; the
  licence field reads NOASSERTION). It targets arbitrary Linux programs, and
  is the closest to "control a real binary"; I did not read its paper or
  docs, so what it makes deterministic is not verified. rr's chaos mode,
  from memory, not verified, is the other tool of this kind.

Guarantee: reproducibility of a failure; no coverage guarantee. Cost: the
code must be written against the simulator, or the hypervisor must be
trusted. For dcfs, the UML guest with `time-travel` and the seeded SplitMix64
randomness (`test/qemu/README.md`, "A UML guest with time travel") is
already this technique at the whole-system level, with the virtual-time disk
standing in for the simulated disk.

### 3.5 Kernel-level schedule control

- SKI: P. Fonseca, R. Rodrigues, B. B. Brandenburg, "SKI: Exposing Kernel
  Concurrency Bugs through Systematic Schedule Exploration", OSDI 2014
  (usenix.org presentation page, abstract read). It runs the kernel on a
  virtual multiprocessor inside a modified virtual machine monitor, which
  "determines which execution flows can run and selectively controls which
  ones proceed"; the kernel is not modified. It reproduced known bugs and
  found unknown ones in ext4 and btrfs.
- Razzer: D. R. Jeong et al., IEEE S&P 2019 (Crossref
  10.1109/sp.2019.00017; correction: I had a wrong DOI in mind, this is the
  record for the title). Static analysis picks candidate racing pairs, and a
  hypervisor makes the interleaving deterministic (abstract read via
  Semantic Scholar); 30 new races found. Tool: C, no licence in the GitHub
  API.
- Snowboard: S. Gong, D. Altinbuken, P. Fonseca, P. Maniatis, SOSP 2021
  (Crossref 10.1145/3477132.3483549 gives the title as "Snowboard"; the
  README gives "Finding Kernel Concurrency Bugs through Systematic
  Inter-thread Communication Analysis"). It profiles sequential test inputs
  and groups concurrent inputs by clustering strategies; the README states
  no guarantee. Tool: C, no licence in the GitHub API (artifact repository).
- KRACE: Xu, Kashyap, Zhao, Kim, "Krace: Data Race Fuzzing for Kernel File
  Systems", IEEE S&P 2020 (Crossref 10.1109/sp40000.2020.00078; content
  from memory, not verified).

Guarantee: none of soundness; they find bugs by steering schedules to
suspect points. Relevance: they run the unmodified kernel at a fixed,
chosen interleaving, which is what a one-CPU deterministic UML guest gives
at the level of disk and timer events but not at the level of instructions.

### 3.6 Model checking real file systems, crashes included

- FiSC: Yang, Twohey, Engler, Musuvathi, "Using Model Checking to Find
  Serious File System Errors", OSDI 2004 (read): ext3, JFS, ReiserFS, 32
  serious bugs.
- eXplode: Yang, Sar, Engler, "EXPLODE: A Lightweight, General System for
  Finding Serious Storage System Errors", OSDI 2006 (title and authors read;
  the page has no abstract; its design, checking a real system by
  systematically choosing crash points and non-deterministic choices from
  the storage code, is from memory, not verified).
- CrashMonkey and ACE, "bounded black-box crash testing" (B3): Mohan,
  Martinez, Ponnapalli, Raju, Chidambaram, "Finding Crash-Consistency Bugs
  with Bounded Black-Box Crash Testing", OSDI 2018 (read). B3 bounds the
  workloads (operations count, which operations), generates all of them, and
  crashes during each. It reproduced 24 of 26 known bugs and found 10 new
  ones. Tools: CrashMonkey, C++, Apache-2.0 (GitHub API; last push 2022).
  The sense of "complete" here is "every workload inside the bound".
- Hydra: Kim, Xu, Kashyap, Yoon, Xu, Kim, "Finding semantic bugs in file
  systems with an extensible fuzzing framework", SOSP 2019 (Crossref
  10.1145/3341301.3359662; content from memory, not verified). Tool: C, MIT
  (GitHub API; last push 2022).

Guarantee: complete up to the bound (B3), sampled (fuzzing). dcfs's own
cut classes (the deterministic-sqlite note, section 12) are this idea with a
better-defined bound: a model-derived enumeration of what a disk may keep.

### 3.7 Oracles: linearizability checking

- Wing and Gong, "Testing and Verifying Concurrent Objects", JPDC 1993
  (Crossref 10.1006/jpdc.1993.1015): the search algorithm over a recorded
  history (content from memory).
- Herlihy and Wing, "Linearizability: a correctness condition for concurrent
  objects", TOPLAS 1990 (Crossref 10.1145/78969.78972): the definition.
- G. Lowe, "Testing for linearizability", Concurrency and Computation:
  Practice and Experience, 2017 (Crossref lists 2016 online; read, Oxford
  repository copy): "generate histories of the datatype randomly, and ...
  test whether each is linearizable"; five algorithms.
- Burckhardt, Dern, Musuvathi, Tan, "Line-up: a complete and automatic
  linearizability checker", PLDI 2010 (Crossref 10.1145/1806596.1806634;
  correction: the title is "Line-up", with that subtitle; the meaning of
  "complete" there is not read).
- Gibbons and Korach, "Testing Shared Memories", SICOMP 1997 (Crossref
  10.1137/s0097539794279614); that checking sequential consistency of a
  history is NP-complete is from memory, not verified.
- Porcupine (Go, MIT; README, read): the specification is Go code with
  `Init` and `Step`; it implements the P-compositionality optimisation, so
  keys checked separately are "essentially independent", and "may be
  inevitable, due to state space explosion" when slow. Knossos (Clojure, no
  licence in the API) is the Jepsen checker.

Guarantee: exact for the recorded history (a pass means that history is
linearizable; it says nothing about unrecorded schedules). The oracle is
orthogonal to the explorer: a checker over histories from a DPOR run is the
complete combination, for the explored input.

### 3.8 Proof instead of test

FSCQ: Chen et al., "Using Crash Hoare logic for certifying the FSCQ file
system", SOSP 2015 (Crossref 10.1145/2815400.2815402). DFSCQ: Chen et al.,
"Verifying a high-performance crash-safe file system using a tree
specification", SOSP 2017 (Crossref 10.1145/3132747.3132776). Yggdrasil:
Sigurbjarnarson, Bornholt, Torlak, Wang, "Push-Button Verification of File
Systems via Crash Refinement", OSDI 2016 (read): "crash refinement" with
SMT, no manual proof, counterexamples on failure. Perennial: Chajed,
Tassarotti, Kaashoek, Zeldovich, "Verifying concurrent, crash-safe systems
with Perennial", SOSP 2019 (Crossref 10.1145/3341301.3359632). GoJournal:
Chajed, Tassarotti, Theng, Jung, Kaashoek, Zeldovich, OSDI 2021 (read):
verified in Coq, in Go, concurrent and crash-safe, "Verification uncovered a
serious concurrency bug that the project's unit tests had missed" (the
abstract's claim). Guarantee: for all inputs and schedules, relative to the
specification and the trusted base. Cost: proof effort, and a restricted
language and style; these systems are small file systems, not a caching
daemon over a kernel interface. I did not read the FSCQ, DFSCQ or Perennial
abstracts.

### 3.9 Trace validation against a TLA+ specification

- Davis, Hirschhorn, Schvimer, "eXtreme Modelling in Practice", PVLDB 13(9),
  2020 (arXiv 2006.00915, abstract read; correction: the VLDB DOI I had in
  mind was wrong, so I cite the arXiv page). Two case studies: trace
  checking MongoDB's replication against a very abstract spec "proved
  impractical"; test-case generation from a spec for Realm Sync's operational
  transformation "worked very well".
- Howard, Kuppe, Ashton, Chamayou, Crooks, "Smart Casual Verification of the
  Confidential Consortium Framework", NSDI 2025 (arXiv 2406.17455, abstract
  read): TLA+ specs and model checking bound to the C++ implementation by
  automated testing, in CI, six bugs found before production.
- Cirstea, Kuppe, Loillier, Merz, "Validating Traces of Distributed Programs
  Against TLA+ Specifications" (arXiv 2404.16075, abstract read; published
  in LNCS, Crossref 10.1007/978-3-031-77382-2_8, and in Software and Systems
  Modeling, Crossref 10.1007/s10270-026-01416-3): traces of changes to
  chosen spec variables checked as a constrained model-checking problem with
  TLC; "discrepancies between specifications and implementations" in every
  case studied.

Guarantee: soundness of one observed run against the spec (the run is an
allowed behaviour), never completeness: unobserved runs are unchecked. What
makes it useful is the pairing with a model check of the spec, which
covers all schedules of the abstraction. The gap is what the abstraction
leaves out.

## 4. Where dcfs stands today (read from the repository)

- The daemon: "dcfs serves one request at a time on one thread, in
  libfuse's `fuse_session_loop`" (`docs/design.md`, "Today"). Its own
  `SessionLoop` (`dcfs/session_loop.h`) drains `/dev/fuse` at interruption
  points for FUSE_INTERRUPT and polls one extra descriptor between requests
  (`SetOnReadable`). `FUSE_CAP_PARALLEL_DIROPS` is not requested; io_uring is
  switched off. The planned worker pool and coroutines are not built
  (`docs/design.md`, "Rules that hold now so that coroutines need no
  redesign": one SQLite connection per thread, transactions never span a
  suspension point, every backing syscall a suspension point).
- Threads in tests: `std::thread` appears only in a handful of test sites
  (`dcfs/dir_cache_fs_test.cc`, `dcfs/fuse_request_channel_test.cc`,
  `dcfs/backing_test.cc`, `dcfs/testonly/thread_at_fsuid.h`), where a test
  runs a daemon beside a client or checks a credential switch per thread.
- Interruption points (`dcfs/interruption_point.h`): named, `consteval`,
  "only just before a backing syscall", never between a mutation's syscall
  and its phase 3. The model has `Interrupt` and a slot field `intr`.
- The model (`formal/`): request slots `ps[p]` with `pc`, request kind and
  names, `eff`, `win` and `intr` (README, state table); configurations with
  1 to 2 slots and a few mutations; 1,942,244 distinct states for
  `MC_small.cfg`; `formal/coverage/*.txt` records which model actions
  each configuration takes.
- Trace validation (`formal/trace.bzl`, `formal/README.md`, "Trace
  validation"): a guest's dcfs prints `DCFS-TRACE t N {json}` lines, each with
  an action name `c` (such as `BeginAll`, `MutationBegun`, `MutationSyscall`,
  `RequestEnd`), a slot `p`, an event `ev`, the request `req` and a summary
  of the cache `db`; `tools/trace_validate_main.cc` (the
  `//tools:trace_validate_tool` of
  `trace.bzl`; there is no `formal/trace_validate.sh`) checks each trace with
  TLC against `formal/Trace.tla`. A power cut is a
  `crash` line.
- The UML guest (`test/qemu/README.md`): one CPU ("UML 6.18 has one CPU"),
  `time-travel=ext`, seeded randomness, up to three virtual-time disks,
  `uml_boots = 2` compares the `TT-LOG` lines of two boots (20 of 20 equal),
  selectors `request N` and `disk D KIND K` (`test/qemu/request_selector.h`),
  `order` rules and `cut at SEL keep {...}`, and `time_travel_request_log`
  printing `TT-REQ`, `TT-HELD`, `TT-CUT`, `TT-INFLIGHT`.
- The stress tests (`test/qemu/guest/stress.sh`): `fsstress -p 4` (short),
  `-p 8` (long, random), `fsx`, on `cpus = 2` QEMU guests (`BUILD.bazel`),
  fixed seeds in short and long, kernel-pool seeds in `random`.
- russ's rulings (deterministic-sqlite note, head and sections 12 to 15):
  a verdict is a function of the target's inputs; each interleaving its own
  target with its own cache key; "The 100 count isn't a limit, it's a canary.
  Tests which have more than that many interleavings means we need a
  different approach"; completeness from the model, guest tests check exact
  equivalence classes, not samples. Under the cut, a class is a triple: a
  dirty state, a firing and a survivor class; counts about 58 (ext4), 66
  (xfs), 59 (btrfs), about 63, 71 and 59 after the torn-write ruling
  (section 12.5, estimated, not measured).

## 5. Test duplication by trace equivalence (answers row F1599)

russ, 2026-12-18: "Let's also add a note to attempt a partial order
reduction over all our tests, to find test duplication".

### 5.1 Prior work

I searched for work that applies Mazurkiewicz equivalence, or partial-order
reduction, across the tests of a suite to find duplicates. I found none; that
is a search result, not a proof of absence. What exists, by family:

1. Trace theory, the canonical forms. A. Mazurkiewicz, "Trace theory",
   LNCS 255, 1987 (Crossref 10.1007/3-540-17906-2_30); V. Diekert and G.
   Rozenberg (eds.), "The Book of Traces", World Scientific 1995 (Crossref
   10.1142/2563). The Foata normal form comes from P. Cartier and D. Foata,
   "Problemes combinatoires de commutation et rearrangements", Lecture Notes
   in Mathematics 85, 1969 (Crossref 10.1007/bfb0079468; the title there has
   accents). That two runs are in the same trace exactly when their Foata
   normal forms (or their lexicographic normal forms) are equal is a standard
   fact of trace theory; I did not read it in these sources, so it is from
   memory, not verified. The practical content: a canonical form turns "same
   class?" into "equal strings", which a script can hash.
2. Partial-order reduction as dedup inside one program's schedules: DPOR,
   optimal DPOR and TruSt (section 3.2). Optimal means one run per class
   (ODPOR abstract; TruSt abstract: "exploring exactly one interleaving per
   equivalence class"). It dedups the schedules of one test, not the tests.
3. The nearest paper: Ponce de Leon, Saarikivi, Kahkonen, Heljanko, Esparza,
   "Unfolding Based Minimal Test Suites for Testing Multithreaded Programs",
   ACSD 2015 (Crossref 10.1109/acsd.2015.12; abstract seen only in search
   snippets). For a
   terminating multithreaded program it computes the minimal test suite that
   covers all executable transitions of a terminating safe Petri net (the
   abstract says a similar encoding covers all statements), with the
   unfolding capturing true concurrency; the problem is NP-complete in the
   size of the unfolding (abstract via search results, not the paper).
   Its earlier work: Kahkonen, Saarikivi, Heljanko, "Unfolding based
   automated testing of multithreaded programs", Automated Software
   Engineering 2014 (Crossref 10.1007/s10515-014-0150-6; not read). This is
   per program, with statement coverage as the requirement, not across
   unrelated tests.
4. Test-suite reduction by coverage requirements: Harrold, Gupta, Soffa, "A
   methodology for controlling the size of a test suite", TOSEM 1993
   (Crossref 10.1145/152388.152391); Rothermel, Harrold, von Ronne, Hong,
   "Empirical studies of test-suite reduction", STVR 2002 (Crossref
   10.1002/stvr.256); Yoo and Harman, "Regression testing minimization,
   selection and prioritization: a survey", STVR 2012 (Crossref
   10.1002/stvr.430); Shi, Gyori, Mahmood, Zhao, Marinov, "Evaluating
   test-suite reduction in real software evolution", ISSTA 2018 (Crossref
   10.1145/3213846.3213875). What they say, from memory, not verified: the
   requirement (a statement, a branch) is the equivalence; two tests are
   redundant if one's requirements contain the other's; the minimal set is a
   hitting-set problem solved by greedy heuristics; reduction can lose fault
   detection. The model-action coverage of `formal/coverage/*.txt` is the
   same idea with the model's actions as requirements.
5. Behavioural equivalence by state or spectrum: Xie, Marinov, Notkin,
   "Rostra: a framework for detecting redundant object-oriented unit
   tests", ASE 2004 (Crossref 10.1109/ase.2004.1342737; abstract not read:
   it detects tests that produce equivalent object states, from memory);
   Xie and Notkin, "Checking inside the black box: regression testing by
   comparing value spectra", TSE 2005 (Crossref 10.1109/tse.2005.107);
   program spectra: Reps, Ball, Das, Larus, ESEC/FSE 1997 (Crossref
   10.1145/267896.267925) and Harrold, Rothermel, Wu, Yi, "An empirical
   investigation of program spectra", PASTE 1998 (Crossref
   10.1145/277631.277647); contents from memory, not verified. Rostra is
   the closest in spirit to F1599: it decides redundancy by the state each
   test reaches, a coarser class than a trace.
6. Complete test suites for trace semantics: Gazda and Hierons, "Removing
   redundant refusals: minimal complete test suites for failure trace
   semantics", Information and Computation 291, 2023 (read, abstract at
   eprints.whiterose.ac.uk/id/eprint/195351). A minimal complete suite for a
   process equivalence; relevant if the trace semantics were the spec's.

### 5.2 What a "step" and "independence" could be here

Three levels, from the cheapest to record. In each, the key of a test is
the canonical form of its sequence of steps, together with the initial state
(an equal sequence from different disks is not a duplicate).

A. FUSE requests the test sends. A step is a request: kind, the names or
node it touches (relabelled by first appearance, so `a`, `b` do not matter),
and its reply errno. Two requests are independent if they touch disjoint
(directory, name) keys, disjoint inodes, and neither is a sync point or a
clock-sensitive read. This is the level at which russ's "a behaviour is
tested one way" lives: two tests whose request sequences are equal up to
renaming and independent reordering are candidates.

B. The disk requests the daemon's backing filesystem makes in a
`time_travel = "ext"` guest. A step is one `TT-REQ` line (disk, kind,
sector range). Independent: reads and writes of disjoint sectors, any two
reads, requests on different disks; a flush is dependent with every write of
its disk, and two writes to one sector are dependent. This is the notion that
already defines the cut classes: two cuts that keep the same disk image are
one class.

C. The model's actions that a trace maps to. A step is the `c` field of a
`DCFS-TRACE` line (`MutationBegun`, `MutationSyscall`, `RequestEnd`, ...) with
its slot `p`. Independence need not be hand-written: it is definable from the
model, as in Flanagan and Godefroid's Definition 1 (read): two actions are
independent at a state if both orders reach the same state and neither
disables the other. TLC can check that on the bounded state space of a
configuration, and the check is a candidate for a known-bug style test (a
wrong independence would show as a missing commutation). This is my
suggestion.

### 5.3 How a trace could be recorded

- Level C already exists for the guests that run the traced daemon: the
  `tla_trace_test` targets (`formal/trace.bzl`) collect the `DCFS-TRACE`
  lines from the serial log. `formal/trace_tests/` holds 73 files (logs and
  configurations) of the same shape (for example `attr_change.log`).
- Level B exists for any `time_travel = "ext"` target with
  `time_travel_request_log = True`: `TT-REQ`, `TT-HELD`, `TT-CUT` and
  `TT-INFLIGHT` lines are "a function of what the guest submitted and of the
  controller's virtual time" and so identical across runs. The log is
  off by default, and refused on other targets.
- Level A has no recorder of its own; the request kinds are in the model
  trace's `req` field, so level C carries it.
- The backing syscalls are not recorded in their own right; the trace has
  `MutationSyscall` with names and errno and `AttrsStatted`, not the
  syscall's arguments.

### 5.4 A first, cheap attempt

1. Take only existing traces: the `DCFS-TRACE` lines of the guests that
   already run a trace test, and the `TT-REQ` logs of the ext guests that
   already turn the log on. No new recording code, no new guest run.
2. Per test, build a key: the list of (`c`, slot, request kind, errno) with
   names relabelled by first appearance, then reduce it to a canonical form
   under a conservative independence (different slots, disjoint relabelled
   names). A script outside the repository tools is enough (`tools/agents`
   is frozen: AGENTS.md, "How we stay fast", item 3).
3. Group tests by key and print the groups of two or more, with the test
   names. A person reads each group; nothing is deleted by the script.
4. Do the same on the model's side: `formal/coverage/*.txt` already lists the
   actions each configuration takes; a per-test count of model actions taken
   gives the coverage-style reduction (family 4 above) for free.

What it could not see:

- Tests that run no traced daemon: the host-only unit tests in `dcfs/*_test.cc`
  and the kernel-fact tests (they check the kernel's or a filesystem's
  behaviour, not the model's actions) leave no trace.
- Two tests with the same model trace that differ in what the model
  abstracts away: byte contents, sizes, name length and encoding, errno paths
  the model collapses to a class, the kernel's page cache and writeback. The
  key would call them equal; they are not duplicates. Equal key means
  "look here", not "delete".
- Assertions. Two tests with one trace can check different properties. A
  duplicate of behaviour (the "one way" rule) is a duplicate of
  verdict only if the checks match too, which a trace does not show.
- Nondeterministic runs. A two-CPU QEMU guest gives a different trace
  per run; only the deterministic UML targets give a stable key.
- Equivalence below the trace. Two different traces can reach one state, the
  coarser class Rostra uses; a trace key calls them different.
- A trace records only changes to chosen variables (Cirstea et al.), so what
  is not a spec variable is invisible to it.

Unsure: whether, in practice, any two tests would group at all; the 73
trace fixtures and the guest tests were not examined for it. The honest
estimate is that the key finds few exact duplicates and many near ones, and
that the near ones are where the value is.

## 6. Recommendations for dcfs

These are the note's own suggestions, separate from the survey above.

### 6.1 Which technique fits which layer

(a) The daemon's own threads in unit tests. Today there is nothing to
explore: one thread, no locking (`docs/design.md`: "state that has no
locking"). A controlled-scheduler or DPOR tool has no target until the worker
pool exists. Three observations for then:

- The rules that hold now (`docs/design.md`, "Rules that hold now ...") make
  the scheduling points coarse: a request only yields at a backing syscall,
  and transactions do not span a yield. A stateless search over "which
  request resumes next, at each backing syscall" is therefore small, and its
  independence relation (two requests on disjoint names and inodes) is the
  model's own. This is the DPOR setting of Flanagan and Godefroid with a
  syscall-level step, and it would be a small purpose-built harness over
  `Backing`, not a general tool.
- General tools fit poorly. Loom and Shuttle are Rust. Relacy needs the code
  to use its own types; CDSChecker and C11Tester work on C/C++ atomics, and
  dcfs's shared state is mostly not atomic (the only `std::atomic<bool>` members
  are `passthrough_off_` and `told_file_refused_`); Nidhugg and GenMC need the
  whole program as LLVM IR,
  with SQLite and libc in it. I did not try any of them; this is a judgement
  from their READMEs and the code layout.
- ThreadSanitizer, if already in use, is the cheap check for the data races
  inside any thread a test spawns (from memory, not verified; not surveyed
  here).

(b) Whole-system schedules in the one-CPU seeded guest. This is where the
schedules are. The step is a disk request or a timer firing; the schedule
choices the controller has are: the completion order, a hold (`order`
rule), the cut point and the survivors. How partial-order reduction defines
the classes:

- Two schedules are equivalent when they leave the same disk image at the
  cut. That is the quotient russ's cut classes already take (survivor classes
  by dirty state and firing), and it is coarser than Mazurkiewicz
  equivalence of the guest's execution: it is closer to the reads-from or
  outcome equivalences of GenMC and TruSt (TruSt's abstract says "up to some
  equivalence relation, such as the Mazurkiewicz trace equivalence"; the
  relation GenMC uses is from memory, not verified).
- Independence at the device is sound for the image: writes to disjoint
  sectors commute, so reordering them cannot change the bytes. It is not
  sound for the guest's behaviour: the guest's completion handlers and what it
  submits next can depend on the order, so one cannot merge two schedules of
  the guest as "the same run". The class is therefore on the outcome (the
  image the cut leaves), not on the run. That is also why the second boot is
  the judge.
- What the 100 means there. The canary counts classes after the quotient
  (about 58 to 71 per filesystem, from the note's estimate). If a new target
  family counts over 100 classes, the quotient is too fine (a key that
  includes what recovery does not look at) or the family needs a different
  decomposition, as russ ruled for the torn-write positions (one target per
  recovery path, the positions the model's). A partial-order argument gives
  a way to state the bound before building: the count is the number of
  distinct keep-sets that differ in an observable way, not the number of
  orders.
- Preemption bounding as a fallback: if a family is too large, "cut at most
  b requests from the coalesced tail" is a bounded class family with an
  honest statement of what is not covered (above b), compatible with
  "completeness comes from the model".

(c) Where the count explodes. The model gives all schedules of the
abstraction: 1.9 million distinct states for the small configuration is
exhaustive search of the request slots, crashes and the disk regimes
(`"seq"`, `"metaprefix"`, `"ext4"`), at the model's bounds. Trace validation
adds: the code's recorded run is one of those behaviours. It does not add:
that every run of the code is, that bytes, sizes and the kernel's behaviour
match the model, and anything the abstraction leaves out
(`formal/limitations/`). The MongoDB paper warns that a spec too abstract
makes trace checking impractical (read), and a trace check is only as good
as the abstraction's fit.

### 6.2 What replaces the stress tests' "two CPUs racing on random seeds"

What races there is not the daemon's threads (there is one). It is
`fsstress -p 8` client processes issuing requests while the kernel and the
backing filesystem run on a second CPU, so the order in which the kernel
delivers requests, delivers interrupts and completes writeback varies run to
run. The replacements, in order of fit:

1. The model's request slots, exhaustive for the abstraction (exists).
2. Selector-driven targets in the UML guest: choose the order of two
   client requests deterministically (a hold on a request, or a client that
   issues them from one process in a fixed order), with the order a target
   key. Each order is an exact class, not a sample. This needs the request
   order into the daemon to be controllable; today the controls are on disk
   requests, not on FUSE requests (a gap, below).
3. A seeded UML run of fsstress, one CPU, a fixed seed: deterministic, so a
   failure replays, and it runs the same code as the stress test. It does
   not cover real-CPU parallelism (the second CPU of QEMU) and so keeps the
   QEMU stress targets in a smaller role, or not, as russ rules.

What would be lost by dropping the two-CPU run: races between the kernel's
CPUs (page cache, dentry cache, writeback) and the daemon's single thread;
the timing of real I/O; sources of bugs outside dcfs's model. UML 6.18 has
one CPU (`test/qemu/README.md`), so a UML run "shakes out the timers, not the
races between CPUs" (the README says exactly this of the noisy job). I do not
know how many bugs the random stress runs have found: that is a number to
get from the row history before deciding.

### 6.3 Order of work, smallest first

1. (F1599, section 5.4) A script that keys and groups the traces and ext
   logs that already exist, read by a person. Hours of work; no new guest.
2. Per-test model-action coverage: which actions of `dcfs.tla` each guest
   test's trace takes, set against `formal/coverage/*.txt`. The test-suite
   reduction idea (family 4) with the model as the requirement; it also
   shows which actions no guest test takes (the model has more than the
   guests exercise).
3. Count first: for each target family, derive the class count from the
   model before building (partial-order style), as the 12.5 table does,
   and keep the over-100 test the note planned.
4. Check independence against the model: a TLC configuration or small
   spec that, for each pair of actions, checks that both orders commute from
   every reachable state or names a state where they do not. It gives the
   independence relation that sections 5 and 6.1 use, and finds missing
   dependencies in the model.
5. Deterministic client-order targets in the UML guest (6.2 item 2), once
   a way to fix the order of two FUSE requests is chosen (a question for
   russ: it adds a control point; a knob rule, "every dcfs setting needs his
   approval", applies if it touches dcfs, not if it is test-side).
6. A linearizability-style oracle only if a component acquires concurrent
   operations on shared objects (the worker pool); Porcupine's model is the
   `Init`/`Step` of the model's actions. Not before.
7. A DPOR harness at backing-syscall granularity when the worker pool
   lands; build it with the pool, not before.
8. Preemption bounding or PCT-style sampling only for a family the model
   cannot enumerate; each is a seed and a bound in a target's key.

Not recommended: general LLVM-IR model checkers on the daemon; proof
(FSCQ-style) of the daemon; Antithesis or Hermit (a commercial service, and
an unread tool) for what the UML guest already gives.

## 7. What I am unsure of

- Whether the daemon has a thread I missed: the fact-check grepped `dcfs/`
  for `std::thread`, `jthread`, `pthread_create`, `std::async`, mutexes and
  pools outside tests and found none outside `dcfs/testonly/thread_at_fsuid.h`
  (test-only). `main.cc` forks the daemon before any thread (`ForkDaemon`)
  and `SessionLoop` is single-threaded. Since F1596 the daemon has one
  other thread, `DeadHolderScan` (`dcfs/dead_holder_scan.h`), made only
  when a start adopts a dead mount's writer (the only thread
  `tools/banned_symbols.txt` allows). It shares nothing with the loop but
  its inputs (a copy of the held mounts, the const `ProcReader`) and its
  result, handed back under an `absl::Mutex` and signalled through an
  eventfd the loop polls; the loop applies the result. Its tests are
  `DirCacheFSTest.ARequestIsServedWhileARescanWaits` and
  `AdoptionScanTest.*` (a gated fake `/proc`), with
  `-Wthread-safety-analysis` on its `ABSL_GUARDED_BY` fields; the repo has
  no TSan config, so no TSan run. The scan itself can miss a holder (row
  F1605, `formal/limitations/scan_misses_a_holder`), a property of reading
  `/proc` and not of the thread. Kernel-side threads of the backing
  filesystem are not the daemon's.
- The 100-canary counts are the earlier note's estimates, not measurements.
- That device-level independence cannot be used to merge guest runs is my
  reasoning, not a published result; it follows from DPOR's definition
  (independent transitions commute from every state) and from the guest's
  handlers being code.
- All "from memory" items above: Musuvathi and Qadeer's sufficiency argument,
  Thomson et al.'s findings, Wing and Gong's algorithm, NP-completeness of
  sequential-consistency checking, eXplode's design, Hydra's and KRACE's
  content, Rostra and the spectra papers' content, the Foata normal-form
  fact, TLC's SYMMETRY use as a possible dedup (not in this note's plan),
  Coyote's, JPF's and Relacy's licences, rr's chaos mode, Hermit's mechanism.
- Tool health: CDSChecker (2013; the repository checked was
  computersforpeace/model-checker), CrashMonkey (2022) may be unmaintained
  (Concuerror is not: last push 2026-06-24; Hydra's repository was not
  found at utsaslab/hydra, so its 2022 date is not verified);
  GitHub's last-push date is all I
  looked at.

## 8. Corrections to the names in the brief

- PCT: four authors at ASPLOS 2010 (the technical report had three).
- The Razzer and "eXtreme Modelling" DOIs I first tried were wrong; the
  entries above use the records Crossref returned for the titles.
- "Line-Up" is "Line-up: a complete and automatic linearizability checker".
- The CCF paper is "Smart Casual Verification of the Confidential Consortium
  Framework", NSDI 2025.
- "B3" is the method in the CrashMonkey/ACE paper, not a separate paper.
- Yggdrasil's title is "Push-Button Verification of File Systems via Crash
  Refinement".
- "PCTWM" exists (ASPLOS 2023); "POS" exists (CAV 2018) as I recalled.
