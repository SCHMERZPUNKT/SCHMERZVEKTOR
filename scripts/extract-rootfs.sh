#!/bin/sh
# Unpacks the root filesystem of the firmware image you supply into a directory OUTSIDE this repository.
#   scripts/extract-rootfs.sh path/to/image.img [dest]        dest defaults to ~/.local/share/SCHMERZVECTOR/rootfs
# Read-only on the image. Needs Docker (an Alpine container reads the ext4 partition; macOS cannot).
# The image is never copied into the repo and nothing is extracted into it.
set -eu
IMG=${1:?usage: extract-rootfs.sh image.img [dest]}
DEST=${2:-$HOME/.local/share/SCHMERZVECTOR/rootfs}
[ -f "$IMG" ] || { echo "no such image: $IMG" >&2; exit 1; }
if [ -d "$DEST" ] && [ -n "$(ls -A "$DEST" 2>/dev/null)" ]; then echo "$DEST is not empty; remove it first" >&2; exit 1; fi
case "$(cd "$(dirname "$DEST")" 2>/dev/null && pwd)/" in "$(cd "$(dirname "$0")/.." && pwd)"/*) echo "refusing to extract inside the repository" >&2; exit 1;; esac
mkdir -p "$DEST"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/sv-extract.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
IMGDIR=$(cd "$(dirname "$IMG")" && pwd); IMGNAME=$(basename "$IMG")
docker run --rm -v "$IMGDIR/$IMGNAME":/img:ro -v "$WORK":/w -v "$DEST":/out alpine sh -c '
  apk add -q e2fsprogs e2fsprogs-extra python3 >/dev/null
  # MBR partition 2 is the root filesystem
  set -- $(python3 -c "
import struct
m=open(\"/img\",\"rb\").read(512); e=m[446+16:446+32]
print(struct.unpack(\"<II\",e[8:16])[0], struct.unpack(\"<II\",e[8:16])[1])")
  dd if=/img of=/w/root.ext bs=512 skip=$1 count=$2 2>/dev/null
  debugfs -R "rdump / /out" /w/root.ext >/dev/null 2>&1
'
echo "unpacked to $DEST ($(du -sh "$DEST" | cut -f1))"
