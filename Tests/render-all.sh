#!/bin/zsh
# Usage: render-all.sh <out dir> file...   Renders in 4 parallel app processes.
F="${0:h:h}/build/dd/Build/Products/Release/Swivy 3D.app/Contents/MacOS/Swivy"; O=$1; shift; mkdir -p "$O"
n=4; for i in {1..$n}; do
  part=(); for ((k=i; k<=$#; k+=n)); do part+=("${@[k]}"); done
  [[ -n $part ]] && "$F" --render "$O" $part 2>&1 | grep -E "load,|FAIL" &
done; wait
