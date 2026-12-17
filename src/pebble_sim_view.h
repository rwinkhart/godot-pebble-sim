#pragma once

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace godot {

// Draws the native PebbleOS simulator's framebuffer, published to POSIX
// shared memory by the `-F NAME` option of drivers/display/sdl/bottom.c.
//
// Create it in GDScript, name the shared-memory object and let it run:
//
//     var view := PebbleSimView.new()
//     view.shm_name = "/pebble-sim"
//     add_child(view)
//
// The shared-memory layout is drivers/display/sdl/sim_shm.h.
class PebbleSimView : public TextureRect {
  GDCLASS(PebbleSimView, TextureRect)

protected:
  static void _bind_methods();

public:
  PebbleSimView();
  ~PebbleSimView() override;

  void _ready() override;
  void _process(double delta) override;
  void _exit_tree() override;

  void set_shm_name(const String &p_name);
  String get_shm_name() const;

  // Optional override for the simulator binary; empty uses the bundled one.
  void set_pebbleos_path(const String &p_path);
  String get_pebbleos_path() const;

  // Required Bluetooth address in XX:XX:XX:XX:XX:XX form, passed as -a.
  void set_pebbleos_bt_mac(const String &p_mac);
  String get_pebbleos_bt_mac() const;

  // Show the panel's colors as they look in sunlight, like the simulator's L.
  void set_sunlight(bool p_enabled);
  bool get_sunlight() const;

  // Connect the Bluetooth HCI UART to an H4 controller on localhost:9000 (-b 9000).
  void set_bluetooth_hci(bool p_enabled);
  bool get_bluetooth_hci() const;

private:
  bool _open();
  void _close();
  bool _read_frame();
  void _decode();
  uint32_t _pixel(uint8_t p_value) const;

  String m_name = "/pebble-sim";
  String m_pebbleos_path;
  String m_pebbleos_bt_mac;
  bool m_sunlight = false;
  bool m_bluetooth_hci = false;
  int m_width = 0;
  int m_height = 0;
  uint32_t m_last_sequence = 0;
  double m_since_frame = 0.0;

  const uint8_t *m_map = nullptr;
  size_t m_map_size = 0;

  std::vector<uint8_t> m_raw;
  std::vector<uint8_t> m_mask;

  // Reused across frames: decoding allocates nothing once sized.
  PackedByteArray m_pixels;
  Ref<Image> m_image;

  Ref<ImageTexture> m_texture;
};

} // namespace godot
