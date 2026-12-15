# russ's words on F1338, as recorded

The two exchanges row F1338 quotes, copied verbatim from the Claude Code
session transcripts that hold them. Timestamps are the transcripts' (UTC).
The dates in the section headings are russ's local dates, in US Pacific
time: russ's machine keeps America/Los_Angeles
(docs/plan/notes/foreman-session-design-2026-11-01.md, "Host clock
America/Los_Angeles") and docs/plan/concierge.md asks for times in Pacific
(PST/PDT). So the ruling sent at 2026-12-08T03:32Z is dated 2026-12-07. Four
characters are written in ASCII (docs/rules/style/ascii-only.md): two
typographic apostrophes as ', an arrow as -> and an en dash as -.

## 2026-12-02: the question that started F1338

Main's session (transcript da98411f, main checkout) asked russ, through
Claude Code's question dialog, at 2026-12-02T19:37:35Z:

> xfstests generic/130 (an append test) started failing on shard 6, natively
> too, without dcfs. Alpine's v3.24 branch moved the guest kernel from
> 6.18.65 to 6.18.66 on Dec 1, and our build follows the branch by your rule
> ("no exact-version escape hatch", because Alpine drops old versions).
> Brooks wants to pin the Alpine packages, because the kernel our tests run
> against changed silently, and pinning would also allow a clean
> before-and-after comparison. That contradicts your rule. My recommendation
> keeps the rule and fixes the silence: every guest test run records the
> exact kernel version in its captured output, so a kernel change is visible
> in any red run. The cause gets pinned down from the 6.18.65->66 kernel
> source diff instead, and the test goes on the excluded list with that
> commit named. Which?

russ answered:

> No Alpine pin because it disappears upstream. However I'm tired of
> problems caused by this. Let's revisit our choice of using Alpine at all,
> and maybe switch to Debian so we can pin a stable target.

## 2026-12-07 (2026-12-08T03:32Z): the ruling

Brooks's session (transcript 968b38c9, lane-25) set out options (a) to (d)
at 2026-12-08T03:29:16Z. The options, the changes Debian stable brings and
the recommendation, as sent (its table written here as a list, one
item per row, each cell after its column's heading):

> **The four options**
>
> - **(a) Debian stable (trixie)**. What it is: Pinned through
>   snapshot.debian.org, which keeps every past package. The repository
>   already uses it for other Debian packages. Pins everything?: Yes, kernel
>   and tools; Main cost or obstacle: The biggest rewrite: 12 package
>   repositories, 13 Bazel files, the SBOM tooling, 75 xfstests runtime
>   packages, the module loader, the boot script.
> - **(b) Build our own kernel**. What it is: From kernel.org source, as we
>   used to; Pins everything?: Kernel only; Main cost or obstacle: You ruled
>   against it on Oct 18 ("I don't want to switch to compiling the kernel
>   ourselves"), and the tools still drift.
> - **(c) Alpine plus our own copy of its packages**. What it is: Store the
>   pinned packages ourselves; Pins everything?: Yes, while the copy lives;
>   Main cost or obstacle: The smallest code change, but it goes against three
>   of your rulings (no lock file of exact Alpine versions). Storing about 76
>   MB needs either publishing it or binary files in the repository, both
>   yours to allow.
> - **(d) Debian kernel, Alpine tools**. What it is: Pin only the kernel
>   through snapshot; Pins everything?: Kernel only; Main cost or obstacle: A
>   small change, and it would have prevented F1335. The tools still drift,
>   and there are two distributions to track.
>
> **What changes with Debian stable**
> - **Kernel 6.12, not 6.18.** That matches the 6.12 minimum we already plan
>   to test, and it's supported until 2028-2030. But the kernel facts we've
>   measured on 6.18 need rechecking at 6.12. FUSE over io_uring isn't in
>   6.12, which is true of Alpine's 6.12 too. A newer kernel could be pinned
>   alongside it from Debian's backports for the "latest kernel" tests.
> - **Boot.** Debian's kernel needs ACPI turned on to find its disks.
> - **Host tools.** Debian's tools need a newer C library than this machine
>   and CI have. The likely workaround is running them through Debian's own
>   loader, which hasn't been tried.
> - **Tests that come back.** A glibc guest removes the reason for four
>   xfstests exclusions (generic/130, 452, 680, 749) and a few musl
>   workarounds.
>
> **My recommendation: (a), possibly reached through (d) first.**
> 1. Swap in Debian's pinned kernel now. That's small, and it stops the kernel
>    drift that hit F1335.
> 2. Then move the tools as well, which finishes the job.

The message ended with this paragraph, quoted whole:

> What I need from you is the choice of option, and whether to go in one
> step or two. If you'd like it as a page to read through, I can make one.

russ answered at 2026-12-08T03:32:17Z:

> Yes to Debian stable. One step

## 2026-12-15

After Alpine's linux-virt 6.18.68 reached CI's fresh fetch while this
machine's cache still held 6.18.67 (CI run 49586032340, guest_margin_test):
"I want us moved away from Alpine entirely. We're already building our own
UML kernel, we can build the QEMU one too", and "and for userspace tools
we've already decided to move to Debian". The kernels are ours, from
kernel.org at exact patch versions; the userspace stays Debian trixie as
decided on 2026-12-07. Plan: plan-2026-12-15.md.
