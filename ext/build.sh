#!/bin/sh
# Compiles ext/media.c into one object when it is missing, older than its sources or built against other versions
# of the libraries, and prints the object's path and the libraries it needs for the linker. Runs at link time
# through `LibMedia`'s `@[Link]`; set CC to choose the compiler.
set -eu

ext=$(cd "$(dirname "$0")" && pwd)
object=$ext/media.o
stamp=$object.versions
packages="libavformat libavcodec libavutil libswscale libswresample libpipewire-0.3"

# The structs media.c reads change between FFmpeg releases, whose headers keep the dates of their release: an
# object built against other versions reads wrong fields.
versions=$(pkg-config --modversion $packages | tr '\n' ' ')
built=$(cat "$stamp" 2>/dev/null || true)

if [ ! -f "$object" ] || [ "$ext/media.c" -nt "$object" ] || [ "$ext/build.sh" -nt "$object" ] || [ "$versions" != "$built" ]; then
  temporary=$object.$$
  trap 'rm -f "$temporary" "$temporary.versions"' EXIT
  ${CC:-cc} -c -O2 -std=gnu11 -fPIC -fvisibility=hidden -Wall $(pkg-config --cflags $packages) \
    "$ext/media.c" -o "$temporary" >&2
  printf '%s\n' "$versions" > "$temporary.versions"
  mv -f "$temporary" "$object"
  mv -f "$temporary.versions" "$stamp"
fi

printf '%s %s -lpthread -lm\n' "$object" "$(pkg-config --libs $packages)"
