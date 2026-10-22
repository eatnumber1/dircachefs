#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Runs the full-brief agentic trial tasks (T2, T4a, T4b) on each model,
# each in its own worktree of lane-1, through opencode run.
# Usage: run_agentic.sh OUTDIR MODEL...
set -u
out=$1
shift
kit=/tmp/opencode/model-trial
lane=$HOME/Sources/dircachefs-lanes/lane-1
declare -A base=([t2]=e3cf7fa15e795e950682a8e7077b1764a940a561
                 [t4a]=49fd8264)
for model in "$@"; do
  (
    tag=${model//\//_}
    tag=${tag//#/_}
    mkdir -p "$out/$tag"
    for task in t2 t4a t4b; do
      dest="$out/$tag/$task.out"
      [[ -s $dest ]] && continue
      if [[ $task == t4b ]]; then
        wt=/tmp/opencode/dec-empty
        prompt=$(cat "$kit/$task.prompt.md")
      else
        wt=$kit/wt/$task-$tag
        [[ -d $wt ]] || git -C "$lane" worktree add -q --detach "$wt" \
            "${base[$task]}"
        prompt=$(sed "s|{WORKTREE}|$wt|g" "$kit/$task.prompt.md")
      fi
      if [[ $model == opencode/* && -e $out/STOP-free ]]; then
        echo "skipped: $(cat "$out/STOP-free")" >"$out/$tag.stopped"
        exit 0
      fi
      (cd "$wt" && timeout 1800 opencode run --auto --model "$model" \
          "$prompt" </dev/null >"$dest.tmp" 2>"$dest.err")
      status=$?
      echo "exit=$status" >>"$dest.err"
      if (( status != 0 )); then
        # A failed run is not an answer: keep only its stderr.
        rm -f "$dest.tmp"
        if grep -q -i 'usage limit\|free messages' "$dest.err"; then
          # The free-model cap is account-wide: stop every free model.
          echo "free usage limit at $task on $model" >"$out/STOP-free"
        fi
        echo "stopped at $task, exit $status (see $dest.err)" \
            >"$out/$tag.stopped"
        exit 0
      fi
      mv "$dest.tmp" "$dest"
    done
    echo done >"$out/$tag.done"
  ) &
done
wait
