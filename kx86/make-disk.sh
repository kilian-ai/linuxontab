#!/bin/sh
# make-disk.sh <kx86 binary> <x86-64 root with node> <dir with qjs-t and sq> <out.ext4>
# The test disk for the page: wasm.html?xdisk=linux-dist/x86-kx86.ext4
set -e; H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/tests"; cp "$1" "$T/kx86"; cp -Rc "$2" "$T/root"; cp "$3/qjs-t" "$T/qjs"; cp "$3/sq" "$T/sqlite-bench"; cp "$H/demo-setup" "$T/setup"; cp "$H"/tests/*.js "$T/tests/"; chmod 755 "$T/kx86" "$T/setup" "$T/qjs" "$T/sqlite-bench"
rm -f "$4"; "${MKE2FS:-/opt/homebrew/opt/e2fsprogs/sbin/mke2fs}" -q -F -t ext4 -E root_owner=0:0 -d "$T" "$4" 160M
