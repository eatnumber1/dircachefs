\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE foreman_inbox_live --------------------------
(***************************************************************************)
(* F1299: the interactive reader of a coordinator's inbox, beside its      *)
(* drainer (formal/README-foreman-inbox.md, "The live reader").            *)
(*                                                                         *)
(* A coordinator is headless (a drainer runs its turns, foreman_inbox.tla) *)
(* or interactive: russ talks to its Claude Code session live and no       *)
(* drainer runs a turn. tell.py queues for both alike; what reads the      *)
(* inbox of a live session is its hooks (tell.py --hook), which the        *)
(* session's CLI runs:                                                     *)
(*                                                                         *)
(*  - at UserPromptSubmit and at Stop, synchronously, a reader that takes  *)
(*    the session lock without waiting (flock LOCK_NB), confirms the batch *)
(*    it gave before, then gives the CLI every message still queued        *)
(*    (additionalContext; at Stop, a block whose reason is the batch, once *)
(*    per turn: not when the CLI is already continuing for a Stop hook);   *)
(*  - at SessionStart, UserPromptSubmit and Stop, asynchronously, a        *)
(*    watcher (asyncRewake) that waits on the inbox and, when a message    *)
(*    is queued that no batch holds, exits 2, which wakes an idle CLI: its *)
(*    turn then ends and the Stop reader gives the batch.                  *)
(*                                                                         *)
(* Read is ack, as for a drainer, but a hook sees no echo of what it gave: *)
(* the next reader hook of the same CLI process is the read, since the     *)
(* CLI runs the next hook only after its model ran with what the last one  *)
(* gave. So a batch is recorded (the hook record: its names and the CLI    *)
(* process, here `epoch`) and in the mark, and it is deleted by the next   *)
(* reader of the same process (Confirm). A CLI that exits first leaves     *)
(* the batch queued and in the mark: the next reader, a hook of a new      *)
(* process or a drainer after the mode changed, gives it again as one that *)
(* may repeat.                                                             *)
(*                                                                         *)
(* Sends are atomic here (their steps are foreman_inbox.tla's); a send or  *)
(* a sweep that finds the session lock free while messages wait starts a   *)
(* drainer (DrainStart) only while the session is headless: in             *)
(* interactive mode none starts (foreman_session.kick). The mode changes   *)
(* by russ's procedure: interactive only while no drainer holds the lock   *)
(* and the session is closed, headless only once the session is closed.    *)
(* He goes live finitely often (at most MaxOpens times): a mode flipped    *)
(* forever would starve both readers.                                      *)
(*                                                                         *)
(* After a send to an interactive session the sender reports who reads it  *)
(* (tell.reach, Report): "woken" while a watcher waits, "turn" while the   *)
(* last wake was for the CLI process that still runs (its turn's Stop      *)
(* reader reads), else "nobody" (tell exits 4). The probe takes no lock    *)
(* (F_OFD_GETLK), so it is one step; ReportTrue says it never names a      *)
(* reader that is not there.                                               *)
(*                                                                         *)
(* Bugs: "ackOnDeliver", the hook deletes a batch when it gives it;        *)
(* "noEpoch", a hook confirms a batch a CLI process that ended was given;  *)
(* "noLock", the hook reads without the session lock and russ goes live    *)
(* while a drainer reads; "noWatch", no watcher; "probeLock", the sender's *)
(* probe takes the watcher's lock for a while (flock), and a watcher that  *)
(* starts meanwhile leaves at once; "staleFired", a watcher that starts    *)
(* leaves the last wake's record in place.                                 *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets
CONSTANTS
    N,           \* messages sent, named 1..N in the order of their links
    MaxCrashes,  \* drainers that die
    MaxCloses,   \* live sessions that exit, at any step
    MaxOpens,    \* live sessions russ opens (each a new CLI process),
                 \* and times he sets the session interactive
    Expiry,      \* TRUE: a watcher may end with no message (its timeout)
    Bug
ASSUME Bug \in {"none", "ackOnDeliver", "noEpoch", "noLock", "noWatch",
                "probeLock", "staleFired"}

VARIABLES
    sent,       \* the messages linked so far: 1..sent
    inbox,      \* the names in the inbox directory
    mark,       \* the mark file: names a reader gave and has not deleted
    got,        \* what the coordinator read, in order: <<name, tagged>>
    mode,       \* "headless" or "interactive"
    lock,       \* a drainer holds the session lock
    dpc,        \* the drainer: "off", "list", "read", "ack", "release"
    dbatch,     \* its listing
    dtags,      \* the names of it the old mark held
    cli,        \* the live session: "closed", "idle" or "busy" (in a turn)
    epoch,      \* the CLI process: 1 more at each open, 0 before any
    handed,     \* what a hook gave the CLI that its model has not yet read
    hb,         \* the hook record: [names, epoch] of the batch last given
    active,     \* the CLI continues for a Stop hook (stop_hook_active)
    watch,      \* a watcher waits
    fired,      \* the CLI process the last wake was for (STATE.watch.fired),
                \* 0 for none
    crashes, closes,
    lives,      \* times russ set the session interactive
    told,       \* the sender's last report: "none", "woken", "turn", "nobody"
    probing     \* probeLock: a sender's probe holds the watcher's lock

vars == <<sent, inbox, mark, got, mode, lock, dpc, dbatch, dtags, cli, epoch,
          handed, hb, active, watch, fired, crashes, closes, lives, told,
          probing>>
drainVars == <<lock, dpc, dbatch, dtags, crashes>>
liveVars == <<cli, epoch, handed, hb, active, watch, fired, closes, lives>>
tellVars == <<told, probing>>

Names == 1..N
\* The names of S in order, each tagged when it is in T.
Ordered(S) == [i \in 1..Cardinality(S) |->
                  CHOOSE x \in S : Cardinality({y \in S : y < x}) = i - 1]
Tagged(S, T) == [i \in 1..Cardinality(S) |->
                    <<Ordered(S)[i], Ordered(S)[i] \in T>>]
ReadNames == {got[i][1] : i \in DOMAIN got}
HandedNames == {handed[i][1] : i \in DOMAIN handed}

Init ==
    /\ sent = 0 /\ inbox = {} /\ mark = {} /\ got = <<>>
    /\ mode = "headless" /\ lock = FALSE /\ dpc = "off"
    /\ dbatch = {} /\ dtags = {}
    /\ cli = "closed" /\ epoch = 0 /\ handed = <<>>
    /\ hb = [names |-> {}, epoch |-> 0] /\ active = FALSE /\ watch = FALSE
    /\ fired = 0 /\ crashes = 0 /\ closes = 0 /\ lives = 0
    /\ told = "none" /\ probing = FALSE

(* A send links the next name. *)
Send ==
    /\ sent < N
    /\ sent' = sent + 1 /\ inbox' = inbox \cup {sent + 1}
    /\ UNCHANGED <<mark, got, mode, drainVars, liveVars, tellVars>>

(***************************************************************************)
(* The drainer, as foreman_inbox.tla's, with its check of the mode before  *)
(* each batch (foreman_session.drain_held).                                *)
(***************************************************************************)
DrainStart ==
    /\ mode = "headless" /\ ~lock /\ dpc = "off" /\ inbox # {}
    /\ lock' = TRUE /\ dpc' = "list"
    /\ UNCHANGED <<sent, inbox, mark, got, mode, dbatch, dtags, crashes,
                   liveVars, tellVars>>

DList ==
    /\ dpc = "list"
    /\ IF inbox = {} \/ mode = "interactive"
       THEN dpc' = "release" /\ UNCHANGED <<mark, dbatch, dtags>>
       ELSE /\ dbatch' = inbox /\ dtags' = inbox \cap mark
            /\ mark' = inbox /\ dpc' = "read"
    /\ UNCHANGED <<sent, inbox, got, mode, lock, crashes, liveVars, tellVars>>

DRead ==
    /\ dpc = "read"
    /\ got' = got \o Tagged(dbatch, dtags)
    /\ dpc' = "ack"
    /\ UNCHANGED <<sent, inbox, mark, mode, lock, dbatch, dtags, crashes,
                   liveVars, tellVars>>

DAck ==
    /\ dpc = "ack"
    /\ inbox' = inbox \ dbatch /\ mark' = {} /\ dpc' = "list"
    /\ UNCHANGED <<sent, got, mode, lock, dbatch, dtags, crashes, liveVars,
                   tellVars>>

DRelease ==
    /\ dpc = "release"
    /\ lock' = FALSE /\ dpc' = "off"
    /\ UNCHANGED <<sent, inbox, mark, got, mode, dbatch, dtags, crashes,
                   liveVars, tellVars>>

DCrash ==
    /\ dpc # "off" /\ crashes < MaxCrashes
    /\ lock' = FALSE /\ dpc' = "off" /\ crashes' = crashes + 1
    /\ UNCHANGED <<sent, inbox, mark, got, mode, dbatch, dtags, liveVars,
                   tellVars>>

DrainStep == DrainStart \/ DList \/ DRead \/ DAck \/ DRelease

(***************************************************************************)
(* The mode, by russ's procedure (tools/agents/README.md, "Foreman         *)
(* sessions"). noLock: russ goes live while a drainer holds the lock.      *)
(***************************************************************************)
GoLive ==
    /\ mode = "headless" /\ cli = "closed" /\ lives < MaxOpens
    /\ ~lock \/ Bug = "noLock"
    /\ mode' = "interactive" /\ lives' = lives + 1
    /\ UNCHANGED <<sent, inbox, mark, got, drainVars, cli, epoch, handed,
                   hb, active, watch, fired, closes, tellVars>>

GoHeadless ==
    /\ mode = "interactive" /\ cli = "closed"
    /\ mode' = "headless"
    /\ UNCHANGED <<sent, inbox, mark, got, drainVars, liveVars, tellVars>>

(***************************************************************************)
(* A watcher starts (at SessionStart, UserPromptSubmit and Stop). It holds *)
(* STATE.watch, or leaves at once: noWatch, none runs; probeLock, a        *)
(* sender's probe holds the lock. A watcher that runs removes the last     *)
(* wake's record (staleFired: it does not), since that wake was served:    *)
(* its turn's Stop hook ran, or no watcher could start.                    *)
(***************************************************************************)
WatchStarts == Bug # "noWatch" /\ ~probing
StartWatch ==
    /\ watch' = WatchStarts
    /\ fired' = IF WatchStarts /\ Bug # "staleFired" THEN 0 ELSE fired

(* russ opens the live session: a new CLI process. Its SessionStart starts *)
(* a watcher.                                                              *)
Open ==
    /\ mode = "interactive" /\ cli = "closed" /\ epoch < MaxOpens
    /\ cli' = "idle" /\ epoch' = epoch + 1
    /\ StartWatch
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, handed, hb,
                   active, closes, lives, tellVars>>

(* The CLI exits (russ closes it, or it dies) at any step: what a hook     *)
(* gave and its model did not read is gone with it, and so is its watcher. *)
Close ==
    /\ cli # "closed" /\ closes < MaxCloses
    /\ cli' = "closed" /\ handed' = <<>> /\ active' = FALSE
    /\ watch' = FALSE /\ closes' = closes + 1
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, epoch, hb,
                   fired, lives, tellVars>>

(***************************************************************************)
(* The reader hook. It runs only with the session lock free (noLock: at    *)
(* any time); with the lock held it gives nothing.                         *)
(***************************************************************************)
CanRead == ~lock \/ Bug = "noLock"
\* The batch the last reader of this CLI process gave: its model has read it.
Confirmable == IF hb.epoch = epoch \/ Bug = "noEpoch" THEN hb.names ELSE {}
Left == inbox \ Confirmable
MarkLeft == mark \ Confirmable
\* The messages no batch of this process holds: what wakes a watcher.
Pending == inbox \ (IF hb.epoch = epoch THEN hb.names ELSE {})

\* Confirm, then give every message left (when `give` holds), or only
\* confirm. ackOnDeliver: delete the batch as it is given.
Reader(give) ==
    IF ~CanRead
    THEN UNCHANGED <<inbox, mark, handed, hb>>
    ELSE IF give /\ Left # {}
    THEN /\ handed' = Tagged(Left, MarkLeft)
         /\ IF Bug = "ackOnDeliver"
            THEN /\ inbox' = {} /\ mark' = {}
                 /\ hb' = [names |-> {}, epoch |-> 0]
            ELSE /\ inbox' = Left /\ mark' = Left
                 /\ hb' = [names |-> Left, epoch |-> epoch]
    ELSE /\ inbox' = Left /\ mark' = MarkLeft /\ UNCHANGED handed
         /\ hb' = IF Confirmable # {} THEN [names |-> {}, epoch |-> 0]
                  ELSE hb

\* russ types: the turn starts with what the reader gives; a watcher starts.
Prompt ==
    /\ cli = "idle"
    /\ Reader(TRUE)
    /\ cli' = "busy" /\ active' = FALSE /\ StartWatch
    /\ UNCHANGED <<sent, got, mode, drainVars, epoch, closes, lives,
                   tellVars>>

\* The model runs with what the hook gave.
ModelRead ==
    /\ cli = "busy" /\ handed # <<>>
    /\ got' = got \o handed /\ handed' = <<>>
    /\ UNCHANGED <<sent, inbox, mark, mode, drainVars, cli, epoch, hb,
                   active, watch, fired, closes, lives, tellVars>>

\* The turn would end. The reader confirms; if messages are left and the
\* CLI is not already continuing for a Stop hook, it blocks with them and
\* the turn goes on; else the turn ends and a watcher starts.
Stop ==
    /\ cli = "busy" /\ handed = <<>>
    /\ IF ~active /\ CanRead /\ Left # {}
       THEN /\ Reader(TRUE)
            /\ active' = TRUE /\ UNCHANGED <<cli, watch, fired>>
       ELSE /\ Reader(FALSE)
            /\ cli' = "idle" /\ active' = FALSE
            /\ StartWatch
    /\ UNCHANGED <<sent, got, mode, drainVars, epoch, closes, lives,
                   tellVars>>

\* The watcher sees a message no batch holds, records the wake for its CLI
\* process and exits 2: an idle CLI wakes into a turn of its own; a busy one
\* is only told (its Stop reads).
Wake ==
    /\ watch /\ cli # "closed" /\ Pending # {}
    /\ watch' = FALSE /\ fired' = epoch
    /\ cli' = "busy"
    /\ active' = IF cli = "idle" THEN FALSE ELSE active
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, epoch, handed,
                   hb, closes, lives, tellVars>>

\* A watcher reaches its timeout with nothing to wake for.
Expire ==
    /\ Expiry /\ watch /\ watch' = FALSE
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, cli, epoch,
                   handed, hb, active, fired, closes, lives, tellVars>>

(***************************************************************************)
(* The sender's report after a send to an interactive session              *)
(* (tell.reach). Told is what it reports from what it sees: a watcher, or  *)
(* a wake recorded for the CLI process that still runs.                    *)
(***************************************************************************)
Told == IF watch THEN "woken"
        ELSE IF fired # 0 /\ fired = epoch /\ cli # "closed" THEN "turn"
        ELSE "nobody"

\* The probe takes no lock: one step. probeLock: when it finds no watcher,
\* it holds the lock until ProbeEnd.
Report ==
    /\ mode = "interactive" /\ ~probing
    /\ IF Bug = "probeLock" /\ ~watch
       THEN probing' = TRUE /\ UNCHANGED told
       ELSE told' = Told /\ UNCHANGED probing
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, liveVars>>

ProbeEnd ==
    /\ probing
    /\ probing' = FALSE /\ told' = Told
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, liveVars>>

LiveStep == Prompt \/ ModelRead \/ Stop \/ Wake
Next ==
    \/ Send \/ DrainStep \/ DCrash
    \/ GoLive \/ GoHeadless \/ Open \/ Close \/ LiveStep \/ Expire
    \/ Report \/ ProbeEnd
Spec == Init /\ [][Next]_vars
\* Senders, drainers, the model and a watcher take their steps; a turn ends;
\* a probe ends. A closed session is opened again or set headless (russ's
\* procedure); russ need never type (Prompt has no fairness), nor go live,
\* and no sender need look (Report has none).
FairSpec ==
    /\ Spec
    /\ WF_vars(Send) /\ WF_vars(DrainStep)
    /\ WF_vars(ModelRead) /\ WF_vars(Stop) /\ WF_vars(Wake)
    /\ WF_vars(Open \/ GoHeadless) /\ WF_vars(ProbeEnd)

(***************************************************************************)
(* Properties.                                                             *)
(***************************************************************************)
TypeOK ==
    /\ sent \in 0..N /\ inbox \subseteq Names /\ mark \subseteq Names
    /\ got \in Seq(Names \X BOOLEAN)
    /\ mode \in {"headless", "interactive"} /\ lock \in BOOLEAN
    /\ dpc \in {"off", "list", "read", "ack", "release"}
    /\ dbatch \subseteq Names /\ dtags \subseteq Names
    /\ cli \in {"closed", "idle", "busy"} /\ epoch \in 0..MaxOpens
    /\ handed \in Seq(Names \X BOOLEAN)
    /\ hb \in [names : SUBSET Names, epoch : 0..MaxOpens]
    /\ active \in BOOLEAN /\ watch \in BOOLEAN /\ fired \in 0..MaxOpens
    /\ crashes \in 0..MaxCrashes /\ closes \in 0..MaxCloses
    /\ lives \in 0..MaxOpens
    /\ told \in {"none", "woken", "turn", "nobody"} /\ probing \in BOOLEAN
\* No loss: a sent message is queued or read.
NoLoss == \A n \in 1..sent : n \in inbox \/ n \in ReadNames
\* A message read twice is read the second time as one that may repeat.
DuplicatesMarked == \A i, j \in DOMAIN got :
                        i < j /\ got[i][1] = got[j][1] => got[j][2]
\* The two readers never hold one message at once: a drainer's batch
\* between its listing and its ack is given to no live CLI.
OneReader == dpc \in {"read", "ack"} => dbatch \cap HandedNames = {}
\* No drainer reads while the session is interactive and open.
NoTurnBesideLive == cli # "closed" => dpc # "read"
\* The sender never names a reader that is not there: when it reports
\* "woken" or "turn", a watcher waits (and wakes the CLI, Wake) or the CLI
\* is in a turn (whose Stop reader reads). It reports at once, or at the end
\* of a probe that holds the lock (probeLock).
ReportTrue ==
    [][(Report \/ ProbeEnd) /\ told' \in {"woken", "turn"} =>
           watch \/ cli = "busy"]_vars
\* Every message sent is read, whatever the mode changes.
EveryMessageRead == \A n \in Names : (n <= sent) ~> (n \in ReadNames)
\* A witness: no message is ever read again; its test expects TLC to find
\* one that is (a CLI that exits before its model reads, then a new one).
ReachRedelivered == ~\E i, j \in DOMAIN got :
                        i < j /\ got[i][1] = got[j][1]
\* A witness: a Stop hook never gives a batch; its test expects TLC to find
\* one that does (a message queued during a turn, or the watcher's wake).
ReachStopGives == ~(cli = "busy" /\ handed # <<>> /\ active)
\* A witness: the sender never reports "turn"; its test expects TLC to find
\* a report that does (a wake whose turn has not ended).
ReachToldTurn == told # "turn"
=============================================================================
