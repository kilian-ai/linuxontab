# Docker in the browser: images and DockerOnTab

LinuxOnTab runs ordinary linux/amd64 container images, unmodified, without Docker: one browser page per container.
Docker's own engine does not fit: it needs namespaces and cgroups, which our kernel does not have, and one kernel per
container makes them unnecessary.

## Use

- `shell/console.html`, "Run a Docker image": image, name, command, environment variables.
- Or an address: `shell/wasm.html?docker=redis:alpine`. Optional: `&args=<command>`, `&pull` (check for a newer version),
  `&noweb` (do not open the web view), `&name=`, `&ip=`, `&hosts=`.
- In the guest: `lot-exec sh` (a shell in the container), `lot-logs -f`, `/run/lot/start` (run it again).

## DockerOnTab

`shell/dockerontab.html` runs all containers in one tab, each in a frame of its own (`wasm.html?docker=`), with one local engine and
nothing to set up. Containers and their settings are listed in `localStorage` (`lot.dot.containers`).

- **Containers:** run, start, stop, delete; status with download progress, exit code or error; ports and address.
- **Images:** what is kept in this browser; run, delete.
- **One container:** Logs (live, download) for servers or Terminal for interactive ones; Shell; Files (browse, edit text, upload, download,
  delete); Web page; Details. "Debug tools" in Shell is a shell outside the container, for images that have none.

The first features follow a comparison with Arcane, Portainer, Dockhand and others: Files and a debug shell are what no web UI has and
Docker Desktop does; logs and a terminal are expected. Not built: builds and their history, statistics, extensions,
remote engines. The owner chose one local engine for the first version (2027-01-01); more can come later.

### Compose

Compose > New project takes a pasted `compose.yaml`, or the folder it is in, and shows what it will start, with warnings for everything
that will not work as written. `shell/lot-compose.js` reads the file (own YAML reader, checked against Ruby's by
`node tools/compose-test.mjs [files]`) and turns each service into a container.

- **Works:** image, command, entrypoint, environment, env_file, `${VARIABLES}` with defaults and a `.env`, ports and expose, depends_on with
  its conditions, restart, profiles, user, working_dir, hostname, links, aliases, extra_hosts, configs, secrets, and files mounted from the
  project folder (copied in at each start; kept in Cache Storage). Services reach each other by service name.
- **Different from Docker:** "healthy" means running with a port that answers; `healthcheck` itself is not run. Mounted files are copies, so changes do not come back. All projects share one network. "Save and start" makes every container new.
- **Refused or warned about:** `build` without an image, `include`, `extends`, paths outside the folder, the Docker socket, more than one
  copy, privileges and limits.

Tested in the page: nginx as a proxy with its config from the folder, a Node app, Redis, a one-off job it waits for, and a service that
fails twice before it stays up; all up in 19 s with the images downloaded. WordPress with MariaDB works too, see the table below.

### Volumes

A volume (`shell/lot-volume.js`) is a sparse 16 GiB ext4 disk in IndexedDB, one per name; only chunks with data take room. Name one in
"Run an image" (`name:/path`) or in a Compose file. A new volume starts with what the image has at that path, as in Docker.

- **Safety:** each save is one database transaction with everything written since the last one, so the stored disk is always a state the disk
  really had, and ext4's journal recovers from it. `fsync` returns after the save. This covers closed tabs and crashed pages; a power cut can
  still lose the last moments, because browsers do not force their database to disk.
- **Stop** works like `docker stop`: the image's stop signal, up to ten seconds, then unmount and save. In a project, services that depend on
  others stop first.
- **One running container per volume,** held by a Web Lock; a second one fails to start and says who has it. A container that has exited hands
  its volume over, so "prepare the data, then start" projects work.
- A missing `./data` directory in a Compose file becomes a volume, with a warning. Deleting a project keeps its volumes.
- Space of deleted files is reused inside the volume but not given back to the browser. No export or backup yet.

Tested in the page (2027-01-01): Postgres and a file writer, six rounds of removing both pages without warning while they wrote: every
confirmed row (2,162) and file was there afterwards, with no damaged file. Redis data survives a project stop and a page reload.

Logs, Shell and Files talk to `kx86 --agent` (`kx86/agent.c`) on guest port 61099. Containers share a network, so each boot makes a random
token that every request must carry. The agent runs as root and serves each request from a process that has changed root into the container.
Stop ends the container's Linux, so files it wrote outside volumes are lost; Start after an exit runs the command again and keeps them.

The public pages are in `docker/` (linuxontab.com/docker/: overview, quick start, manual) with their screenshots in `docker/img/`.

## How it works

1. `shell/lot-oci.js` reads the manifest, downloads the layers (six parallel ranges), checks every sha256, merges the layers and
   writes one uncompressed EROFS disk. Registries refuse browser fetches, so requests use TLS in the page over the relay
   (`WispSlirp.streamGet`); the relay sees ciphertext only. The disk stays in Cache Storage.
2. The guest gets it read-only as `/dev/vdc`, and a small second disk (`/dev/vdd`) with kx86, the settings and the start script.
3. The script puts a writable overlay on top and registers kx86 with `binfmt_misc` (flag F, so images need no changes).
   `kx86 --container` changes root, user and directory, sets the variables and starts the command.
4. An image with an exposed port runs behind the terminal; others, and shells, get the terminal. Common HTTP ports open in the web view.

Settings go through `localStorage`, not the address, because they may hold passwords. They are kept there for a week.

## Tested (2027-01-01)

| Image | Result |
|---|---|
| redis:alpine | all modules load; set/get (page) |
| postgres:17-alpine | initdb, then queries; ~32 s from boot, headless; starts in the page |
| nginx:alpine | master + worker as `nginx`; its page opens in the web view |
| ubuntu (26.04, glibc) | interactive bash, Ctrl-C, `apt-get update` (page); `apt-get install cowsay` (headless) |
| node:22-alpine, alpine, busybox | run (headless) |
| mariadb 11.8, 13.1 | works, with a volume: first start 33 to 95 s, 12-21 s later (it searches for a new TLS key each time, which is luck); nine kills while writing lost no confirmed row |
| mysql:latest | does not start: its C library requires x86-64-v2 (SSE4.2, POPCNT), which kx86 does not offer |
| wordpress with mariadb (Compose) | works in the Web page tab: setup, log in (4 s), block editor (5 s), publishing; the post is there after a restart |

43 MB (redis) downloaded in 6 s in the page, against ~40 s in the guest. Containers in separate tabs reach each other by name.

## Limits

- Files written outside a volume are lost when the container's page is closed or reset, or when it is stopped in DockerOnTab.
- Chromium gives one page address space for 125 wasm memories, and each process in any container uses one; WordPress with MariaDB takes
  about 40. The runtime releases replaced ones at once (`release_unused_memories` in `wasm.ts`). When they run out, programs fail to start
  with "Out of memory".
- The Web page tab swaps the app's own address (`http://127.0.0.1:port`) for the proxy's in pages, and back in requests (`swapAddress` in
  `wasm.html`, test: `tools/guest-address-test.mjs`).
- Memory shared by several processes costs about 9 ns a load and 18 ns a store (Postgres inserts about 10,000 rows a second in one
  statement). This needs a browser with wasm multi-memory (checked in Chromium only); without it, and for files on a volume that several
  processes map, each access takes microseconds. Shared memory is limited to 512 MiB per container.
- Chromium also gives one page about 4 GB for arrays. Containers therefore keep only the written parts of their system disk (`SparseBytes`),
  read images piece by piece from Cache Storage (`blobDisk`), and unpack them into a Blob. Six containers (WordPress, MariaDB, Postgres,
  nginx, Python, Ubuntu) take about 0.7 GB; before that, the fourth or fifth failed with "Array buffer allocation failed".
- No zstd layers, private images only from Docker Hub with your own account, no ARM images, no GPU or privileged access, about 2 GiB of memory per program.
- Programs that need more than SSE3 stop with an illegal instruction.
- Docker Hub allows 100 anonymous downloads an hour per address, shared by everyone on the relay; see below for how that is avoided.

## Memory on iPhones

Safari counts a wasm memory's whole initial size and has room for only ~15 memories with a 4 GiB maximum per page, so nginx's entrypoint got "can't fork: Out of memory". Fix (runtime + kx86): kx86 exports `__lot_small_start` (starts at 18 MB, not 128) and `lot_fork_map` (fork copies only used arena pages); iOS: maximum 512 MiB, C programs start at 16 MiB, shared memory 128 MiB; other WebKit: 1 GiB maximum. Peak 1918 -> ~1330 MB, settled 1028 -> ~680 MB (nginx:alpine, simulator; the simulator does NOT enforce a phone's limit). The old "fork after memory.grow corrupts mallocng" no longer reproduces (grow-and-fork test, mallocng + dlmalloc). On Darwin even READING untouched memory makes it count. Measure with `footprint -p <simulator WebContent pid>`.

## Docker Hub's limit

Images from Docker Hub are looked up there and downloaded from Google's mirror, which does not use up Docker Hub's limit for our shared address: see `tools/registry-test.mjs`.

### Our own image cache

`/oci/v2/` on the site (`cloudflare/lib/ocicache.js`) keeps public Docker Hub images in R2. A layer is fetched once, from the mirror or
Docker Hub, and then served to everybody straight from the site, not through the relay. Without the bucket the page gets a 503 and
uses the mirror through the relay, as it does whenever the cache fails.

- The bucket is `linuxontab-images`, bound as `IMAGES` in `cloudflare/wrangler.jsonc`. To deploy to another account, create it first (`npx wrangler r2 bucket create linuxontab-images`): binding a bucket that does not exist makes the deploy fail.
- So that it does not grow forever, objects are deleted after 30 days (`npx wrangler r2 bucket lifecycle add linuxontab-images old-images --expire-days 30`). Deleted images are fetched again when somebody needs them.
- Optional shared Docker account, for images the mirror lacks: `npx wrangler pages secret put DOCKERHUB_USER` and `DOCKERHUB_TOKEN` (an access token that can only read public repositories). It is used only for the one request Docker Hub counts, after an anonymous look has shown that the image is public.
- Private images and pulls with somebody's own Docker Hub account never touch it. Checksums are checked by R2 and again in the page.
- It answers only requests that a browser marks as coming from our own pages. A program can fake that mark, so add a Cloudflare rate limit rule for `/oci/*` if it gets misused.
- Docker Hub often refuses tag lookups from Cloudflare's shared addresses (429, shown in the `x-lot-hub` header). The page then looks the tag up through the relay, a few kilobytes that Docker Hub does not count, and asks the cache by checksum.
- Only Docker Hub images; other registries still go through the relay. Layers over 2 GiB are passed on but not kept.

Tests: `node tools/image-cache-test.mjs`. In Cloudflare's local runtime: `npx wrangler pages dev public --r2 IMAGES`, with `--compatibility-date` if the installed runtime is older than the one in `wrangler.jsonc`.
