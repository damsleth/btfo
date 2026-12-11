#!/bin/sh
# build.sh           build ./btfo
# build.sh install   build, then copy to ~/.local/bin (or $PREFIX/bin)
set -eu
cd "$(dirname "$0")"

cc -O2 -Wall -arch arm64 -arch x86_64 -o btfo btfo.c \
	-framework CoreAudio \
	-framework CoreFoundation

if [ "${1:-}" = install ]; then
	dest="${PREFIX:-$HOME/.local}/bin"
	mkdir -p "$dest"
	cp btfo "$dest/btfo"
	echo "installed $dest/btfo"
fi
