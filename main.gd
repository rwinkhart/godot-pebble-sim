extends Control

# The shared-memory name must match the simulator's `-F NAME` argument.
const SHM_NAME := "/pebble-sim"
# Required static Bluetooth address, passed to the simulator as `-a`.
const BT_MAC := "C0:00:00:00:00:01"

func _ready() -> void:
	var view := PebbleSimView.new()
	view.name = "PebbleSimView"
	view.shm_name = SHM_NAME
	view.pebbleos_bt_mac = BT_MAC
	view.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	view.stretch_mode = TextureRect.STRETCH_KEEP_ASPECT_CENTERED
	add_child(view)
	view.set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)
