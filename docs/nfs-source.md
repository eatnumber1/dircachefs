<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# NFS as a source

**This is not supported yet:** dcfs refuses to start on an NFS (or other
network) backing. This page says what the planned support will require and how
it will differ from the NFS mount. Exporting a dcfs mount over NFS works today:
see [the manual](manual.md#exporting-over-nfs).

## The lines in /etc/fstab

```text
# SOURCE        MOUNTPOINT    TYPE  OPTIONS                                                                                       DUMP PASS
nas:/export     /srv/raw/nas  nfs   vers=4.2,_netdev,nofail                                                                       0 0
/srv/raw/nas    /srv/nas      dcfs  nofail,_netdev,x-systemd.requires-mounts-for=/srv/raw/nas,cache_db=/var/lib/dcfs/nas.db       0 0
```

Network backings need `_netdev`: systemd does
not know that a `dcfs` mount of an NFS export is a network mount: `_netdev`
makes it wait for the network and keeps it out of local-fs.target. Add `nofail`
to a mount the machine can boot without, and `noauto` to one that should not
mount at boot.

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
again.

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
- After a set of `system.nfs4_acl`, `stat` may go on showing the mode from
  before it if the file had been open for writing: the NFS client does not ask
  for it, and dcfs keeps what it was told until the file changes again. If that
  mode gives the group nothing (0600), somebody whom the new ACL lets in is
  refused until then. A `chmod` by the owner to a mode that gives the group
  what the ACL gives (0640) ends it; a `chmod` to the mode that `stat` shows
  takes the new right away on the server. Nobody gets in whom the ACL refuses.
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

**The access time of a file read through a mapping after its last close** is
not seen until the file is opened again: the server moves it when it sends the
pages, and no request tells dcfs. (A local filesystem moves it at the `mmap`.)

**A removed file that a program has open** stays readable and writable until its
last close, as on the NFS mount: the client renames it to a `.nfs` name on the
server, which counts as a link, and removes that at the close. dcfs opens files
by name for that; the first open after a restart, or of a file that the client
has forgotten, is one more request to the server. Of a file with several names
dcfs holds one, not always the one that the program opened: if the program's
goes and the other stays, there is no `.nfs` name, and the link count is one
lower than on the NFS mount. If the name that dcfs holds goes, in another
directory perhaps, the `.nfs` name is there, and an `rmdir` of that directory
fails with `ENOTEMPTY` until the program closes the file; on the NFS mount it
succeeds. If the cache has no name for the file, as for one that an NFS client
of dcfs opens by its handle after its directory was forgotten, dcfs opens it by
handle too: then its removal ends it, and the program's next read may fail with
`ESTALE`, as on the NFS mount after an open by handle.

**A removed file that a program has by `O_PATH` alone** answers `ESTALE`
through dcfs. The NFS client by itself keeps such a file, under a `.nfs` name,
until the last descriptor closes. FUSE tells dcfs of no `O_PATH` descriptor,
only that the kernel knows the file, which it does of every file whose name it
has looked up; if dcfs kept all of those, each ordinary `rm` would leave a
`.nfs` name for a while. (A removed working directory is `ESTALE` there too.) A
`linkat(2)` of such a descriptor back to a name, which the NFS mount allows,
fails with `ENOENT`: the kernel refuses it before dcfs hears of it, as the file
has no link left. Of a removed directory it is `EPERM`, where the NFS mount
says `ESTALE`.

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
