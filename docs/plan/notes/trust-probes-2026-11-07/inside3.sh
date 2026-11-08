ls -l /var/run/docker.sock /run/docker.sock 2>&1
python3 - <<'PY'
import socket
s=socket.socket(socket.AF_UNIX)
try:
    s.connect("/var/run/docker.sock"); s.sendall(b"GET /_ping HTTP/1.0\r\n\r\n"); print("docker ping:", s.recv(200).split(b"\r\n")[0])
except Exception as e: print("docker connect failed:", e)
PY
id
