#!/bin/sh
# Assemble ./public — the exact set of static files Cloudflare Pages should
# upload for LinuxOnTab 2.0. Everything is copied from ../shell EXCEPT the
# 491 MB rootfs.ext4 (that lives in R2, streamed by the rootfs.ext4 Function).
#
# Re-run after any change to shell/wasm.html or shell/linux-dist/.
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
SRC="$REPO/shell"
PUB="$HERE/public"

[ -f "$SRC/wasm.html" ] || { echo "ERROR: $SRC/wasm.html not found"; exit 1; }

# Version lock: the page and its runtime modules ship as ONE set. Publishing
# from a working tree whose dist/*.js or wasm.html are uncommitted is how a
# fresh clone of the branch got a worker.js that called a function the
# committed file never defined (init died in switch_entry, a74368e) while
# the deployed site worked. Refuse unless explicitly overridden.
LOCKED="shell/wasm.html shell/console.html shell/linux-dist/dist shell/linux-dist-7.1/dist shell/linux-dist-7.1/vmlinux.wasm shell/linux-dist/vmlinux.wasm shell/linux-dist/initramfs.cpio shell/linux-dist/rootfs-lean.data shell/linux-dist/rootfs-lean.manifest.json shell/linux-dist/lot-tls.wasm shell/lot-oci.js shell/lot-volume.js shell/lot-compose.js shell/podsontab.html shell/linux-dist/kx86"
# shellcheck disable=SC2086
DIRTY="$(git -C "$REPO" status --porcelain -- $LOCKED 2>/dev/null || true)"
if [ -n "$DIRTY" ] && [ "${LOT_ALLOW_DIRTY:-}" != "1" ]; then
  echo "ERROR: refusing to publish from a dirty tree — these shipped files differ from HEAD:"
  echo "$DIRTY" | sed 's/^/  /'
  echo "Commit them first (a clone must get the same set), or set LOT_ALLOW_DIRTY=1 to override."
  exit 1
fi

rm -rf "$PUB"
mkdir -p "$PUB/linux-dist"

# Document + terminal front-end. wasm.html becomes the site index.
cp "$SRC/wasm.html"            "$PUB/index.html"
cp "$SRC/wasm.html"            "$PUB/wasm.html"      # console.html launches containers at this path
cp "$SRC/console.html"         "$PUB/console.html"   # container manager GUI
cp "$SRC/coi-serviceworker.js" "$PUB/coi-serviceworker.js"
cp "$SRC/sw-guest-proxy.js"    "$PUB/sw-guest-proxy.js"
cp "$SRC/xterm.js"             "$PUB/xterm.js"
cp "$SRC/xterm.css"           "$PUB/xterm.css"
cp "$SRC/xterm-addon-fit.js"  "$PUB/xterm-addon-fit.js"
cp "$SRC/podsontab.html"    "$PUB/podsontab.html"    # Docker-Desktop-like app, containers in frames
cp "$SRC/lot-compose.js"     "$PUB/lot-compose.js"       # Compose files for PodsOnTab
cp "$SRC/lot-volume.js"      "$PUB/lot-volume.js"        # container volumes kept in IndexedDB
cp "$SRC/lot-oci.js"          "$PUB/lot-oci.js"          # container images (?docker=, console.html)
cp "$SRC/wisp-transport.js"   "$PUB/wisp-transport.js"   # openWispTransport (loaded by wasm.html)

# Kernel + userland: the dist/ JS, the vmlinux .wasm, initramfs — everything
# under linux-dist EXCEPT disk images, editor backups, and source maps. No
# .ext4 ever ships through Pages: rootfs.ext4 and the ?xdisk= images
# (x86-*.ext4, ...) are served from R2, rootfs-lean.ext4 ships as its
# .data/.manifest pair, and anything else is a local work disk (a stray
# 400 MB libreoffice.ext4 once failed the 25 MiB check below).
rsync -a \
  --exclude='*.ext4' \
  --exclude='rootfs.ext4?*' \
  --exclude='*.bak' \
  --exclude='*.map' \
  "$SRC/linux-dist/" "$PUB/linux-dist/"
# The Linux 7.1 runtime: its dist/ bundles and vmlinux.wasm (sources stay out).
mkdir -p "$PUB/linux-dist-7.1/dist"
cp "$SRC"/linux-dist-7.1/dist/*.js "$PUB/linux-dist-7.1/dist/"
cp "$SRC/linux-dist-7.1/vmlinux.wasm" "$PUB/linux-dist-7.1/vmlinux.wasm"
# (rootfs-lean.data + rootfs-lean.manifest.json ride along — a few MB, well
# under the Pages 25 MiB cap. Only the two 512 MiB .ext4 files stay out.)

# Cache-bust the runtime modules. /linux-dist/* is served immutable for a
# year (right for the content-addressed vmlinux-<hash>.wasm and rootfs data),
# but dist/*.js (index.js, worker.js, virtio.js, wali-bridge.js, ...) are NOT
# content-addressed: without this, a deploy that changes them is invisible
# to the edge and to every returning browser. Stamp every module URL with a
# hash of the dist JS so each build gets fresh URLs (wasm.html is no-cache).
STAMP="$(cat "$PUB"/linux-dist/dist/*.js "$PUB"/linux-dist-7.1/dist/*.js 2>/dev/null | shasum -a 256 | cut -c1-10)"
for f in "$PUB/index.html" "$PUB/wasm.html"; do
  sed -i '' -e "s#\./linux-dist/dist/index\.js#./linux-dist/dist/index.js?b=$STAMP#g" \
            -e "s#\./linux-dist-7\.1/dist/index\.js#./linux-dist-7.1/dist/index.js?b=$STAMP#g" "$f"
done
for f in "$PUB"/linux-dist/dist/*.js "$PUB"/linux-dist-7.1/dist/*.js; do
  [ -f "$f" ] || continue
  sed -E -i '' \
    -e "s#(from [\"'])\./([A-Za-z0-9_-]+\.js)(\?[^\"']*)?([\"'])#\1./\2?b=$STAMP\4#g" \
    -e "s#new URL\(\"\./worker\.js\"#new URL(\"./worker.js?b=$STAMP\"#g" "$f"
done
echo "runtime module stamp: $STAMP"

# COOP/COEP + caching rules.
cp "$HERE/_headers" "$PUB/_headers"
cp "$HERE/_redirects" "$PUB/_redirects"    # old addresses of renamed pages

# Guardrail: Cloudflare Pages rejects any single file over 25 MiB.
BIG="$(find "$PUB" -type f -size +25M || true)"
if [ -n "$BIG" ]; then
  echo "ERROR: these files exceed the Pages 25 MiB/file limit:"
  echo "$BIG"
  echo "(rootfs.ext4 should NOT be here — it belongs in R2.)"
  exit 1
fi

echo "publish dir ready:"
du -sh "$PUB"
echo "top-level entries:"
ls -1 "$PUB"
