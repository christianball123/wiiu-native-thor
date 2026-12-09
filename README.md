# Wii U Native for Linux (aarch64) — for the AYN Thor on ArmadaOS

Play the Wii U games you own on the AYN Thor, as one AppImage: **the TV picture on the top screen, the Wii U GamePad on the bottom
screen** (touch included), started from its own launcher or straight from Steam's Game Mode.

Any Wii U game can be picked: there are no per-game builds. Inside is [Fractal](https://github.com/dfdx047/Fractal) — the Wii U emulator
made from Cemu and tuned for phones' Adreno GPUs and ARM64 CPUs — built for Linux: the games' PowerPC code is translated to ARM64
(Fractal's recompiler, with its three rounds of ARM64 speed-ups), their graphics to Vulkan (Mesa Turnip on ArmadaOS).

Bring your own games. Nothing from Nintendo is included or downloaded.

## Using it

1. Download `WiiUNative-aarch64.AppImage` from the [releases](../../releases), put it in `/var/home/armada/AppImages/`, make it executable
   (`chmod +x`, or Properties → Permissions in Dolphin) and open it.
2. Setup: pick the folder with your games — `.wua`, `.wud`/`.wux` (with their key in `keys.txt`), `.wuhb`, or game folders
   (`code`, `content`, `meta`) — with their updates and DLC. Optionally set up **max clocks** (asks for your password once).
3. Pick a game → **Play**. **Add to Steam** puts it in Steam's library (do it in Desktop Mode with Steam closed; it then shows in
   Game Mode under Library → Non-Steam).

While playing:

* **Hold Select + Start** (1.5 seconds) to quit. Shift+Esc on a keyboard.
* **Select + R** swaps the pictures: the GamePad on the top screen and the TV on the bottom one, and back.
* The bottom screen dims after 3 minutes without a touch (AMOLED care; Settings → Bottom screen); a touch wakes it.

## What is in it

* **wiiu-native** — the launcher (SDL3 + Dear ImGui, made for the controller; looks like the Peanuts Native port's).
* **wiiu-run** — plays one game: Fractal's core with a Linux frontend (SDL3 window and gamepads, PipeWire/PulseAudio sound through Cubeb).
* **wiiu-bottom** — the GamePad's window on the bottom screen. In ArmadaOS it opens through `armada-run-bottom`, on the bottom screen's
  own gamescope, and claims it above ArmadaLive (as the Peanuts Native port's companion window does). The GamePad picture reaches it through
  shared memory: the game draws its GamePad frame off screen, copies it where the CPU can read it, and the window shows it; touches go back the
  same way.
* **Code cache**: every function the recompiler translates is written down; at the game's next start those functions are translated ahead of
  time, in the order the game first needed them, so it no longer interprets each new function while waiting for its translation.
* **Max clocks** (`/etc/wiiu-native/wn-clocks`): CPU on the performance governor at its highest frequency and the GPU at its highest, while a
  game runs; back to before when it ends.
* Cemu's community **graphic packs** (resolution, FPS++ and fixes), the newest release at build time.

Saves and the Wii U's files are in `~/.local/share/wiiu-native/mlc01` (Cemu's layout: copy Cemu's `mlc01/usr/save` there to bring saves
over). Shader caches and the code cache are in `~/.cache/wiiu-native`. Logs: `~/.local/share/wiiu-native/logs`.

## Updates

When Fractal or this port changes, GitHub Actions builds a new AppImage on a native arm64 machine (`ci/build.sh`,
`.github/workflows/release.yml`, checked every 6 hours) and publishes it. The app checks at start (Settings → Updates) and asks before it
updates itself (the download's SHA-256 is checked; the previous AppImage stays as `<name>.old`, so Steam shortcuts keep working).
If a Fractal change does not fit the port's edits, the build fails and nothing is published.

## How the port is made

`port/patch_fractal.py` turns a Fractal checkout into a Linux build: it copies `port/tree/` over it (the Linux window system, the frontend,
the off-screen GamePad, the code cache, SDL gamepads) and makes small, named edits to Fractal's own files (no Android NDK, liblog, adrenotools
or Android surfaces; Vulkan surfaces from SDL; the Turnip `sysmem` setting from Fractal's game profiles applied to the system's Turnip).
Every edit names the text it replaces, so an upstream change it no longer fits stops the build instead of being skipped.

## Licenses

Fractal and Cemu: MPL-2.0 (`LICENSE-MPL-2.0.txt`); the port's own code in `port/`, `launcher/`: MPL-2.0. `bottom/wiiu_bottom.c` is made
from the Peanuts Native for Linux port's bottom-screen window: GPL-3.0-or-later. Inter font: SIL Open Font License. Not affiliated with
Nintendo, Cemu or Fractal; please don't report problems with this build to them.
