#!/bin/zsh
# Usage: run-files.sh <meshc> <out dir> file...   Prints time, size and stats per file.
H=$1; O=$2; shift 2
for f in "$@"; do
  e=${f:e:l}; case $e in stp) k=step;; igs) k=iges;; brp) k=brep;; glb) k=gltf;; *) k=$e;; esac
  o="$O/$(echo "$f" | md5).mesh"
  s=$(date +%s.%N 2>/dev/null); msg=$(/usr/bin/time -l "$H" $k "$f" "$o" 2>"$o.time" | grep error); 
  t=$(awk '/real/{print $1; exit}' "$o.time"); mem=$(awk '/maximum resident/{print int($1/1048576)}' "$o.time")
  j=$(head -c 4000000 "$o" 2>/dev/null | grep -aoE '"(original|triangles|points)":[a-z0-9]+' | grep -vE 'points":(true|false)' | tr '\n' ' ')
  echo "${t}s ${mem}MB ${f:t} $j $msg"
done
