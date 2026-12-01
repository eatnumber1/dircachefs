\* SPDX-License-Identifier: MIT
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
(* a sweep that finds the session lock free while messages wait starts a  *)
(* drainer (DrainStart), which reads nothing while the session is          *)
(* interactive. The mode changes by russ's procedure: interactive only    *)
(* while no drainer holds the lock and the session is closed, headless    *)
(* only once the session is closed. He goes live finitely often (at most  *)
(* MaxOpens times): a mode flipped forever would starve both readers.      *)
(*                                                                         *)
(* Bugs: "ackOnDeliver", the hook deletes a batch when it gives it;        *)
(* "noEpoch", a hook confirms a batch a CLI process that ended was given;  *)
(* "noLock", the hook reads without the session lock and russ goes live    *)
(* while a drainer reads; "noWatch", no watcher.                           *)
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
ASSUME Bug \in {"none", "ackOnDeliver", "noEpoch", "noLock", "noWatch"}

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
    crashes, closes,
    lives       \* times russ set the session interactive

vars == <<sent, inbox, mark, got, mode, lock, dpc, dbatch, dtags, cli, epoch,
          handed, hb, active, watch, crashes, closes, lives>>
drainVars == <<lock, dpc, dbatch, dtags, crashes>>
liveVars == <<cli, epoch, handed, hb, active, watch, closes, lives>>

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
    /\ crashes = 0 /\ closes = 0 /\ lives = 0

(* A send links the next name. *)
Send ==
    /\ sent < N
    /\ sent' = sent + 1 /\ inbox' = inbox \cup {sent + 1}
    /\ UNCHANGED <<mark, got, mode, drainVars, liveVars>>

(***************************************************************************)
(* The drainer, as foreman_inbox.tla's, with its check of the mode before  *)
(* each batch (foreman_session.drain_held).                                *)
(***************************************************************************)
DrainStart ==
    /\ mode = "headless" /\ ~lock /\ dpc = "off" /\ inbox # {}
    /\ lock' = TRUE /\ dpc' = "list"
    /\ UNCHANGED <<sent, inbox, mark, got, mode, dbatch, dtags, crashes,
                   liveVars>>

DList ==
    /\ dpc = "list"
    /\ IF inbox = {} \/ mode = "interactive"
       THEN dpc' = "release" /\ UNCHANGED <<mark, dbatch, dtags>>
       ELSE /\ dbatch' = inbox /\ dtags' = inbox \cap mark
            /\ mark' = inbox /\ dpc' = "read"
    /\ UNCHANGED <<sent, inbox, got, mode, lock, crashes, liveVars>>

DRead ==
    /\ dpc = "read"
    /\ got' = got \o Tagged(dbatch, dtags)
    /\ dpc' = "ack"
    /\ UNCHANGED <<sent, inbox, mark, mode, lock, dbatch, dtags, crashes,
                   liveVars>>

DAck ==
    /\ dpc = "ack"
    /\ inbox' = inbox \ dbatch /\ mark' = {} /\ dpc' = "list"
    /\ UNCHANGED <<sent, got, mode, lock, dbatch, dtags, crashes, liveVars>>

DRelease ==
    /\ dpc = "release"
    /\ lock' = FALSE /\ dpc' = "off"
    /\ UNCHANGED <<sent, inbox, mark, got, mode, dbatch, dtags, crashes,
                   liveVars>>

DCrash ==
    /\ dpc # "off" /\ crashes < MaxCrashes
    /\ lock' = FALSE /\ dpc' = "off" /\ crashes' = crashes + 1
    /\ UNCHANGED <<sent, inbox, mark, got, mode, dbatch, dtags, liveVars>>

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
                   hb, active, watch, closes>>

GoHeadless ==
    /\ mode = "interactive" /\ cli = "closed"
    /\ mode' = "headless"
    /\ UNCHANGED <<sent, inbox, mark, got, drainVars, liveVars>>

(* russ opens the live session: a new CLI process. Its SessionStart starts *)
(* a watcher.                                                              *)
Open ==
    /\ mode = "interactive" /\ cli = "closed" /\ epoch < MaxOpens
    /\ cli' = "idle" /\ epoch' = epoch + 1
    /\ watch' = (Bug # "noWatch")
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, handed, hb,
                   active, closes, lives>>

(* The CLI exits (russ closes it, or it dies) at any step: what a hook     *)
(* gave and its model did not read is gone with it, and so is its watcher. *)
Close ==
    /\ cli # "closed" /\ closes < MaxCloses
    /\ cli' = "closed" /\ handed' = <<>> /\ active' = FALSE
    /\ watch' = FALSE /\ closes' = closes + 1
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, epoch, hb, lives>>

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
    /\ cli' = "busy" /\ active' = FALSE /\ watch' = (Bug # "noWatch")
    /\ UNCHANGED <<sent, got, mode, drainVars, epoch, closes, lives>>

\* The model runs with what the hook gave.
ModelRead ==
    /\ cli = "busy" /\ handed # <<>>
    /\ got' = got \o handed /\ handed' = <<>>
    /\ UNCHANGED <<sent, inbox, mark, mode, drainVars, cli, epoch, hb,
                   active, watch, closes, lives>>

\* The turn would end. The reader confirms; if messages are left and the
\* CLI is not already continuing for a Stop hook, it blocks with them and
\* the turn goes on; else the turn ends and a watcher starts.
Stop ==
    /\ cli = "busy" /\ handed = <<>>
    /\ IF ~active /\ CanRead /\ Left # {}
       THEN /\ Reader(TRUE)
            /\ active' = TRUE /\ UNCHANGED <<cli, watch>>
       ELSE /\ Reader(FALSE)
            /\ cli' = "idle" /\ active' = FALSE
            /\ watch' = (Bug # "noWatch")
    /\ UNCHANGED <<sent, got, mode, drainVars, epoch, closes, lives>>

\* The watcher sees a message no batch holds and exits 2: an idle CLI
\* wakes into a turn of its own; a busy one is only told (its Stop reads).
Wake ==
    /\ watch /\ cli # "closed" /\ Pending # {}
    /\ watch' = FALSE
    /\ cli' = "busy"
    /\ active' = IF cli = "idle" THEN FALSE ELSE active
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, epoch, handed,
                   hb, closes, lives>>

\* A watcher reaches its timeout with nothing to wake for.
Expire ==
    /\ Expiry /\ watch /\ watch' = FALSE
    /\ UNCHANGED <<sent, inbox, mark, got, mode, drainVars, cli, epoch,
                   handed, hb, active, closes, lives>>

LiveStep == Prompt \/ ModelRead \/ Stop \/ Wake
Next ==
    \/ Send \/ DrainStep \/ DCrash
    \/ GoLive \/ GoHeadless \/ Open \/ Close \/ LiveStep \/ Expire
Spec == Init /\ [][Next]_vars
\* Senders, drainers, the model and a watcher take their steps; a turn ends.
\* A closed session is opened again or set headless (russ's procedure); russ
\* need never type (Prompt has no fairness), nor go live.
FairSpec ==
    /\ Spec
    /\ WF_vars(Send) /\ WF_vars(DrainStep)
    /\ WF_vars(ModelRead) /\ WF_vars(Stop) /\ WF_vars(Wake)
    /\ WF_vars(Open \/ GoHeadless)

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
    /\ active \in BOOLEAN /\ watch \in BOOLEAN
    /\ crashes \in 0..MaxCrashes /\ closes \in 0..MaxCloses
    /\ lives \in 0..MaxOpens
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
\* Every message sent is read, whatever the mode changes.
EveryMessageRead == \A n \in Names : (n <= sent) ~> (n \in ReadNames)
\* A witness: no message is ever read again; its test expects TLC to find
\* one that is (a CLI that exits before its model reads, then a new one).
ReachRedelivered == ~\E i, j \in DOMAIN got :
                        i < j /\ got[i][1] = got[j][1]
\* A witness: a Stop hook never gives a batch; its test expects TLC to find
\* one that does (a message queued during a turn, or the watcher's wake).
ReachStopGives == ~(cli = "busy" /\ handed # <<>> /\ active)
=============================================================================
