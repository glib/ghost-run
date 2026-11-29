# 0009 — Edit on proxies on the laptop, render on the desktop

Status: accepted (2026-11-29). Part 1 is built; parts 2 and 3 are planned
(issues linked below).

## Context

Since 0005 the originals live only on the NAS, and a video's clips are
hydrated (copied down as editing copies with proxies) to edit them. Both
machines use the same Resolve project server and the same fixed local paths
(0008), so a project made on one opens on the other once its files are
there. On the laptop, though, hydrating means pulling every original over
the network and keeping it there.

The proxies didn't help with that. They were half-size ProRes 422 Proxy: at
4K60 that's about 90 Mb/s, close to the originals' own rate (DJI's 4K60 HEVC
is about 120–130 Mb/s). They were made only beside a local copy, and Remove
local copy deleted them with it. The 540-line previews on the NAS (#68)
have the right frames but no audio worth editing with (16 kHz mono, in a
separate file).

Liam asked for a laptop setup that edits on proxies alone (the main edit,
overlays and layout), with the render done on the desktop, woken by
Wake-on-LAN as the Home OS CI runners are, and written to the NAS.

Liam's answers (2026-11-29):

- "Remotely" means elsewhere **in the house**. The laptop is on the home
  network and reaches the NAS and the project server directly. Away from home
  stays unsupported, as in 0007.
- Laptop proxies are **540-line ProRes 422 Proxy** (smooth scrubbing, about
  15–20% of the originals), not H.264.
- Renders go to **`Exports/` on the NAS**, with a Resolve render preset
  chosen when asking.

## Decision

### Part 1: proxies on the NAS, and Proxies only (built)

- **One proxy kind, 540 lines** (the previews' size: 960×540 for 16:9 4K;
  clips that small keep their size), ProRes 422 Proxy with the clip's audio
  as 16-bit PCM. The desktop uses the same size: it has the originals for
  anything that needs more. Older half-size proxies still count where they
  are, but don't go on the NAS.
- **A NAS clip's proxy goes where its local copy's proxy goes**
  (`<local root>/<path>/Proxy/<name>.mov`), whether or not the copy is
  here. Resolve names the same paths on every machine, so a project made on
  the desktop finds the laptop's proxy.
- **Proxies are kept on the NAS**, in `<footage root>/.ghost-run/proxies/`,
  named by the original's name and size like previews. `proxy::ensure` uses
  this machine's proxy, else copies the NAS's, else makes one (from the local
  copy, else the original) and shares it.
- **Imports make the proxy**, from the local copy while it's still there, and
  put it on the NAS, whether or not the copy is kept. The background pass
  that makes missing previews (machines without a battery) then also makes
  missing NAS proxies straight onto the NAS, newest clips first.
- **Proxies here** (Library ticked bar) brings only the proxies. **Open in
  Resolve** and **Bring back footage…** offer **Proxies only** beside copying
  the footage; it's the suggested choice on a machine with a battery. The
  bridge's `relink` then links each proxy to the original's media pool item
  without replacing the original, which stays offline on the laptop. A
  project already edited here on proxies opens without asking. Files the
  project names at older paths, not their fixed local ones, need the
  originals copied once (Resolve can only point an item at a file that's
  there).
- **Remove local copy** also removes a proxy that's here without its copy,
  once the NAS has it. The Library's Stored column says *NAS · proxy here*.

To check on real Resolve: an item whose original is offline but whose proxy
is linked plays, cuts and takes Fusion/overlay work above it (Resolve 18 and
later edit on proxies with the camera originals offline).

### Part 2: render on the desktop (#95)

- **Building on proxies.** Resolve only imports files that exist. Without
  the originals, Build in Resolve and Send to Resolve import a clip's
  **proxy as a stand-in** at its proxy path, and an overlay rendered at
  proxy size (`<overlay>.proxy.mov`) for each run's timer. Stand-ins are known
  by their paths.
- **The shared catalog is the queue.** A `render_requests` table: the
  project and timeline, the preset, the output folder and name, who asked,
  state (asked / working / done / failed / cancelled), progress and a
  message. The laptop saves and closes the project in Resolve before it asks,
  because Resolve locks a project open on another machine.
- **A render agent on the desktop**: `ghost-run render-agent`, a headless
  subcommand that a systemd user unit runs. Settings → Render for other
  machines turns the unit on or off on this machine. It records itself in
  `render_machines` (name, MAC address and broadcast address of its LAN
  interface, Resolve's render presets, last seen) and claims requests one at
  a time. While it works it holds a sleep inhibitor (`systemd-inhibit`), and
  then lets the machine's own sleep policy take over again. For a request it:
  1. reads the timeline's files from Resolve's database;
  2. copies the originals down (`relink::plan` + `hydrate::copy_here`);
  3. renders the full-size overlays from the run-database snapshot sent with
     the request;
  4. opens the project, replaces stand-ins with the originals and the
     full-size overlays (ReplaceClip, proxies linked);
  5. renders with the chosen preset into the output folder, reporting
     progress;
  6. frees the copies it made, unless they were already here.
- **Output**: `Exports/` beside the footage root on the NAS (where
  `docs/agents/tidy-footage.md` puts exports), as `<video title>.<ext>`, with
  " 2" etc. on a clash. Settings → Render to can change it. The preset list is
  the desktop's own, since Resolve keeps presets per machine; the last one
  used is remembered.
- **The laptop's side**: Videos → **Render on desktop…** (preset, then ask);
  the request shows in the jobs drawer with the agent's progress, and the
  video records the export's path when it's done.

### Part 3: wake the desktop (#96)

- The laptop sends the magic packet itself (6 × 0xff, then the MAC 16 times,
  as UDP to the LAN broadcast address on ports 9 and 7), the same packet
  Home OS's `scripts/ci-wake.sh` sends. The MAC and broadcast address come
  from the agent's `render_machines` row, so nothing needs typing in. The
  desktop's Wake-on-LAN is already set up for the CI runners.
- It then waits up to 2 minutes for the agent's `last_seen` to move on, then
  asks. A desktop that's awake is just asked.
- On the home network only: a broadcast doesn't cross the tailnet, and
  nothing here relays through the devbox.

## Consequences

- Each clip has a proxy of about 15–20% of its original's size on the NAS.
  The NAS's footage share grows by that much as the background pass catches
  up. Imports take longer, by the time to make a 540-line proxy.
- The laptop edits with no originals on it. It needs the NAS mounted to
  bring proxies, and the project server to open projects.
- A render needs the desktop's Resolve (Studio, as the bridge already
  needs), the shared catalog, and the agent turned on there.
- Proxies made before this decision are bigger than the new ones. They're
  used where they are and replaced only when removed and made again.
