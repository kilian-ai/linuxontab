// /linux-dist/rootfs.ext4: the full guest root filesystem (wasm.html
// ?disk=full), streamed from R2 parts on the SAME origin as the page, so it
// satisfies COEP: require-corp with no CORS/CORP handshake — see
// ../../lib/r2image.js (Content-Length, Range, If-None-Match). Upload with
//   ./upload-rootfs.sh
// (`wrangler r2 object put` caps one object at 300 MiB, hence the parts.)
import { r2Image } from "../../lib/r2image.js";

export const { onRequestGet, onRequestHead } = r2Image("rootfs.ext4");
