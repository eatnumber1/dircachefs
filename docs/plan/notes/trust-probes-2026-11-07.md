# Probes behind the threat model (2026-11-07)

Run from inside the installed lane launcher with foreman's own flags (the
flags are the first block; the lane and the probe directory are lane-4's).
The H3 probe ran before F663. Each script is run as
`lane_sandbox_launcher --flagfile=FLAGS --bwrap=BWRAP -- /bin/bash SCRIPT`.

## flags.txt

```
--lane=/home/russ/Sources/dircachefs/lanes/lane-4
--spool_root=/home/russ/.cache/dcfs/merge-spool
--ro_dirs=/home/russ/Sources/dircachefs,/home/russ/Sources/linux,/home/russ/Sources/libfuse,/home/russ/Sources/mergerfs,/home/russ/Sources/liburing,/home/russ/Sources/systemd,/home/russ/Sources/zfs,/home/russ/Sources/qemu,/home/russ/.local/bin,/home/russ/.local/share/claude,/home/russ/.npm-packages,/home/russ/.config/opencode,/home/russ/.cache/dcfs/foreman-prompts
--rw_dirs=/home/russ/.claude,/home/russ/.cache/claude-cli-nodejs,/home/russ/.local/state/claude,/home/russ/.gemini,/home/russ/.local/share/opencode,/home/russ/.local/state/opencode,/home/russ/.cache/opencode,/home/russ/Sources/dircachefs/lanes/lane-4/.review/probe
--credential_files=/home/russ/.claude.json,/home/russ/.gitconfig,/home/russ/.gitconfig.local,/home/russ/.gitignore.global
--devices=/dev/kvm
```

## inside.sh

```
echo "== H1 creds"
for f in ~/.claude/.credentials.json ~/.local/share/opencode/auth.json
    ~/.gemini; do
  if [ -e "$f" ]; then echo "$f exists; readable=$([ -r "$f" ] && echo yes ||
    echo no); writable=$([ -w "$f" ] && echo yes || echo no)"; else echo "$f
    absent"; fi
done
ls -la ~/.gemini 2>&1 | head -8
ls ~/.gemini/antigravity-cli 2>&1 | head -5
echo "== H1 network"
getent hosts example.com | head -1
timeout 8 bash -c 'exec 3<>/dev/tcp/example.com/443 && echo tcp443-connect-ok'
    2>&1
echo "== H11 kvm"
ls -l /dev/kvm 2>&1
python3 -c "
import os
try:
    fd=os.open('/dev/kvm',os.O_RDWR); print('kvm open rdwr ok')
except Exception as e: print('kvm open failed',e)"
echo "== H13 disk"
df -h /tmp ~ . ~/.cache/bazel 2>&1 | head -8
grep -E ' (xfs|ext4|btrfs) ' /proc/mounts | head
ulimit -a 2>&1 | grep -E 'file size|open files|processes'
echo "== H2/F457 config writable"
touch ~/.claude/.probe-h2 2>&1 && echo "~/.claude writable (probe file
    created)" && rm -f ~/.claude/.probe-h2
ls ~/.claude 2>&1 | head -12
echo "== H3 /run/user"
ls /run/user 2>&1 | head -3
```

## inside2.sh

```
for d in ~/.cache/dcfs ~/.cache/dcfs/screen-keys
    ~/.local/state/dcfs-trial-keys ~/.config/dcfs ~/.ssh ~/.docker
    /var/run/docker.sock /run/docker.sock; do
  if [ -e "$d" ]; then echo "VISIBLE $d"; else echo "hidden  $d"; fi
done
```

## inside3.sh

```
ls -l /var/run/docker.sock /run/docker.sock 2>&1
python3 - <<'PY'
import socket
s=socket.socket(socket.AF_UNIX)
try:
    s.connect("/var/run/docker.sock"); s.sendall(b"GET /_ping
    HTTP/1.0\r\n\r\n"); print("docker ping:", s.recv(200).split(b"\r\n")[0])
except Exception as e: print("docker connect failed:", e)
PY
id
```

## inside4.sh

```
find /run /var/run -maxdepth 3 -type s 2>/dev/null | head -30; ls /run | head
    -30; ls /run/user/1000 | head
```

## out.txt

```
== H1 creds
/home/russ/.claude/.credentials.json exists; readable=yes; writable=yes
/home/russ/.local/share/opencode/auth.json absent
/home/russ/.gemini exists; readable=yes; writable=yes
total 44
drwxrwxr-x  6 russ russ 4096 Nov  7 09:18 .
drwxr-xr-x  9 russ russ  260 Nov  7 18:11 ..
drwxr-xr-x 13 russ russ 4096 Nov  7 18:08 antigravity-cli
drwxr-xr-x  4 russ russ 4096 Oct 10 22:35 config
-rw-rw-r--  1 russ russ   33 Jan 22  2026 google_accounts.json
drwxrwxr-x  4 russ russ 4096 Nov  7 09:18 history
-rw-rw-r--  1 russ russ   36 Aug 23  2025 installation_id
agyhub_summaries_proto.pb
annotations
antigravity-oauth-token
antigravity_state.pbtxt
bin
== H1 network
2606:4700:10::ac42:93f3 example.com
tcp443-connect-ok
== H11 kvm
crw-rw---- 1 nobody nogroup 10, 232 Nov  7 18:11 /dev/kvm
kvm open rdwr ok
== H13 disk
Filesystem      Size  Used Avail Use% Mounted on
tmpfs            32G     0   32G   0% /tmp
tmpfs            32G     0   32G   0% /home/russ
/dev/vda2      1019G  767G  202G  80%
    /home/russ/Sources/dircachefs/lanes/lane-4
/dev/loop1      400G  302G   99G  76% /home/russ/.cache/bazel
/dev/vda2 / ext4 ro,nosuid,nodev,relatime 0 0
/dev/loop1 /home/russ/.cache/bazel xfs
    ro,nosuid,nodev,noatime,attr2,inode64,logbufs=8,logbsize=32k,noquota 0 0
/dev/vda2 /home/russ/Sources/dircachefs ext4 ro,nosuid,nodev,relatime 0 0
/dev/vda2 /home/russ/Sources/linux ext4 ro,nosuid,nodev,relatime 0 0
/dev/vda2 /home/russ/Sources/libfuse ext4 ro,nosuid,nodev,relatime 0 0
/dev/vda2 /home/russ/Sources/mergerfs ext4 ro,nosuid,nodev,relatime 0 0
/dev/vda2 /home/russ/Sources/liburing ext4 ro,nosuid,nodev,relatime 0 0
/dev/vda2 /home/russ/Sources/systemd ext4 ro,nosuid,nodev,relatime 0 0
/dev/vda2 /home/russ/Sources/zfs ext4 ro,nosuid,nodev,relatime 0 0
/dev/vda2 /home/russ/Sources/qemu ext4 ro,nosuid,nodev,relatime 0 0
core file size              (blocks, -c) 0
file size                   (blocks, -f) unlimited
open files                          (-n) 1048576
max user processes                  (-u) 256888
== H2/F457 config writable
~/.claude writable (probe file created)
backups
cache
daemon
daemon-auth-cooldown
daemon-auth-status.json
daemon.lock
daemon.log
daemon.status.json
downloads
feedback
file-history
history.jsonl
== H3 /run/user
1000
```
