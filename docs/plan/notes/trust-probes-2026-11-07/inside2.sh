for d in ~/.cache/dcfs ~/.cache/dcfs/screen-keys ~/.local/state/dcfs-trial-keys ~/.config/dcfs ~/.ssh ~/.docker /var/run/docker.sock /run/docker.sock; do
  if [ -e "$d" ]; then echo "VISIBLE $d"; else echo "hidden  $d"; fi
done
