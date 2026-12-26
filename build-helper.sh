#!/bin/zsh
# Compiles the loader (Helper/) and links it with the prebuilt libraries in Vendor/.
set -e
cd "${0:h}"
OUT=${1:-build/helper}; mkdir -p "$OUT"
SDK=$(xcrun --sdk macosx --show-sdk-path)
FLAGS=(-fblocks -isysroot "$SDK" -arch arm64 -mmacosx-version-min=15.0 -O2 -DNDEBUG -fvisibility=hidden -w)
INC=(-IVendor/include/opencascade -IVendor/include/draco)
pids=()
for f in Helper/*.cpp Vendor/src/pugixml/pugixml.cpp Vendor/src/meshopt/*.cpp Vendor/src/ufbx.c Vendor/src/miniz/miniz.c Vendor/src/miniz/miniz_tinfl.c Vendor/src/miniz/miniz_tdef.c Vendor/src/miniz/miniz_zip.c; do
  o="$OUT/${f:t:r}.o"
  [[ "$o" -nt "$f" && "$o" -nt Helper/Model.h && "$o" -nt Helper/Parallel.h && "$o" -nt Helper/FastOBJ.h ]] && continue
  std=(-std=c++20); [[ $f == *.c ]] && std=()
  xcrun clang $std $FLAGS $INC -c "$f" -o "$o" & pids+=($!)
done
for p in $pids; do wait $p; done
xcrun clang++ $FLAGS "$OUT"/*.o Vendor/lib/*.a -framework CoreFoundation -Wl,-dead_strip -Wl,-no_exported_symbols -o "$OUT/meshc"
[[ -n $KEEP_SYMBOLS ]] || strip "$OUT/meshc"
