<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# NFS as a source

**This is not supported yet:** dcfs refuses to start on an NFS (or other
network) backing. This page says what the planned support will require and how
it will differ from the NFS mount. Exporting a dcfs mount over NFS works today:
see [the manual](manual.md#exporting-over-nfs).

## The lines in /etc/fstab

```text
# SOURCE        MOUNTPOINT    TYPE  OPTIONS                                                                                                                          DUMP PASS
nas:/export     /srv/raw/nas  nfs   vers=4.2,_netdev,nofail                                                                                                          0 0
/srv/raw/nas    /srv/nas      dcfs  nofail,_netdev,x-systemd.after=network-online.target,x-systemd.requires-mounts-for=/srv/raw/nas,cache_db=/var/lib/dcfs/nas.db    0 0
```

Network backings need `_netdev`: systemd does
not know that a `dcfs` mount of an NFS export is a network mount: `_netdev`
makes it wait for the network and keeps it out of local-fs.target.
`x-systemd.after` says the order once more, because systemd (257.13, for one)
can forget the one of `_netdev` during a shutdown, which then never ends. Add
`nofail` to a mount the machine can boot without, and `noauto` to one that
should not mount at boot.

## What the server and the client need

What NFS will require of the server: **each export has an fsid of its own**, one
that no other export has on any server this cache database is ever used with,
and that stays the same (`fsid=` in the export's options, or a filesystem with
a UUID; exports(5)). An NFS client is told nothing else that names a filesystem:
two exports with the same `fsid=` number look the same at their root, whatever
is on their disks. dcfs then compares change times before it uses a cache: a
start whose cache has no object with the change time SOURCE has for it is
refused, so a database pointed at the wrong server is found out. That is a
guard, not a replacement for the rule. It cannot tell an export from a
block-level copy of it, nor two exports of squashfs or erofs images that were
made alike (their change times are the images'), and on a server that keeps
change times coarsely (to the second, say) two different files can have the same
one by chance. None of these makes dcfs refuse a cache that is SOURCE's own.

Of this machine's NFS client it will require that it takes **no delegations of
directories** (Linux 7.3's does): with one the client can go on showing a
directory's old names after it has changed on the server, and dcfs would record
them. dcfs refuses to start unless
`/sys/module/nfsv4/parameters/directory_delegations` is `N` or does not exist.
Put `options nfsv4 directory_delegations=N` into a file in `/etc/modprobe.d` (or
`nfsv4.directory_delegations=N` on the kernel's command line) and leave it so
for as long as dcfs runs: turned on again meanwhile, dcfs may record old names.
On a running system write `N` to the parameter's file, then unmount every mount
of that export or of a directory in it, those in containers too, and mount
SOURCE again: such mounts share what the client knows, and it may be old
already. Where `/sys` is not mounted dcfs cannot ask, and refuses.

And it will require **mount options that make NFS most like a local
filesystem**. dcfs refuses to start on a mount with others, and says which one
to change:

- `vers=4.2` or `vers=4.1`: no NFSv3, no NFSv4.0.
- `hard` (the default), not `soft` or `softerr`: with these a request fails when
  the server does not answer in time, and the server may still carry it out
  later.
- no `softreval`: with it the client shows what it knew before while the server
  does not answer, and dcfs would record that.
- `fatal_neterrors=none` (Linux 6.15 and later have the option, and it is the
  default but in a container): requests wait while the network is away. The
  first mount of a server in a network namespace sets this for all its mounts
  there, so each of them needs it.
- `sec=sys`: no Kerberos.

The other options that matter are yours to choose. `noac` and `sync` are not
needed, and cost a request for every look or write. A `remount` changes none of
the options above; unmount SOURCE and mount it anew.

The server must also take this machine's users for its own, by their numbers:
dcfs decides from its cache who may read, by the user's number. So the export
needs `no_root_squash` and no `all_squash` (dcfs refuses to start if it finds
root squashed), and
`/sys/module/nfs/parameters/nfs4_disable_idmapping` must be `Y`, which is the
default. A mount keeps what that file said when it was made: after a change,
unmount every mount of that export, those in containers too, and mount SOURCE
again. The server must take numbers as well, as Linux's does unless
`/sys/module/nfsd/parameters/nfs4_disable_idmapping` there says `N`: once it has
refused one, the client sends names. dcfs looks at the mount when it starts, and
refuses one that sends names. But it sees a server that refuses numbers only if
it has refused one on this mount already. Else the first change of an owner
finds it, and only the kernel's log says so ("does not accept raw uid/gids").

Three more needs of the export dcfs cannot check:

- `no_subtree_check`, the default of exports(5). With `subtree_check` a file's
  handle changes when it moves to another directory. Programs that have the file
  open may then get `ESTALE`, and dcfs may show wrong attributes of it.
- `sync`, the default too. With `async` a server that crashes can lose what it
  said was stored: delete the cache of dcfs then, which still knows it.
- Nothing else may change it: no other client, no program on the server. dcfs
  answers from its cache and does not hear of such a change.

## Who gets in

An NFSv4 server decides by the mode and its ACLs, which the
client shows as `system.nfs4_acl` without checking them. Through dcfs both the
kernel, by the mode and the ACL, and the server, asked as the user, have to say
yes to the file or directory itself before anybody reads, lists or changes it.
The server is asked at each open of a file; the NFS client remembers its answer
for each user, so it is one request for the first. A listing and the `user.*`
xattrs come from dcfs's cache with no question where the server's yes is sure:
for root, for the owner, and where the mode lets the group and everybody else
read alike (0755, 0644) and the ACL says no more. Elsewhere, for a user of a
directory of mode 0750 say, the server is asked, which may wake its disk and
waits while it is away, on a `hard` mount. The ACL is read with the names, and
with a file's `user.*` xattrs. Some differences are left:

- What the kernel answers without asking dcfs is this machine's answer: the
  walk along a path, `stat`, `access(2)`, `chdir(2)`, and the open of a device
  or a FIFO. **So a directory that the server closes to somebody does not close
  to them what is below it**, if they have the right here alone: by a
  capability such as `CAP_DAC_READ_SEARCH`, as the root of a container into
  which the owner's ids are mapped, or by a 17th group (NFS tells the server
  sixteen). They see the names and attributes in it, and can do there with each
  file and directory what its own mode and ACL give them on the server: read a
  file of mode 0644, write one of 0666, create files in a directory of 0777. A
  mode of 0600 or 0700 on the object itself closes it.
- The server is asked about the walk too where the mode and the ACL here do not
  say what they say there: in a directory whose ACL refuses somebody whom its
  mode lets in while the mode gives the group nothing, and one whose owner or
  group shows as `nobody` or `nogroup`, unless everybody may search it. Each
  step through such a directory is a request to dcfs. One who is refused may
  read "Cannot allocate memory" there instead of "Permission denied". A
  directory that becomes such a one while dcfs runs does not close the names in
  it that the kernel remembers already, until it forgets them. Writing 2 to
  `/proc/sys/vm/drop_caches` has it forget those that nobody uses.
- `getfacl` shows the ACL on dcfs, where the NFS mount says "not supported",
  and `cp -a` and `rsync -A` from dcfs carry it along. Setting a POSIX ACL
  fails with `EOPNOTSUPP`, as on the NFS mount; `system.nfs4_acl` can be set.
- `listxattr` of a file that one may not read fails with `EACCES` if it has
  `user.*` xattrs, and lists the others if it has none. The NFS mount does the
  first or the second by what it remembers of that user.
- A server may look up a user's groups itself (`mountd(8)`, `--manage-gids`).
  Through dcfs a group then counts only if this machine knows it too, as the
  kernel here checks by its own groups first. One who is in a group on the
  server alone is refused what the group may do, though the NFS mount lets
  them; and one who is in a group on this machine alone gets nothing by it, and
  is refused where the group may do less than everybody else (0604).
- After a set of `system.nfs4_acl` on a setuid or setgid file, or on one whose
  owner shows as `nobody`, `stat` may go on showing the mode from before it if
  the file had been open for writing: the NFS client does not ask for it, and
  dcfs keeps what it was told until the file changes again. If that mode gives
  the group nothing (0600), somebody whom the new ACL lets in is refused until
  then. A `chmod` by the owner to a mode that gives the group what the ACL gives
  (0640) ends it; a `chmod` to the mode that `stat` shows takes the new right
  away on the server. Nobody gets in whom the ACL refuses.
- For any other file dcfs has the client ask where the mode shown is not the one
  that the ACL makes: the rights of the owner and of the others, and for the
  group all that the ACL gives to any group or named user. It does so by a
  `chown` to the owner that the file has. If the file has a capability
  (`setcap(8)`) on the server, which the NFS mount does not show, that takes it
  away. On a Linux server this comes only after a program has had the file open
  for writing; one that makes the mode in another way may see it at each such
  set.
- A write to a setuid or setgid file whose owner shows as `nobody` and whose
  group as `nogroup` fails with `EPERM`: dcfs cannot take the bits from it
  without naming one of them to the server.
- A server other than Linux may have ACLs that a POSIX one cannot express:
  names that are no numbers, entries that deny one group what another gives,
  rights finer than read, write and execute. What is not certain is refused. A
  file with an ACL of more than 511 entries cannot be opened, except by its
  owner.
- With dcfs chrooted in a directory closed to others, a `truncate(2)` by a user
  who may not search it, and that user's question for `system.nfs4_acl`, fail
  with `EACCES` (see [Limitations](limitations.md), on the ACL of a FIFO).

The export needs `no_root_squash`: dcfs reads and records as root. The
default of exports(5), `root_squash`, refuses it the files and directories that
not everybody may read; then dcfs's log says so.

## Other differences from the NFS mount

**While the server is away, every request to dcfs waits**, also one that its
cache could answer. dcfs serves one request at a time, and on a `hard` mount the
one that asks the server waits without limit. `kill -9` does not end a program
that waits so, in `close(2)` for one; on the NFS mount itself it does. (What the
kernel knows without asking dcfs goes on.)

**A file lock taken through dcfs does not reach the server.** It holds between
the programs that use the dcfs mount, and no program on another machine sees it.
On the NFS mount itself the server knows of it. dcfs needs the export to itself
in any case.

**The access time of a file read through a mapping after its last close** is
not seen until the file is opened again: the server moves it when it sends the
pages, and no request tells dcfs. (A local filesystem moves it at the `mmap`.)

**`O_DIRECT` together with `O_APPEND`** fails with `EINVAL` at the open, as on
the NFS mount. But a program that has a file open with `O_APPEND` can turn on
`O_DIRECT` by `fcntl(2)` through dcfs, where the NFS mount refuses it with
`EINVAL`: the kernel does not ask dcfs. What it writes then is appended as it
should be.

**What other programs have waiting on the same NFS mount** is written out at a
sync point of dcfs that has a file in it: only a `syncfs(2)` of the whole mount
hears of every write that the server lost. Requests to dcfs that wait for that
sync point wait for the others' data too.

**A removed file that a program has open** stays readable and writable until its
last close, as on the NFS mount. The client keeps such a file under a `.nfs`
name, which programs see and which counts as a link; dcfs keeps it under a name
of its own, `.dcfs-removed-...`, shows that to nobody and does not count it, so
the link count of a file with no name left is 0, as on a local filesystem. Other
clients of the server do see the name. An `rmdir` of the directory succeeds,
too: the name moves to the directory above. dcfs opens files by name; the first
open after a restart, or of a file that the client has forgotten, is one more
request to the server. If the cache has no name for the file, as for one that an
NFS client of dcfs opens by its handle after its directory was forgotten, dcfs
opens it by handle too: then its removal ends it, and the program's next read
may fail with `ESTALE`, as on the NFS mount after an open by handle.

**An open that looks for the file's name can hold off Ctrl+C.** After dcfs was
killed, or could not write its cache, names are missing in the cache. The first
open of a file whose name is missing asks the server for the missing names until
it finds the file's, with a request for each. Every other request to dcfs waits
meanwhile. A signal that ends the program ends this before the next name, and
the open fails. One that the program handles, as Python and editors do with
Ctrl+C, does not: the open first finds the name, as the program could lose the
file without it. The request that dcfs is waiting for ends for no signal. If the
server does not answer, a killed program too waits until it does, without limit,
as with any request through dcfs; on the NFS mount itself a killed program ends
at once.

**A removed file that a program has by `O_PATH` alone** stays too, as on the NFS
mount. A `linkat(2)` of such a descriptor back to a name, which the NFS mount
allows, fails with `ENOENT`: the kernel refuses it before dcfs hears of it, as
the file has no link left. Of a removed directory it is `EPERM`, where the NFS
mount says `ESTALE`. (A removed working directory is `ESTALE` there too.)

**After dcfs was killed** in the middle of a change, the server may carry the
change out later, when dcfs runs again. dcfs can't know when, so it caches
nothing of what that change was about until this machine has booted: the file
and its directory (for a rename both directories), and files that were open for
writing. What is made in such a directory, or linked or moved into it, isn't
cached either. Each look at them asks the server, a listing of the directory
too. An NFS client of dcfs's own mount gets a very large listing of this kind
slowly: its server opens the directory again for each part, and each time dcfs
reads all the names from the start. The kernel then also asks dcfs, though not
the server, for each name of a path, in the whole mount. The log says at the
start how many objects these are, and names up to three. A clean stop of dcfs
leaves none, and starting dcfs again doesn't end it.

**After a kill, start dcfs once before you delete its cache.** The cache is what
tells the next start of the change. Without it dcfs may go on showing a name
that the server has taken away, until you delete the cache once more. For the
same reason, don't give this machine another hostname when it boots after a
kill: the server then takes it for another machine, and may still carry out the
old change.

## What the names of removed files cannot hide

dcfs removes a `.dcfs-removed-...` name once no program has the file. A few
cases differ from the NFS mount or from a local filesystem:

- **A file with two names.** A program opened `lib-1.so`, closed it and has it
  mapped; `lib.so` in another directory is a second name of the same file. If
  `lib-1.so` is removed and another file is renamed over `lib.so`, an `rmdir` of
  the directory of `lib.so` fails with `ENOTEMPTY` until the mapping ends.

- **A rename over such a name** takes two requests to the server where dcfs has
  opened the file by it. Between them other clients of the server do not see the
  name, though no program does so through dcfs. If dcfs is killed or the power
  fails there, the name is missing until dcfs starts again. Where no other name
  of the file is left and a program has it mapped, a power loss there, or a
  server that refuses the second request, loses the name for good, and the old
  file with its last user. The NFS mount does that too, to a file that a program
  opened by this name.

- **The times of a directory.** The server moves them when a hidden name goes,
  which can be long after the removal: at the program's close, or, after dcfs
  was killed, once its dead mount is gone. dcfs puts the modification time back;
  the change time stays moved. This holds for each directory that the file was
  removed from, and for the directory above one that was removed meanwhile. If
  dcfs is killed just then, or the server refuses, the modification time stays
  moved too.

- **An `rmdir` for which the server refuses to move the name** to the directory
  above fails with `ENOTEMPTY`, as on the NFS mount while a program has the
  file.

- **Space.** After dcfs was killed, a removed file takes its space until the
  dead mount is gone.

- **Names that stay.** If the server exports SOURCE with `subtree_check`, a
  file's handle depends on its directory, so a later run does not know a name
  that was moved to the directory above, and it stays there as an ordinary file.
  The names also stay, as ordinary files that programs see, if the cache
  database is deleted (below). You can remove them once no program has the
  files.

**Do not delete the cache of an NFS source after dcfs was killed.** Restart the
machine, and mount and unmount dcfs once more: that start finishes what the kill
cut off, and nothing else than the cache says what that is. If you delete the
cache before, a removed file that a program still had is an ordinary one from
then on, named `.dcfs-removed-...`. A file that was being replaced may have only
such a name, and none has the name that it had: rename it back. And until the
machine is restarted, `stat` may show a file that dcfs was changing as it was
before the change. (`fsck.dcfs -y` deletes a cache that is corrupt.)

**Do not delete the cache of an NFS source while NFS clients have dcfs's own
mount.** An NFS file handle has up to 128 bytes, which does not fit in the node
number and generation that FUSE hands on, so the cache can be the only place
that has it. Without the cache, the handles that those clients hold go stale
(`ESTALE`), and they have to mount again.

## Another export below SOURCE

Where the server has a filesystem of its own
below the export (`crossmnt`, `nohide`), an NFS client mounts it by itself when
somebody walks into its directory. Through dcfs that directory is a stub, as a
btrfs subvolume is: it is listed and can be `stat`ed (with the attributes the
listing read), and everything inside it fails with `ENOTSUP`. Mount the other
export over it, directly or as the SOURCE of a dcfs of its own, and name it in
`mountpoints` if it is in SOURCE's root.

What is exported below SOURCE must not change behind dcfs, as nothing else may:
**mount and export every filesystem below SOURCE on the server before it serves
SOURCE, and delete the cache database after a change of what is exported
there.** dcfs keeps what it found when it listed the directory above. An export
that comes later is not seen: the directory it covers was listed as an ordinary
one, and files made in it through dcfs land on the disk above, under the mount.
One that goes leaves its stub, which hides the directory that is there now. A
restart changes neither.
