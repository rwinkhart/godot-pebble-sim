#pragma once

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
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
  enum Button {
    BUTTON_BACK = 0,
    BUTTON_UP = 1,
    BUTTON_SELECT = 2,
    BUTTON_DOWN = 3,
  };

  enum SwipeDirection {
    SWIPE_UP = 0,
    SWIPE_DOWN = 1,
    SWIPE_LEFT = 2,
    SWIPE_RIGHT = 3,
  };

  enum RemoteInputResult {
    RESULT_OK = 0,
    RESULT_BUSY = 1,
    RESULT_INVALID = 2,
  };

  // Kind of notification reported by the host notification event.
  enum NotificationType {
    NOTIFICATION_MOBILE = 1 << 0,
    NOTIFICATION_PHONE_CALL = 1 << 1,
    NOTIFICATION_OTHER = 1 << 2,
    NOTIFICATION_REMINDER = 1 << 3,
  };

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

  // Leave pixels outside the display's round mask transparent instead of black,
  // so the scene behind the view shows through the corners. No effect on a
  // rectangular display.
  void set_hide_round_corners(bool p_enabled);
  bool get_hide_round_corners() const;

  // Connect the Bluetooth HCI UART to an H4 controller on localhost:9000 (-b 9000).
  void set_bluetooth_hci(bool p_enabled);
  bool get_bluetooth_hci() const;

  // TCP port for the simulator's console (-c PORT), used to inject input.
  // 0 disables the console connection. Set before adding the node to the tree.
  void set_console_port(int p_port);
  int get_console_port() const;

  // Whether the Pebble protocol session over the console is open.
  bool is_input_connected() const;

  // Inject input through the firmware's remote input endpoint (0xF00D).
  // Returns false if the request was not queued (for example, no session).
  // The firmware's answer arrives through the remote_input_ack signal.
  bool press_button(int p_button, int p_presses = 1, int p_hold_ms = 0, int p_gap_ms = 0);
  bool set_buttons(int p_mask);
  bool swipe(int p_direction, int p_duration_ms = 0);
  bool touch(int p_x1, int p_y1, int p_x2, int p_y2, int p_duration_ms = 0);

private:
  struct PendingFrame {
    std::vector<uint8_t> payload;
    std::vector<uint8_t> encoded;
    uint8_t seq = 0;
    double sent_time = 0.0;
    int tries = 0;
  };

  bool _open();
  void _close();
  bool _read_frame();
  void _decode();
  uint32_t _pixel(uint8_t p_value) const;

  void _update_input(double p_delta);
  void _start_connect();
  void _on_console_connected();
  void _disconnect_console(bool p_notify);
  void _read_in();
  void _flush_out();
  void _process_rx();
  void _handle_frame(char p_channel, const std::vector<uint8_t> &p_raw);
  void _handle_console_ack(uint8_t p_seq);
  void _handle_pp_payload(const std::vector<uint8_t> &p_payload);
  void _process_pp_stream();
  void _handle_notification_event(const uint8_t *p_data, size_t p_len);
  void _append_out(const std::vector<uint8_t> &p_bytes);
  void _send_console_ack(uint8_t p_seq);
  void _send_open_frame();
  bool _send_remote_input(const std::vector<uint8_t> &p_payload);

  String m_name = "/pebble-sim";
  String m_pebbleos_path;
  String m_pebbleos_bt_mac;
  bool m_sunlight = false;
  bool m_hide_round_corners = false;
  bool m_bluetooth_hci = false;
  int m_console_port = 12345;
  int m_width = 0;
  int m_height = 0;
  uint32_t m_last_sequence = 0;
  double m_since_frame = 0.0;

  int m_sock = -1;
  bool m_connecting = false;
  double m_elapsed = 0.0;
  double m_next_connect_time = 0.0;
  double m_next_open_time = 0.0;
  double m_open_deadline = 0.0;
  bool m_session_open = false;
  uint8_t m_tx_seq = 0;
  std::array<int, 256> m_last_rx_seq{};
  std::vector<uint8_t> m_rx;
  std::vector<uint8_t> m_out;
  size_t m_out_offset = 0;
  std::vector<uint8_t> m_pp_rx;
  std::deque<PendingFrame> m_frame_queue;
  PendingFrame m_inflight;
  bool m_has_inflight = false;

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
