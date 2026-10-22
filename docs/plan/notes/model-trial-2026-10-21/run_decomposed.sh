#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Runs every decomposed trial prompt (no tools needed) on each model, one
# opencode run per prompt, from an empty directory so no repository
# instructions load. Usage: run_decomposed.sh OUTDIR MODEL...
set -u
out=$1
shift
kit=/tmp/opencode/model-trial
work=/tmp/opencode/dec-empty
mkdir -p "$work"
for model in "$@"; do
  (
    tag=${model//\//_}
    tag=${tag//#/_}
    for set in t1a-d t1b-d t2-d t5-d; do
      mkdir -p "$out/$set/$tag"
      for prompt in "$kit/$set"/*.prompt.md; do
        n=$(basename "$prompt" .prompt.md)
        dest="$out/$set/$tag/$n.out"
        [[ -s $dest ]] && continue
        if [[ $model == opencode/* && -e $out/STOP-free ]]; then
          echo "skipped: $(cat "$out/STOP-free")" >"$out/$tag.stopped"
          exit 0
        fi
        (cd "$work" && timeout 600 opencode run --model "$model" \
            "$(cat "$prompt")" </dev/null >"$dest.tmp" 2>"$dest.err")
        status=$?
        echo "exit=$status" >>"$dest.err"
        if (( status != 0 )); then
          # A failed run is not an answer: keep only its stderr.
          rm -f "$dest.tmp"
          if grep -q -i 'usage limit\|free messages' "$dest.err"; then
            # The free-model cap is account-wide: stop every free model.
            echo "free usage limit at $set/$n on $model" >"$out/STOP-free"
          fi
          echo "stopped at $set/$n, exit $status (see $dest.err)" \
              >"$out/$tag.stopped"
          exit 0
        fi
        mv "$dest.tmp" "$dest"
      done
    done
    echo done >"$out/$tag.done"
  ) &
done
wait
