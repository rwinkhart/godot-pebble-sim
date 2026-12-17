# Godot PebbleOS Simulator Texture

Shows the native simulator's display as a `Texture2D` in a Godot 4 scene on
Linux. The simulator runs as its own process and publishes frames through POSIX
shared memory (`/dev/shm`); a GDExtension maps that memory and updates an
`ImageTexture`.

## 1. Clone w/submodules

```shell
git clone --recurse-submodules --shallow-submodules --depth 1 https://github.com/rwinkhart/godot-pebble-sim.git
```

## 2. Build & run the simulator

Build the PebbleOS native simulator as documented [here](https://developer.repebble.com/pebbleos/docs/development/emulation/native_simulator/).
Build the version from the included submodule, not upstream.

The extension launches it automatically with `-F /pebble-sim -a <MAC>` through
the `pebble_sim_launch_wrapper` helper, which sets `PR_SET_PDEATHSIG` so the
simulator is killed when Godot exits. The option makes the display bottom
write frames to shared memory and skips the SDL window (SDL starts on its
dummy video driver).

The name is a POSIX shared-memory object, which Linux exposes as
`/dev/shm/pebble-sim`; the leading slash is optional.

### Verify without Godot

```shell
python3 read_shm.py /pebble-sim --png /tmp/frame.png
```

If that prints a size and writes a PNG of the watch, the firmware half works.

## 3. Build the extension (glibc 2.34+)

Build both targets: the editor loads the debug library, and release exports
load the release library.

```shell
scons platform=linux target=template_debug api_version=4.7
scons platform=linux target=template_release api_version=4.7
```

## 4. Run the scene

Open `project.godot` and press play. `main.gd` creates a
`PebbleSimView`, sets `shm_name = "/pebble-sim"` and stretches it over the
window. The texture uses nearest filtering so watch pixels stay crisp.

The node exposes:

- `shm_name: String` — the simulator's `-F` name.
- `pebbleos_path: String` — optional path to the `pebbleos` binary; empty uses
  `res://addons/pebble-sim/pebbleos`. Supports `res://`, absolute paths, and
  paths relative to the addon directory. The simulator runs from the binary's
  directory so it finds `system_resources.pbpack` and writes `pebbleos-flash.bin`
  next to the binary.
- `pebbleos_bt_mac: String` — required Bluetooth address passed to `pebbleos` as
  `-a <MAC>`, in `XX:XX:XX:XX:XX:XX` form. The simulator is not launched if this
  is missing or invalid.
- `sunlight: bool` — the simulator's L-key palette, applied to the held frame.
- `bluetooth_hci: bool` — when true, passes `-b 9000` to the simulator to
  connect its Bluetooth HCI UART to an H4 controller on `localhost:9000` (for
  example Bumble's `tcp-server`). When false, no extra arguments are passed.

If the simulator restarts, the view remaps the object within a couple of
seconds, so a new run is picked up without restarting the scene.

## 5. Package for external use

If everything is working, go ahead and use the included `package.sh` script to
create a portable Godot project that can be removed from this repo. It writes
the project to `<output-path>` and then packs it into `<output-path>.tar.xz`.

## Input

The view is display-only for now; it does not forward mouse or keyboard input.
The simulator's remote-input endpoint already supports buttons, held-button
masks, swipes and touch (`PebbleOS/pebble/kernel/remote_input.h`), so forwarding input
means sending those messages over the Pebble protocol console — the same way
`pbl emulator touch` does (`PebbleOS/tools/libs/pbl-cli/pbl/emulator.py`). That is the
natural next step.

## Limitations

- Linux only; the frame sink and the extension both use POSIX shared memory
  under `/dev/shm`.
- Header/geometry changes during a run (a board change at runtime) are not
  synchronized by the seqlock; geometry is expected to be fixed at boot.

## TODO
- Input support
