# F818: the listing merge russ answered (2026-11-18)

The followups row `docs/plan/followups/F818.tsv` links here. This note
keeps the proposal russ ruled on and his words, both relayed to the F818
worker by the foreman Brooks in relay messages of 2026-11-18.

## russ's redirect from holds (2026-11-18)

> Check what the backing guarantees for listing consistency. I believe
> there is no guarantee that the returned listing contains in-progress
> modifications. We do need the cache to be correct, but that may mean we
> need to store the listing as multiple records so that the modification
> and the underlying listing can be inserted together. We have to worry
> about ordering (e.g. the operations must land in the cache in the order
> they happen on the backing, so a create then delete of the same record
> is correct).

## The proposal: the merge (report out5)

- **Per-name stamps** (`nseq`), set at a mutation's phase 1: each name of
  the directory the mutation names takes the new value of the fill clock.
- **The busy set** (`rdBusy`): a listing records which names had a
  mutation in flight when it read.
- **The commit test**: the listing records name x only if x is not in
  `rdBusy`, no mutation of x is in flight now, and x's stamp is no newer
  than the listing's snapshot.
- **Other rows stay** as they are; the directory D is marked complete.
- **The reply**: a readdir that still cannot be listed replies the listing
  it read.
- **Liveness** needs strong fairness: the cell
  `formal/limitations/merge_weak_fairness` shows a stream of listings
  starving a mutation's phase 3 under weak fairness.
- **Alternatives considered**:
  - stamps on the database's rows: rejected, since they survive crashes
    and blow up the model's state;
  - reading again until no mutation interferes: starves;
  - option (a), a listing that waits for the mutations of D and holds new
    ones back: defeats itself, as the limitation cells
    `listing_hold_defeated`, `blocker_hold_defeated` and
    `readdir_retry_defeated` showed (in the history at 26cee4bc7 and the
    commits beside it).

## russ's ruling (2026-11-18)

> I agree to the no-hold listing design. However when we do coroutines I
> want to reopen the topic of a FIFO queue for serializing mutations. We
> don't need to open that now, but I don't like the FIFO queue idea.
