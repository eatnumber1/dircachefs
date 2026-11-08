echo "== H1 creds"
for f in ~/.claude/.credentials.json ~/.local/share/opencode/auth.json ~/.gemini; do
  if [ -e "$f" ]; then echo "$f exists; readable=$([ -r "$f" ] && echo yes || echo no); writable=$([ -w "$f" ] && echo yes || echo no)"; else echo "$f absent"; fi
done
ls -la ~/.gemini 2>&1 | head -8
ls ~/.gemini/antigravity-cli 2>&1 | head -5
echo "== H1 network"
getent hosts example.com | head -1
timeout 8 bash -c 'exec 3<>/dev/tcp/example.com/443 && echo tcp443-connect-ok' 2>&1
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
touch ~/.claude/.probe-h2 2>&1 && echo "~/.claude writable (probe file created)" && rm -f ~/.claude/.probe-h2
ls ~/.claude 2>&1 | head -12
echo "== H3 /run/user"
ls /run/user 2>&1 | head -3
