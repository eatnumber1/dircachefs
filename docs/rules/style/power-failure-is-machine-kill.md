---
id: rule-power-failure-is-machine-kill
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 230
layout: bullet
title: Power failure is a machine kill
index: tests
index_order: 320
index_text: Killing the machine (the QEMU or User-Mode Linux process) is the one definition of power failure for dcfs; a test whose disk discards writes while the guest runs stops dcfs cleanly first (russ, 2026-12-11).
---

A power-failure test must kill the machine. Before a disk discards a write in
a running guest, the test must stop dcfs.

<!-- background -->

**Killing the machine is the one definition of power failure for dcfs.**
russ, 2026-12-11, choosing between an in-guest approximation of power loss
and a real kill: "Ok, your recommendation. Clean dcfs stop before the disk
discards, with machine kill as the only power-failure definition." The
machine is the QEMU or the User-Mode Linux process.

A test in which the disk discards writes while the guest keeps running is
not a power-failure test of dcfs. There dcfs is stopped cleanly before the
disk starts discarding, and the test is of the backing filesystem's
recovery underneath dcfs and of dcfs restarting over a recovered backing.

(The reason, from the Product session, 2026-12-11, not russ's words:) a
discarding device still acknowledges the writes it drops, which real power
loss never shows, and a second, approximate definition would test one
behaviour two ways ([test each behaviour one
way](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/test-each-behaviour-one-way.md)).

Two related rulings, russ's words, for the device-backed xfstests runner
(planned; not built). On dcfs's cache when xfstests unmounts: "Agreed,
keep the cache across clean unmounts and wipe it when xfstests re-makes
the filesystem." On a backing rolled back behind the cache: "Agreed. Roll
back both where the test is about crashes, and wipe the cache otherwise."

**Mechanically:** none yet.
