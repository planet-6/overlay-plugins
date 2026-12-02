#!/bin/sh
set -eu

# $1: path to the built .bundle (CMake passes $<TARGET_BUNDLE_DIR:SliceEdge>)
BUNDLE_SRC="$1"
BUNDLE_NAME="$(basename "$BUNDLE_SRC")"
EXTRA_EFFECTS_DIR="$HOME/Documents/Resolume/Extra Effects"

mkdir -p "$EXTRA_EFFECTS_DIR"

DEST="$EXTRA_EFFECTS_DIR/$BUNDLE_NAME"
if [ -L "$DEST" ] || [ -e "$DEST" ]; then
	rm -rf "$DEST"
fi
ln -s "$BUNDLE_SRC" "$DEST"

echo "Symlinked $BUNDLE_SRC -> $DEST"
echo "In Resolume Arena: Preferences > Video I/O/Effects > rescan effects (or restart) to pick it up."
