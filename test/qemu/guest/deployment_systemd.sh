#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# F1548: russ's file server booted under systemd, three times: a btrfs pool
# with a subvolume and a submount, dcfs over it, the two bound over their
# names, an NFS export of the dcfs mount, all from /etc/fstab. Thin glue: the
# C++ binary (guest/deployment_systemd.cc, laid into
# //third_party/debian:cloud_nfs) builds it in boot 1, checks it in every boot,
# and arranges the reboot in boot 2 to be a power cut.
exec /usr/local/bin/deployment_systemd
