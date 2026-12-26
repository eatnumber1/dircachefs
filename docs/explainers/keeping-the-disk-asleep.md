# Keeping the disk asleep

Preserved from the HTML page "Keeping the Disk Asleep", published on
claude.ai, as of 2026-12-02 (row F1345).

Note, 2026-12-19: this is the page as of 2026-12-02, and the code has gone
another way in one place. The "single alarm" under "When to save" is not
what dcfs does: it has no timer, because libfuse's loop has no idle hook, so
a sync point runs at the first request a `vm.dirty_writeback_centisecs`
after the last one, and an idle daemon keeps its dirty set until its next
request or shutdown (dcfs(8), "Flags" and "Limitations", "Power loss re-reads
recent changes"; `docs/design.md`, "Access times").

What Russ has been working on

A tiny timestamp on every file, a hard drive that should stay asleep, and
two weeks spent proving which designs are actually safe.

## The project

Russ is building a program called **dcfs**. Big hard drives save power and
wear by spinning down when no one is using them. Waking one back up takes
several seconds, makes noise, and wears the motor. The trouble is that just
*looking* at what's on the drive, such as opening a folder to see a list of
files, normally wakes it.

dcfs keeps a copy of the drive's "table of contents" on a small, fast,
silent chip. You can browse folders and see file names, sizes and dates
while the big drive keeps sleeping. It only has to wake when you actually
open a file's contents.

## The small stamp that causes the trouble

Every file carries a "last read" time, a little like the date stamp inside
a library book. Its technical name is **atime** (access time). When you
read a file, the computer updates that stamp, then writes it to the drive
some time later. That write can wake the drive, even when the file itself
came from memory and the drive was never needed.

How reading a file can wake a sleeping drive:

1. **You read a file**: The computer already has it in memory, so the drive
   stays asleep. (now)
2. **The stamp changes**: "Last read" is set to now, but only in memory so
   far. (now)
3. **The computer tidies up**: Eventually it saves pending changes to the
   drive, the new stamp included. (seconds to hours later)
4. **The drive wakes up**: It spins up to save one timestamp. (the
   surprise)

> "I realized that an atime update that triggers a dirty writeback will
> spin up the drive after having only accessed metadata, which is not the
> intent with dircachefs... I think the thing we're missing is a formal
> model of spinups."
>
> Russ, November 16

Some drives are set up to never record "last read" times. That setting
avoids the problem entirely, and dcfs recommends it. But Russ wants dcfs to
work properly on drives that do keep the stamp, so the question became how
dcfs should handle it.

## Why it's harder than it sounds

dcfs keeps its own copy of every file's stamp in its table of contents. So
there are two copies: one on the drive and one in dcfs. Every design has to
keep three promises at once, and they pull against each other:

### Never show a wrong time

dcfs's copy must match the drive's. A program asking "when was this last
read?" must get the true answer.

### Survive a power cut

If the power goes out at the worst possible moment, dcfs must still know
which of its copies it can trust afterwards.

### Don't wake the drive

Checking or saving a stamp mustn't wake a sleeping drive when nothing else
needed it awake.

The easy way to keep the first two is to save to the drive constantly, and
that breaks the third. The clever ways to keep the third tend to break the
first two, but only in rare orders of events that ordinary testing almost
never hits.

## Formal modeling: checking every possible order of events

This is where the interesting method comes in. Testing runs the program a
few thousand times and hopes to hit the rare bad case. Formal modeling
instead writes the system down as a precise game:

- **The pieces:** the drive (asleep or awake), the computer's memory,
  dcfs's table of contents, the clock, and the "last read" stamp.
- **The moves:** a program opens a file, reads it, closes it; the computer
  saves to the drive; the drive falls asleep; the clock is adjusted; *the
  power goes out*. Any move can happen at any moment, in any order.
- **The rules:** the three promises above, written precisely enough that a
  computer can check them.

Then a program called a **model checker** plays out every possible game,
often millions of distinct positions, and checks the rules in each one. If
any rule can ever break, it doesn't just say "something's wrong". It prints
the **shortest exact sequence of moves** that breaks it, called a
counterexample. That's like being handed the one chess game, out of all
possible games, where your strategy loses.

### What a counterexample looks like

1. The drive is asleep. dcfs's copy of a file's stamp says 9:00.
2. Someone opens and reads the file. The stamp becomes 9:05, in memory
   only.
3. dcfs checks the stamp and updates its own copy to 9:05.
4. The power goes out before the computer saved 9:05 to the drive.
5. After the restart, the drive says 9:00 but dcfs says 9:05. Rule broken.

A simplified illustration of the kind of thing the checker finds. The real
counterexamples are written in the model's own notation and run to about a
dozen steps.

Russ has made this a standing rule for the project: **model first**. Before
choosing a design or writing any code, extend the model and let it check
the options. A design question nobody has modeled counts as a gap. A team
of AI agents writes the models, runs them and reports back, and Russ makes
the decisions.

## What the models turned up

**Finding 1**

### The drive woke up in places nobody expected

The first model confirmed Russ's hunch and found a few more surprise
wake-ups. For example, shutting dcfs down cleanly woke an idle drive even
when nothing needed saving. Each surprise became its own repair job. Russ
then chose a design: mark a file's stamp "unknown" in dcfs when the
computer *might* change it, and check again later.

**Finding 2**

### Clocks can go backwards

One shortcut is to note the stamp when a file is opened, and when it's
closed, compare: unchanged means nothing to save. But computer clocks are
sometimes set backwards, for example when they sync with the internet. Then
a changed stamp can look unchanged. The checker found a 9-step sequence
where, after a power cut, dcfs would show a time the drive doesn't have.

The team modeled five repairs, including watching for clock changes and
saving everything whenever the clock moved. Every one failed in the model,
each with its own counterexample. One more ("future") ran through 10.7
million positions without breaking, but ran out of time before finishing.
Not finishing doesn't count as proof.

**Finding 3**

### Changing the drive's settings mid-stream

If someone switches the drive from "never record last-read times" to
"record them" while dcfs is running, dcfs can be left believing nothing
changed, and a power cut then leaves it wrong. Russ ruled this out of
scope: it's like someone rearranging the drive behind dcfs's back. But in
his words, "if there's an option that's free, we can still adopt that (or
warn)". So dcfs will at least warn if it notices.

**Finding 4**

### Not every wake-up is dcfs's fault

Russ pointed out that if the computer was about to wake the drive anyway to
save its own changes, dcfs riding along on that wake-up shouldn't count
against it. The model now separates **extra** wake-ups (dcfs alone caused
them) from **substituted** ones (they'd have happened anyway). That changes
how the designs compare.

**Finding 5**

### "It'll probably happen within 30 seconds" isn't good enough

One shortcut assumed the computer always saves its changes within a set
time. Russ pushed back: on a heavily loaded machine that limit can be
broken, and then the shortcut is unsafe. This is now a written project
rule, that designs may not rely on things happening "soon enough". The
model checks for that by letting any delay be as long as it likes.

**Finding 6**

### A crash doesn't stop the reading

The team asked what happens if dcfs itself crashes while a program has a
file open. A test on a real Linux kernel gave a surprising answer: the
program keeps reading, straight from the drive, and the drive's stamp keeps
changing, even though dcfs is gone and has restarted. Programs holding a
file open stay connected to the drive behind dcfs's back.

The model then showed that every repair on the table failed against that,
except one. Section "Still being decided" below explains it.

**Finding 7**

### A failed save has to be remembered

Sometimes saving to a drive fails, for example when a cable comes loose.
The models showed that if dcfs shrugs off a failure and carries on, a later
power cut can leave its table of contents claiming things the drive never
got. Worse, Linux reports a failure only once, so if another program
happens to see that report first, dcfs never hears about it.

## What Russ chose

After two weeks of models, measurements and argument, Russ has settled most
of the design. Here it is in plain terms.

**Chosen -- the stamp**

### Mark it "unknown", then look without waking anything

When a program opens a file just to read it, dcfs marks that file's stamp
"unknown" in its own table of contents, on the silent chip, not on the
drive. While the file stays open, whenever anyone asks for the stamp, dcfs
asks the computer directly through the open file. That answer comes from
memory, so the drive stays asleep.

If the stamp has moved, dcfs doesn't rush to save it. It waits until the
moment the computer was going to wake the drive for its own saving anyway,
and rides along. If the stamp is unchanged since the file was opened, there
is nothing to save.

The result, measured in the model: on two of the three kinds of drive
formatting tested (xfs and btrfs), dcfs causes **no extra wake-ups at
all**. On the third (ext4), it causes at most about one per save cycle.

**Chosen December 2 -- failed saves**

### Remember the failure, then go read-only

If saving to the drive ever fails, dcfs remembers that permanently. It
stops accepting changes but keeps letting you read everything, so nothing
is silently lost and nothing more is put at risk.

It also stopped trusting the "only once" failure report. Instead, just
before each save, dcfs asks the drive's own records whether something has
gone wrong. On xfs and btrfs that question is free. On ext4, asking costs
one tiny 4 KB note in the drive's journal, and only right after real
changes, when the drive is awake anyway. Russ asked whether that note uses
up anything that could run out. It doesn't: the team traced it through the
Linux source, and a test will pin that it leaves every timestamp untouched.

Saves now go file by file and folder by folder, never "save the whole
drive", which used to wake a sleeping drive at shutdown for nothing.

**Chosen December 2 -- when to save**

### One alarm clock, set only when there's something to save

Until now dcfs decided whether to save only when some program happened to
ask it something, checking at most every five seconds. If nobody asked,
pending changes could sit unsaved indefinitely.

The new design is a single alarm. It's set only when dcfs has something to
save, and it rings at about the time the computer would save its own
changes anyway, worked out from the drive's own settings plus a safety
margin. So dcfs's save and the computer's save share one wake-up. The
project has a rule against timers, because they usually paper over a
missing signal. Russ made an exception for this one, because Linux offers
no signal that says "the drive just saved".

The first long measurement backs it up: an idle drive was left alone for 25
minutes and dcfs never touched it.

## Still being decided

**The crash repair (Finding 6).** One repair survives every check in the
model. When a file is opened for reading, dcfs writes a "might be changing"
mark to its chip, one that survives a crash. After a restart, it looks for
the old connection that crashed. As long as that connection still exists,
meaning some program is still reading through it, dcfs keeps treating those
files as changing and re-checks them each time it's asked. The team is
measuring what that costs: how many extra saves and wake-ups, especially on
ordinary drive settings, and for how long if a program never lets go of its
file. Russ chooses once those numbers are in.

**Clocks going backwards (Finding 2).** On a closer look, this needs the
clock to land on *exactly* the same time as before. On most modern drives,
which record time to the billionth of a second, that's vanishingly rare. On
some older ext4 formats, which record whole seconds, it's more plausible.
Russ will pick a repair, or accept and document the rare case, after the
crash repair is settled. Two newer ideas are on the list: Linux can tell a
program exactly when and how far the clock was moved.

After that comes the real code, built piece by piece, each with tests that
run inside simulated computers and first show the problem before showing
the fix.

- **Nov 16**: Russ spots the timestamp wake-up and asks for a model of
  spin-ups
- **Dec 2**: Russ adopts the failed-save design and the single save alarm
- **0**: extra wake-ups from dcfs on xfs and btrfs drives, in the model
- **25 min**: an idle drive was left alone in the first long measurement,
  untouched by dcfs

## A few words, decoded

- **atime**: A file's "last read" time.
- **Spin-up**: A sleeping hard drive waking up. Slow, noisy, and wearing.
- **Model**: A precise description of the system and every move it can
  make, written for a computer to check.
- **Model checker**: The program that tries every possible order of moves
  and checks the rules in each.
- **Counterexample**: The exact sequence of events that breaks a rule. The
  most useful thing a model can produce.
- **Power cut**: The move every design has to survive, at any moment.

---

Written November 20, 2026, and updated December 2, 2026, with the designs
Russ chose, from the project's plan, model notes and measurements.
