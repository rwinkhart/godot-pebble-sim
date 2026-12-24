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

The extension launches it automatically with `-F /pebble-sim -a <MAC> -c <port>`
through the `pebble_sim_launch_wrapper` helper, which sets
`PR_SET_PDEATHSIG` so the simulator is killed when Godot exits. `-F` makes the
display bottom write frames to shared memory and skips the SDL window (SDL
starts on its dummy video driver), and `-c` serves the firmware console on a
loopback TCP port for input injection.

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
- `hide_round_corners: bool` — leave the pixels outside a round display's mask
  transparent instead of black, so whatever is behind the view shows through
  the corners. No effect on a rectangular display.
- `bluetooth_hci: bool` — when true, passes `-b 9000` to the simulator to
  connect its Bluetooth HCI UART to an H4 controller on `localhost:9000` (for
  example Bumble's `tcp-server`). When false, no extra arguments are passed.
- `console_port: int` — TCP port passed to the simulator as `-c <port>` for
  the console connection used to inject input. Defaults to `12345`; set to `0`
  to disable input. Set it before adding the node to the tree.

If the simulator restarts, the view remaps the object within a couple of
seconds, so a new run is picked up without restarting the scene.

## 5. Package for external use

If everything is working, go ahead and use the included `package.sh` script to
create a portable Godot project that can be removed from this repo. It writes
the project to `<output-path>` and then packs it into `<output-path>.tar.xz`.

## Input

The view controls the watch through the firmware's remote input endpoint
(`PebbleOS/pebble/src/services/remote_input/service.c`) over the simulator's
console. It opens the Pebble protocol session over the console's binary-frame
channel and speaks the protocol directly, with no Python or `libpebble2`
dependency.

`is_input_connected()` reports whether the console session is ready, and
`input_connection_changed(connected)` fires when it opens or closes. Input
calls return `false` if the request was not queued (usually because the
session is not ready yet):

```gdscript
view.press_button(PebbleSimView.BUTTON_SELECT) # 1 press
view.press_button(PebbleSimView.BUTTON_UP, 2, 50, 20) # 2 presses, 50 ms hold, 20 ms gap
view.set_buttons((1 << PebbleSimView.BUTTON_UP) | (1 << PebbleSimView.BUTTON_SELECT)) # held chord
view.set_buttons(0) # release all held buttons
view.swipe(PebbleSimView.SWIPE_LEFT, 150)
view.touch(100, 80, 100, 80, 100) # tap; a different end point drags
```

Button IDs are `BUTTON_BACK`, `BUTTON_UP`, `BUTTON_SELECT` and `BUTTON_DOWN`;
swipe directions are `SWIPE_UP`, `SWIPE_DOWN`, `SWIPE_LEFT` and `SWIPE_RIGHT`.
The firmware answers every request with `remote_input_ack(command, status)`,
where status is `RESULT_OK`, `RESULT_BUSY` (another injected sequence is still
running) or `RESULT_INVALID`. Swipes and touch require a touch-enabled board
and touch service; buttons work everywhere.

## Notifications

`notification_received(notification_id, notification_type)` fires when the
watch receives a new notification or reminder that its alert policy accepts,
from any source (phone/ANCS, timeline reminders, or notifications created on
the watch). Notifications suppressed by Do Not Disturb, alert preferences, or
low power mode do not fire it, and navigating notifications already stored in
history does not fire it either. The id is formatted like Pebble's
`uuid_to_string()` (`{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}`), and the type is
one of `NOTIFICATION_MOBILE`, `NOTIFICATION_PHONE_CALL`, `NOTIFICATION_OTHER`,
or `NOTIFICATION_REMINDER`.

The firmware sends this event as a console frame on channel `N` (defined in
`PebbleOS/pebble/apps/common/popups/notifications/notification_window.c`), so
the console connection (`console_port`) must be enabled.

```gdscript
view.notification_received.connect(func(id: String, type: int):
    print("notification: ", id, " type ", type)
)
```

## Limitations

- Linux only; the frame sink and the extension both use POSIX shared memory
  under `/dev/shm`.
- Header/geometry changes during a run (a board change at runtime) are not
  synchronized by the seqlock; geometry is expected to be fixed at boot.
- The simulator console serves one TCP client at a time, so when the view is
  connected, external tools such as `pbl console` cannot use the same port.
