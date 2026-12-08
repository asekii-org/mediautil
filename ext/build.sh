#!/bin/sh
# Compiles ext/media.c into one object when it is missing or older than its sources, and prints the object's
# path and the libraries it needs for the linker. Runs at link time through `LibMedia`'s `@[Link]`; set CC to
# choose the compiler.
set -eu

ext=$(cd "$(dirname "$0")" && pwd)
object=$ext/media.o
packages="libavformat libavcodec libavutil libswscale libswresample libpipewire-0.3"

if [ ! -f "$object" ] || [ "$ext/media.c" -nt "$object" ] || [ "$ext/build.sh" -nt "$object" ]; then
  temporary=$object.$$
  trap 'rm -f "$temporary"' EXIT
  ${CC:-cc} -c -O2 -std=gnu11 -fPIC -fvisibility=hidden -Wall $(pkg-config --cflags $packages) \
    "$ext/media.c" -o "$temporary" >&2
  mv -f "$temporary" "$object"
fi

printf '%s %s -lpthread -lm\n' "$object" "$(pkg-config --libs $packages)"
