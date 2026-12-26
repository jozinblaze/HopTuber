#!/bin/bash
# Builds hoptuber.dll on Linux. Needs: g++-mingw-w64-x86-64, libobs-dev (for the headers)
set -e
rm -rf build && mkdir -p build/include && cp -r /usr/include/obs build/include/
[ -d /usr/include/simde ] && cp -r /usr/include/simde build/include/
W=x86_64-w64-mingw32
$W-gcc -std=c11 -O2 -Wall -Wno-unused-function -Ibuild/include/obs -Ibuild/include -c hoptuber.c -o build/hoptuber.o
$W-windres hoptuber.rc build/res.o
# list of what we use from obs.dll, so we can link without having it here
{ echo "LIBRARY obs.dll"; echo EXPORTS; $W-nm -u build/hoptuber.o | awk '{print $2}' | sed 's/^__imp_//' | grep -E '^(obs_|gs_|b(alloc|free|malloc|zalloc|strdup|log|mem)|blog|os_|matrix4_|text_lookup)' | sort -u; } > build/obs.def
$W-dlltool -d build/obs.def -l build/libobs.a
$W-gcc -shared -static -static-libgcc -s -o build/hoptuber.dll build/hoptuber.o build/res.o build/libobs.a -lwinpthread
echo "built build/hoptuber.dll"
