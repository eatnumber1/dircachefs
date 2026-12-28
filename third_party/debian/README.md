# third_party/debian: guest images with more in them than Debian's packages

The Debian packages of the guests and of the host tools, their pins, and the
programs that make an image of them are bedrock's
(`@bedrock//third_party/debian`, its `README.md`: the snapshot, the package
sets, how an image is assembled, how the pin moves). bedrock's
`//third_party/debian:rootfs` is the plain image that most NFS tests use.

Here are the images with files of dcfs's own tests in them. `mkrootfs` makes
each, as root's files, from the same package files:

- `:rootfs_pynfs`: the pinned pynfs tree and its runner under `/opt/pynfs`
  (`@fsgauntlet//third_party/pynfs:README.md`).
- `:cloud_nfs`: the released Debian cloud image, with the NFS userland and
  btrfs-progs, and the programs of the systemd tests
  (`third_party/debian_cloud/README.md`).

`tools/sbom/debian_sources.tsv` must list every package that bedrock's sets
resolve to, so regenerate it when bedrock's snapshot moves
(`tools/sbom/README.md`).
