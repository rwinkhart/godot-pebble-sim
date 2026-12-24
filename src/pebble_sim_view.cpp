#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "pebble_sim_view.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/error_macros.hpp>
#include <godot_cpp/core/property_info.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

#include "sim_shm.h"

using namespace godot;

extern char **environ;

namespace {

pid_t s_sim_pid = -1;

// Resolves a res:// path to the filesystem. In the editor res:// maps to the
// project directory, but in exported builds it is packed into the PCK and
// globalize_path() returns a path relative to the executable's directory
// instead of an absolute one.
String resolve_res_path(const String &p_path) {
  if (!p_path.begins_with("res://")) {
    return p_path;
  }
  ProjectSettings *settings = ProjectSettings::get_singleton();
  String global = settings != nullptr ? settings->globalize_path(p_path) : String();
  if (!global.is_empty() && global.is_absolute_path()) {
    return global;
  }
  String relative = global.is_empty() ? p_path.substr(6) : global;
  String exe_dir = OS::get_singleton()->get_executable_path().get_base_dir();
  return exe_dir.path_join(relative);
}

// Console frame and Pebble protocol transport constants, from
// PebbleOS/docs/subsystems/console.md and PebbleOS/subsys/pp/transports/console.c.
constexpr uint8_t kConsoleEsc = 0x1b;
constexpr char kConsoleChannelPp = 'P';
constexpr char kConsoleChannelAck = 'A';
constexpr char kConsoleChannelNotification = 'N';
constexpr uint8_t kNotificationEventAdded = 1u;
constexpr size_t kNotificationEventUuidSize = 16u;
constexpr size_t kUuidStringBufferLength = 38u;
constexpr uint8_t kPpOpcodeData = 1u;
constexpr uint8_t kPpOpcodeOpen = 2u;
constexpr uint8_t kPpOpcodeClose = 3u;
constexpr uint16_t kRemoteInputEndpoint = 0xf00du;
constexpr size_t kConsoleFrameMtu = 512u;
constexpr size_t kPpMss = kConsoleFrameMtu - 1u;
constexpr size_t kMaxConsoleFrameEncoded = 1024u;
constexpr double kConsoleAckTimeout = 1.0;
constexpr int kConsoleMaxTries = 25;
constexpr double kConsoleReconnectDelay = 0.5;

uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
  crc = ~crc;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

uint32_t frame_crc(char channel, const uint8_t *data, size_t len) {
  const uint8_t channel_byte = static_cast<uint8_t>(channel);
  uint32_t crc = crc32_update(0u, &channel_byte, 1u);
  return crc32_update(crc, data, len);
}

const char kB64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::vector<uint8_t> base64_encode(const uint8_t *data, size_t len) {
  std::vector<uint8_t> out;
  out.reserve(((len + 2u) / 3u) * 4u);
  for (size_t i = 0; i < len; i += 3u) {
    const uint32_t b0 = data[i];
    const uint32_t b1 = (i + 1u < len) ? data[i + 1u] : 0u;
    const uint32_t b2 = (i + 2u < len) ? data[i + 2u] : 0u;
    const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(static_cast<uint8_t>(kB64Alphabet[(v >> 18) & 0x3fu]));
    out.push_back(static_cast<uint8_t>(kB64Alphabet[(v >> 12) & 0x3fu]));
    out.push_back(i + 1u < len ? static_cast<uint8_t>(kB64Alphabet[(v >> 6) & 0x3fu]) : '=');
    out.push_back(i + 2u < len ? static_cast<uint8_t>(kB64Alphabet[v & 0x3fu]) : '=');
  }
  return out;
}

int base64_value(uint8_t c) {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 26;
  }
  if (c >= '0' && c <= '9') {
    return c - '0' + 52;
  }
  if (c == '+') {
    return 62;
  }
  if (c == '/') {
    return 63;
  }
  return -1;
}

bool base64_decode(const uint8_t *data, size_t len, std::vector<uint8_t> &out) {
  out.clear();
  if (len == 0u || (len % 4u) != 0u) {
    return false;
  }
  out.reserve((len / 4u) * 3u);
  for (size_t i = 0; i < len; i += 4u) {
    int values[4];
    int padding = 0;
    for (int j = 0; j < 4; j++) {
      const uint8_t c = data[i + j];
      if (c == '=') {
        if (j < 2 || i + 4u != len) {
          return false;
        }
        values[j] = 0;
        padding++;
      } else {
        if (padding > 0) {
          return false;
        }
        const int v = base64_value(c);
        if (v < 0) {
          return false;
        }
        values[j] = v;
      }
    }
    const uint32_t v = (static_cast<uint32_t>(values[0]) << 18) |
                       (static_cast<uint32_t>(values[1]) << 12) |
                       (static_cast<uint32_t>(values[2]) << 6) |
                       static_cast<uint32_t>(values[3]);
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
    if (padding < 2) {
      out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    }
    if (padding < 1) {
      out.push_back(static_cast<uint8_t>(v & 0xffu));
    }
  }
  return true;
}

std::vector<uint8_t> encode_console_frame(char channel, uint8_t seq,
                                          const std::vector<uint8_t> &payload) {
  std::vector<uint8_t> raw;
  raw.reserve(1u + payload.size() + 4u);
  raw.push_back(seq);
  raw.insert(raw.end(), payload.begin(), payload.end());
  const uint32_t crc = frame_crc(channel, raw.data(), raw.size());
  raw.push_back(static_cast<uint8_t>(crc & 0xffu));
  raw.push_back(static_cast<uint8_t>((crc >> 8) & 0xffu));
  raw.push_back(static_cast<uint8_t>((crc >> 16) & 0xffu));
  raw.push_back(static_cast<uint8_t>((crc >> 24) & 0xffu));

  const std::vector<uint8_t> encoded = base64_encode(raw.data(), raw.size());
  std::vector<uint8_t> frame;
  frame.reserve(2u + 1u + encoded.size() + 2u);
  frame.push_back(kConsoleEsc);
  frame.push_back('_');
  frame.push_back(static_cast<uint8_t>(channel));
  frame.insert(frame.end(), encoded.begin(), encoded.end());
  frame.push_back(kConsoleEsc);
  frame.push_back('\\');
  return frame;
}

void append_be16(std::vector<uint8_t> &out, uint16_t value) {
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xffu));
  out.push_back(static_cast<uint8_t>(value & 0xffu));
}

void reap_simulator() {
  if (s_sim_pid <= 0) {
    return;
  }
  int status = 0;
  pid_t result = waitpid(s_sim_pid, &status, WNOHANG);
  if (result == s_sim_pid || (result < 0 && errno == ECHILD)) {
    s_sim_pid = -1;
  }
}

bool is_valid_bt_mac(const String &p_mac) {
  if (p_mac.length() != 17) {
    return false;
  }
  for (int i = 0; i < 17; i++) {
    const char32_t c = p_mac[i];
    if (i % 3 == 2) {
      if (c != ':') {
        return false;
      }
    } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                 (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

void launch_simulator(const String &p_shm_name, const String &p_pebbleos_path,
                      const String &p_bt_mac, bool p_bluetooth_hci, int p_console_port) {
  if (s_sim_pid > 0) {
    int status = 0;
    if (waitpid(s_sim_pid, &status, WNOHANG) == 0) {
      return;
    }
    s_sim_pid = -1;
  }

  if (p_bt_mac.is_empty()) {
    ERR_PRINT("PebbleSim: pebbleos_bt_mac is required (XX:XX:XX:XX:XX:XX)");
    return;
  }
  if (!is_valid_bt_mac(p_bt_mac)) {
    ERR_PRINT(String("PebbleSim: invalid pebbleos_bt_mac ") + p_bt_mac +
              String("; expected XX:XX:XX:XX:XX:XX"));
    return;
  }

  // Remove any stale shared-memory object left by a previous run so the
  // simulator creates a fresh one and we don't read its old frames.
  if (!p_shm_name.is_empty()) {
    // Match the simulator, which always uses a leading '/' for the name.
    CharString stale_shm = String(p_shm_name.begins_with("/") ? p_shm_name : "/" + p_shm_name).utf8();
    if (shm_unlink(stale_shm.get_data()) != 0 && errno != ENOENT) {
      WARN_PRINT(String("PebbleSim: failed to remove stale shared memory ") +
                 p_shm_name + String(": ") + String(strerror(errno)));
    }
  }

  ProjectSettings *settings = ProjectSettings::get_singleton();
  if (settings == nullptr) {
    return;
  }

  const String addon_dir = resolve_res_path("res://addons/pebble-sim");
  const String wrapper_path = addon_dir.path_join("bin/pebble_sim_launch_wrapper");

  String pebbleos_path = p_pebbleos_path;
  if (pebbleos_path.is_empty()) {
    pebbleos_path = addon_dir.path_join("pebbleos");
  } else {
    pebbleos_path = resolve_res_path(pebbleos_path);
    if (pebbleos_path.is_relative_path()) {
      pebbleos_path = addon_dir.path_join(pebbleos_path);
    }
  }

  // Run from the binary's directory so pebbleos finds its resources and keeps
  // pebbleos-flash.bin next to itself.
  String work_dir = pebbleos_path.get_base_dir();
  if (work_dir.is_empty()) {
    work_dir = addon_dir;
  }

  CharString wrapper = wrapper_path.utf8();
  CharString pebbleos = pebbleos_path.utf8();
  CharString shm = p_shm_name.utf8();
  CharString bt_mac = p_bt_mac.utf8();
  CharString workdir = work_dir.utf8();
  CharString console_port = String::num_int64(p_console_port).utf8();
  std::vector<char *> argv = {
      const_cast<char *>(wrapper.get_data()),
      const_cast<char *>(pebbleos.get_data()),
      const_cast<char *>("-F"),
      const_cast<char *>(shm.get_data()),
      const_cast<char *>("-a"),
      const_cast<char *>(bt_mac.get_data()),
  };
  if (p_console_port > 0 && p_console_port <= 65535) {
    argv.push_back(const_cast<char *>("-c"));
    argv.push_back(const_cast<char *>(console_port.get_data()));
  }
  if (p_bluetooth_hci) {
    argv.push_back(const_cast<char *>("-b"));
    argv.push_back(const_cast<char *>("9000"));
  }
  argv.push_back(nullptr);

  posix_spawn_file_actions_t actions;
  int err = posix_spawn_file_actions_init(&actions);
  if (err != 0) {
    ERR_PRINT("PebbleSim: failed to initialize spawn actions");
    return;
  }
  posix_spawn_file_actions_addchdir_np(&actions, workdir.get_data());

  pid_t pid = -1;
  err = posix_spawn(&pid, wrapper.get_data(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (err != 0) {
    ERR_PRINT("PebbleSim: failed to launch simulator wrapper");
    ERR_PRINT(wrapper_path);
    return;
  }
  s_sim_pid = pid;
}

} // namespace

// The same palette the simulator's SDL window uses (drivers/display/sdl/bottom.c).
static const uint32_t s_sunlight_lut[64] = {
    0x000000, 0x001e41, 0x004387, 0x0068ca, 0x2b4a2c, 0x27514f, 0x16638d, 0x007dce,
    0x5e9860, 0x5c9b72, 0x57a5a2, 0x4cb4db, 0x8ee391, 0x8ee69e, 0x8aebc0, 0x84f5f1,
    0x4a161b, 0x482748, 0x40488a, 0x2f6bcc, 0x564e36, 0x545454, 0x4f6790, 0x4180d0,
    0x759a64, 0x759d76, 0x71a6a4, 0x69b5dd, 0x9ee594, 0x9de7a0, 0x9becc2, 0x95f6f2,
    0x99353f, 0x983e5a, 0x955694, 0x8f74d2, 0x9d5b4d, 0x9d6064, 0x9a7099, 0x9587d5,
    0xafa072, 0xaea382, 0xababab, 0xa7bae2, 0xc9e89d, 0xc9eaa7, 0xc7f0c8, 0xc3f9f7,
    0xe35462, 0xe25874, 0xe16aa3, 0xde83dc, 0xe66e6b, 0xe6727c, 0xe37fa7, 0xe194df,
    0xf1aa86, 0xf1ad93, 0xefb5b8, 0xecc3eb, 0xffeeab, 0xfff1b5, 0xfff6d3, 0xffffff,
};

PebbleSimView::PebbleSimView() {
  m_last_rx_seq.fill(-1);
}

PebbleSimView::~PebbleSimView() {
  _disconnect_console(false);
  _close();
}

void PebbleSimView::_bind_methods() {
  ClassDB::bind_method(D_METHOD("set_shm_name", "name"), &PebbleSimView::set_shm_name);
  ClassDB::bind_method(D_METHOD("get_shm_name"), &PebbleSimView::get_shm_name);
  ADD_PROPERTY(PropertyInfo(Variant::STRING, "shm_name"), "set_shm_name", "get_shm_name");

  ClassDB::bind_method(D_METHOD("set_pebbleos_path", "path"), &PebbleSimView::set_pebbleos_path);
  ClassDB::bind_method(D_METHOD("get_pebbleos_path"), &PebbleSimView::get_pebbleos_path);
  ADD_PROPERTY(PropertyInfo(Variant::STRING, "pebbleos_path"), "set_pebbleos_path", "get_pebbleos_path");

  ClassDB::bind_method(D_METHOD("set_pebbleos_bt_mac", "mac"), &PebbleSimView::set_pebbleos_bt_mac);
  ClassDB::bind_method(D_METHOD("get_pebbleos_bt_mac"), &PebbleSimView::get_pebbleos_bt_mac);
  ADD_PROPERTY(PropertyInfo(Variant::STRING, "pebbleos_bt_mac"), "set_pebbleos_bt_mac", "get_pebbleos_bt_mac");

  ClassDB::bind_method(D_METHOD("set_sunlight", "enabled"), &PebbleSimView::set_sunlight);
  ClassDB::bind_method(D_METHOD("get_sunlight"), &PebbleSimView::get_sunlight);
  ADD_PROPERTY(PropertyInfo(Variant::BOOL, "sunlight"), "set_sunlight", "get_sunlight");

  ClassDB::bind_method(D_METHOD("set_hide_round_corners", "enabled"),
                       &PebbleSimView::set_hide_round_corners);
  ClassDB::bind_method(D_METHOD("get_hide_round_corners"), &PebbleSimView::get_hide_round_corners);
  ADD_PROPERTY(PropertyInfo(Variant::BOOL, "hide_round_corners"), "set_hide_round_corners",
               "get_hide_round_corners");

  ClassDB::bind_method(D_METHOD("set_bluetooth_hci", "enabled"), &PebbleSimView::set_bluetooth_hci);
  ClassDB::bind_method(D_METHOD("get_bluetooth_hci"), &PebbleSimView::get_bluetooth_hci);
  ADD_PROPERTY(PropertyInfo(Variant::BOOL, "bluetooth_hci"), "set_bluetooth_hci", "get_bluetooth_hci");

  ClassDB::bind_method(D_METHOD("set_console_port", "port"), &PebbleSimView::set_console_port);
  ClassDB::bind_method(D_METHOD("get_console_port"), &PebbleSimView::get_console_port);
  ADD_PROPERTY(PropertyInfo(Variant::INT, "console_port"), "set_console_port", "get_console_port");

  ClassDB::bind_method(D_METHOD("is_input_connected"), &PebbleSimView::is_input_connected);
  ClassDB::bind_method(D_METHOD("press_button", "button", "presses", "hold_ms", "gap_ms"),
                       &PebbleSimView::press_button, DEFVAL(1), DEFVAL(0), DEFVAL(0));
  ClassDB::bind_method(D_METHOD("set_buttons", "mask"), &PebbleSimView::set_buttons);
  ClassDB::bind_method(D_METHOD("swipe", "direction", "duration_ms"), &PebbleSimView::swipe,
                       DEFVAL(0));
  ClassDB::bind_method(D_METHOD("touch", "x1", "y1", "x2", "y2", "duration_ms"),
                       &PebbleSimView::touch, DEFVAL(0));

  ADD_SIGNAL(MethodInfo("input_connection_changed", PropertyInfo(Variant::BOOL, "connected")));
  ADD_SIGNAL(MethodInfo("remote_input_ack", PropertyInfo(Variant::INT, "command"),
                        PropertyInfo(Variant::INT, "status")));
  ADD_SIGNAL(MethodInfo("notification_received", PropertyInfo(Variant::STRING, "notification_id"),
                        PropertyInfo(Variant::INT, "notification_type")));

  BIND_CONSTANT(BUTTON_BACK);
  BIND_CONSTANT(BUTTON_UP);
  BIND_CONSTANT(BUTTON_SELECT);
  BIND_CONSTANT(BUTTON_DOWN);
  BIND_CONSTANT(SWIPE_UP);
  BIND_CONSTANT(SWIPE_DOWN);
  BIND_CONSTANT(SWIPE_LEFT);
  BIND_CONSTANT(SWIPE_RIGHT);
  BIND_CONSTANT(RESULT_OK);
  BIND_CONSTANT(RESULT_BUSY);
  BIND_CONSTANT(RESULT_INVALID);
  BIND_CONSTANT(NOTIFICATION_MOBILE);
  BIND_CONSTANT(NOTIFICATION_PHONE_CALL);
  BIND_CONSTANT(NOTIFICATION_OTHER);
  BIND_CONSTANT(NOTIFICATION_REMINDER);
}

void PebbleSimView::_ready() {
  set_process(true);
  // Watch pixels are not meant to be smoothed.
  set_texture_filter(TEXTURE_FILTER_NEAREST);
  launch_simulator(m_name, m_pebbleos_path, m_pebbleos_bt_mac, m_bluetooth_hci, m_console_port);
}

void PebbleSimView::_exit_tree() {
  _disconnect_console(false);
  _close();
}

void PebbleSimView::set_shm_name(const String &p_name) {
  if (m_name == p_name) {
    return;
  }
  m_name = p_name;
  _close();
  m_last_sequence = 0;
}

String PebbleSimView::get_shm_name() const {
  return m_name;
}

void PebbleSimView::set_pebbleos_path(const String &p_path) {
  m_pebbleos_path = p_path;
}

String PebbleSimView::get_pebbleos_path() const {
  return m_pebbleos_path;
}

void PebbleSimView::set_pebbleos_bt_mac(const String &p_mac) {
  m_pebbleos_bt_mac = p_mac;
}

String PebbleSimView::get_pebbleos_bt_mac() const {
  return m_pebbleos_bt_mac;
}

void PebbleSimView::set_sunlight(bool p_enabled) {
  if (m_sunlight == p_enabled) {
    return;
  }
  m_sunlight = p_enabled;
  // Re-color the frame already held rather than waiting for the next one.
  if (m_width > 0 && !m_raw.empty()) {
    _decode();
  }
}

bool PebbleSimView::get_sunlight() const {
  return m_sunlight;
}

void PebbleSimView::set_hide_round_corners(bool p_enabled) {
  if (m_hide_round_corners == p_enabled) {
    return;
  }
  m_hide_round_corners = p_enabled;
  // Re-color the frame already held rather than waiting for the next one.
  if (m_width > 0 && !m_raw.empty()) {
    _decode();
  }
}

bool PebbleSimView::get_hide_round_corners() const {
  return m_hide_round_corners;
}

void PebbleSimView::set_bluetooth_hci(bool p_enabled) {
  m_bluetooth_hci = p_enabled;
}

bool PebbleSimView::get_bluetooth_hci() const {
  return m_bluetooth_hci;
}

void PebbleSimView::set_console_port(int p_port) {
  if (m_console_port == p_port) {
    return;
  }
  m_console_port = p_port;
  if (m_sock >= 0 || m_connecting) {
    _disconnect_console(true);
  }
}

int PebbleSimView::get_console_port() const {
  return m_console_port;
}

bool PebbleSimView::is_input_connected() const {
  return m_sock >= 0 && m_session_open;
}

bool PebbleSimView::press_button(int p_button, int p_presses, int p_hold_ms, int p_gap_ms) {
  if (p_button < 0 || p_button > 3) {
    ERR_PRINT("PebbleSim: button must be 0 (Back), 1 (Up), 2 (Select) or 3 (Down)");
    return false;
  }
  if (p_presses < 0 || p_presses > 255) {
    ERR_PRINT("PebbleSim: presses must be 0-255");
    return false;
  }
  if (p_hold_ms < 0 || p_hold_ms > 65535) {
    ERR_PRINT("PebbleSim: hold_ms must be 0-65535");
    return false;
  }
  if (p_gap_ms < 0 || p_gap_ms > 65535) {
    ERR_PRINT("PebbleSim: gap_ms must be 0-65535");
    return false;
  }

  std::vector<uint8_t> payload;
  payload.reserve(7u);
  payload.push_back(0x00u);
  payload.push_back(static_cast<uint8_t>(p_button));
  payload.push_back(static_cast<uint8_t>(p_presses));
  append_be16(payload, static_cast<uint16_t>(p_hold_ms));
  append_be16(payload, static_cast<uint16_t>(p_gap_ms));
  return _send_remote_input(payload);
}

bool PebbleSimView::set_buttons(int p_mask) {
  if (p_mask < 0 || p_mask > 15) {
    ERR_PRINT("PebbleSim: button mask must be 0-15 (bits 0-3 select Back, Up, Select, Down)");
    return false;
  }
  std::vector<uint8_t> payload = {0x02u, static_cast<uint8_t>(p_mask)};
  return _send_remote_input(payload);
}

bool PebbleSimView::swipe(int p_direction, int p_duration_ms) {
  if (p_direction < 0 || p_direction > 3) {
    ERR_PRINT("PebbleSim: swipe direction must be 0 (up), 1 (down), 2 (left) or 3 (right)");
    return false;
  }
  if (p_duration_ms < 0 || p_duration_ms > 65535) {
    ERR_PRINT("PebbleSim: duration_ms must be 0-65535");
    return false;
  }
  std::vector<uint8_t> payload = {0x01u, static_cast<uint8_t>(p_direction)};
  append_be16(payload, static_cast<uint16_t>(p_duration_ms));
  return _send_remote_input(payload);
}

bool PebbleSimView::touch(int p_x1, int p_y1, int p_x2, int p_y2, int p_duration_ms) {
  if (p_x1 < -32768 || p_x1 > 32767 || p_y1 < -32768 || p_y1 > 32767 ||
      p_x2 < -32768 || p_x2 > 32767 || p_y2 < -32768 || p_y2 > 32767) {
    ERR_PRINT("PebbleSim: touch coordinates must fit in signed 16 bits");
    return false;
  }
  if (p_duration_ms < 0 || p_duration_ms > 65535) {
    ERR_PRINT("PebbleSim: duration_ms must be 0-65535");
    return false;
  }
  std::vector<uint8_t> payload;
  payload.reserve(11u);
  payload.push_back(0x03u);
  append_be16(payload, static_cast<uint16_t>(static_cast<int16_t>(p_x1)));
  append_be16(payload, static_cast<uint16_t>(static_cast<int16_t>(p_y1)));
  append_be16(payload, static_cast<uint16_t>(static_cast<int16_t>(p_x2)));
  append_be16(payload, static_cast<uint16_t>(static_cast<int16_t>(p_y2)));
  append_be16(payload, static_cast<uint16_t>(p_duration_ms));
  return _send_remote_input(payload);
}

void PebbleSimView::_update_input(double p_delta) {
  m_elapsed += p_delta;

  if (m_sock < 0) {
    if (m_console_port > 0 && m_console_port <= 65535 && m_elapsed >= m_next_connect_time) {
      _start_connect();
    }
    return;
  }

  if (m_connecting) {
    struct pollfd pfd = {m_sock, POLLOUT, 0};
    const int ready = poll(&pfd, 1, 0);
    if (ready < 0) {
      if (errno != EINTR) {
        _disconnect_console(true);
      }
      return;
    }
    if (ready == 0) {
      return;
    }
    int error = 0;
    socklen_t error_len = sizeof(error);
    if (getsockopt(m_sock, SOL_SOCKET, SO_ERROR, &error, &error_len) != 0) {
      error = errno;
    }
    if (error != 0) {
      _disconnect_console(true);
      return;
    }
    m_connecting = false;
    _on_console_connected();
  }

  _read_in();
  if (m_sock < 0) {
    return;
  }
  _process_rx();
  if (m_sock < 0) {
    return;
  }

  if (!m_session_open) {
    if (m_elapsed >= m_next_open_time) {
      _send_open_frame();
      m_next_open_time = m_elapsed + 1.0;
    }
    if (m_elapsed >= m_open_deadline) {
      _disconnect_console(true);
      return;
    }
  } else if (m_has_inflight) {
    if (m_elapsed - m_inflight.sent_time >= kConsoleAckTimeout) {
      if (m_inflight.tries >= kConsoleMaxTries) {
        _disconnect_console(true);
        return;
      }
      m_inflight.tries++;
      m_inflight.sent_time = m_elapsed;
      _append_out(m_inflight.encoded);
    }
  } else if (!m_frame_queue.empty()) {
    m_inflight = std::move(m_frame_queue.front());
    m_frame_queue.pop_front();
    m_tx_seq = static_cast<uint8_t>((m_tx_seq % 255u) + 1u);
    m_inflight.seq = m_tx_seq;
    m_inflight.encoded = encode_console_frame(kConsoleChannelPp, m_inflight.seq, m_inflight.payload);
    m_inflight.sent_time = m_elapsed;
    m_inflight.tries = 0;
    m_has_inflight = true;
    _append_out(m_inflight.encoded);
  }

  _flush_out();
}

void PebbleSimView::_start_connect() {
  const int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    m_next_connect_time = m_elapsed + kConsoleReconnectDelay;
    return;
  }

  struct sockaddr_in addr;
  std::memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(m_console_port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  const int result = ::connect(fd, reinterpret_cast<const struct sockaddr *>(&addr), sizeof(addr));
  if (result == 0) {
    m_sock = fd;
    m_connecting = false;
    _on_console_connected();
    return;
  }
  if (errno == EINPROGRESS) {
    m_sock = fd;
    m_connecting = true;
    return;
  }

  close(fd);
  m_next_connect_time = m_elapsed + kConsoleReconnectDelay;
}

void PebbleSimView::_on_console_connected() {
  m_connecting = false;
  m_session_open = false;
  m_rx.clear();
  m_out.clear();
  m_out_offset = 0;
  m_pp_rx.clear();
  m_frame_queue.clear();
  m_has_inflight = false;
  m_inflight = PendingFrame{};
  m_last_rx_seq.fill(-1);
  m_tx_seq = 0;
  m_open_deadline = m_elapsed + 10.0;
  _send_open_frame();
  m_next_open_time = m_elapsed + 1.0;
}

void PebbleSimView::_disconnect_console(bool p_notify) {
  const bool was_open = m_session_open;
  if (m_sock >= 0) {
    close(m_sock);
    m_sock = -1;
  }
  m_connecting = false;
  m_session_open = false;
  m_rx.clear();
  m_out.clear();
  m_out_offset = 0;
  m_pp_rx.clear();
  m_frame_queue.clear();
  m_has_inflight = false;
  m_inflight = PendingFrame{};
  m_last_rx_seq.fill(-1);
  m_next_connect_time = m_elapsed + kConsoleReconnectDelay;
  if (p_notify && was_open) {
    emit_signal("input_connection_changed", false);
  }
}

void PebbleSimView::_read_in() {
  uint8_t buffer[4096];
  for (;;) {
    const ssize_t received = recv(m_sock, buffer, sizeof(buffer), 0);
    if (received > 0) {
      m_rx.insert(m_rx.end(), buffer, buffer + received);
      continue;
    }
    if (received == 0) {
      _disconnect_console(true);
      return;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return;
    }
    _disconnect_console(true);
    return;
  }
}

void PebbleSimView::_flush_out() {
  if (m_sock < 0) {
    return;
  }
  while (m_out_offset < m_out.size()) {
    const ssize_t sent =
        send(m_sock, m_out.data() + m_out_offset, m_out.size() - m_out_offset, MSG_NOSIGNAL);
    if (sent > 0) {
      m_out_offset += static_cast<size_t>(sent);
      continue;
    }
    if (sent < 0 && errno == EINTR) {
      continue;
    }
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return;
    }
    _disconnect_console(true);
    return;
  }
  m_out.clear();
  m_out_offset = 0;
}

void PebbleSimView::_process_rx() {
  for (;;) {
    size_t start = m_rx.size();
    for (size_t i = 0; i + 1u < m_rx.size(); i++) {
      if (m_rx[i] == kConsoleEsc && m_rx[i + 1u] == '_') {
        start = i;
        break;
      }
    }
    if (start == m_rx.size()) {
      if (!m_rx.empty()) {
        if (m_rx.back() == kConsoleEsc) {
          if (m_rx.size() > 1u) {
            m_rx.erase(m_rx.begin(), m_rx.end() - 1);
          }
        } else {
          m_rx.clear();
        }
      }
      return;
    }
    if (start > 0) {
      m_rx.erase(m_rx.begin(), m_rx.begin() + start);
    }
    if (m_rx.size() < 3u) {
      return;
    }

    size_t end = m_rx.size();
    for (size_t i = 3u; i + 1u < m_rx.size(); i++) {
      if (m_rx[i] == kConsoleEsc && m_rx[i + 1u] == '\\') {
        end = i;
        break;
      }
    }
    if (end == m_rx.size()) {
      if (m_rx.size() > kMaxConsoleFrameEncoded) {
        m_rx.erase(m_rx.begin(), m_rx.begin() + 2);
        continue;
      }
      return;
    }

    const char channel = static_cast<char>(m_rx[2]);
    std::vector<uint8_t> raw;
    const bool decoded = base64_decode(m_rx.data() + 3u, end - 3u, raw);
    m_rx.erase(m_rx.begin(), m_rx.begin() + end + 2u);
    if (decoded) {
      _handle_frame(channel, raw);
    }
  }
}

void PebbleSimView::_handle_frame(char p_channel, const std::vector<uint8_t> &p_raw) {
  if (p_raw.size() < 5u) {
    return;
  }
  const size_t body_len = p_raw.size() - 4u;
  const uint32_t expected_crc = static_cast<uint32_t>(p_raw[body_len]) |
                                (static_cast<uint32_t>(p_raw[body_len + 1u]) << 8) |
                                (static_cast<uint32_t>(p_raw[body_len + 2u]) << 16) |
                                (static_cast<uint32_t>(p_raw[body_len + 3u]) << 24);
  if (frame_crc(p_channel, p_raw.data(), body_len) != expected_crc) {
    return;
  }

  const uint8_t seq = p_raw[0];
  if (p_channel == kConsoleChannelAck) {
    if (body_len >= 2u) {
      _handle_console_ack(p_raw[1]);
    }
    return;
  }

  if (seq != 0u) {
    _send_console_ack(seq);
    const size_t index = static_cast<uint8_t>(p_channel);
    if (m_last_rx_seq[index] == static_cast<int>(seq)) {
      return;
    }
    m_last_rx_seq[index] = static_cast<int>(seq);
  }

  if (p_channel == kConsoleChannelPp) {
    const std::vector<uint8_t> payload(p_raw.begin() + 1, p_raw.begin() + body_len);
    _handle_pp_payload(payload);
  } else if (p_channel == kConsoleChannelNotification) {
    _handle_notification_event(p_raw.data() + 1u, body_len - 1u);
  }
}

void PebbleSimView::_handle_console_ack(uint8_t p_seq) {
  if (m_has_inflight && m_inflight.seq == p_seq) {
    m_has_inflight = false;
    m_inflight = PendingFrame{};
  }
}

void PebbleSimView::_handle_pp_payload(const std::vector<uint8_t> &p_payload) {
  if (p_payload.empty()) {
    return;
  }
  switch (p_payload[0]) {
    case kPpOpcodeData:
      m_pp_rx.insert(m_pp_rx.end(), p_payload.begin() + 1, p_payload.end());
      _process_pp_stream();
      break;
    case kPpOpcodeOpen:
      if (!m_session_open) {
        m_session_open = true;
        m_pp_rx.clear();
        m_last_rx_seq[static_cast<uint8_t>(kConsoleChannelPp)] = -1;
        m_open_deadline = 0.0;
        emit_signal("input_connection_changed", true);
      }
      break;
    case kPpOpcodeClose:
      if (m_session_open) {
        m_session_open = false;
        emit_signal("input_connection_changed", false);
      }
      m_pp_rx.clear();
      m_frame_queue.clear();
      m_has_inflight = false;
      m_inflight = PendingFrame{};
      m_out.clear();
      m_out_offset = 0;
      m_last_rx_seq[static_cast<uint8_t>(kConsoleChannelPp)] = -1;
      m_open_deadline = m_elapsed + 10.0;
      m_next_open_time = m_elapsed + 0.2;
      break;
    default:
      break;
  }
}

void PebbleSimView::_process_pp_stream() {
  while (m_pp_rx.size() >= 4u) {
    const uint16_t length = static_cast<uint16_t>((m_pp_rx[0] << 8) | m_pp_rx[1]);
    const uint16_t endpoint = static_cast<uint16_t>((m_pp_rx[2] << 8) | m_pp_rx[3]);
    if (length > 2044u) {
      m_pp_rx.clear();
      return;
    }
    const size_t total = 4u + length;
    if (m_pp_rx.size() < total) {
      return;
    }
    const std::vector<uint8_t> payload(m_pp_rx.begin() + 4, m_pp_rx.begin() + total);
    m_pp_rx.erase(m_pp_rx.begin(), m_pp_rx.begin() + total);

    if (endpoint == kRemoteInputEndpoint && payload.size() >= 2u) {
      emit_signal("remote_input_ack", static_cast<int>(payload[0]), static_cast<int>(payload[1]));
    }
  }
}

void PebbleSimView::_handle_notification_event(const uint8_t *p_data, size_t p_len) {
  if (p_len < 2u + kNotificationEventUuidSize || p_data[0] != kNotificationEventAdded) {
    return;
  }

  const uint8_t *bytes = p_data + 2u;
  static const char kHex[] = "0123456789abcdef";
  char formatted[kUuidStringBufferLength];
  size_t pos = 0;
  formatted[pos++] = '{';
  for (size_t i = 0; i < kNotificationEventUuidSize; i++) {
    if (i >= 4u && i <= 10u && (i % 2u) == 0u) {
      formatted[pos++] = '-';
    }
    formatted[pos++] = kHex[bytes[i] >> 4];
    formatted[pos++] = kHex[bytes[i] & 0x0fu];
  }
  formatted[pos++] = '}';
  formatted[pos] = '\0';

  emit_signal("notification_received", String(formatted), static_cast<int>(p_data[1]));
}

void PebbleSimView::_append_out(const std::vector<uint8_t> &p_bytes) {
  m_out.insert(m_out.end(), p_bytes.begin(), p_bytes.end());
}

void PebbleSimView::_send_console_ack(uint8_t p_seq) {
  const std::vector<uint8_t> payload = {p_seq};
  _append_out(encode_console_frame(kConsoleChannelAck, 0u, payload));
}

void PebbleSimView::_send_open_frame() {
  const std::vector<uint8_t> payload = {kPpOpcodeOpen};
  _append_out(encode_console_frame(kConsoleChannelPp, 0u, payload));
}

bool PebbleSimView::_send_remote_input(const std::vector<uint8_t> &p_payload) {
  if (m_sock < 0 || !m_session_open) {
    return false;
  }

  std::vector<uint8_t> packet;
  packet.reserve(4u + p_payload.size());
  append_be16(packet, static_cast<uint16_t>(p_payload.size()));
  append_be16(packet, kRemoteInputEndpoint);
  packet.insert(packet.end(), p_payload.begin(), p_payload.end());

  for (size_t offset = 0; offset < packet.size(); offset += kPpMss) {
    size_t chunk = packet.size() - offset;
    if (chunk > kPpMss) {
      chunk = kPpMss;
    }
    PendingFrame frame;
    frame.payload.reserve(1u + chunk);
    frame.payload.push_back(kPpOpcodeData);
    frame.payload.insert(frame.payload.end(), packet.begin() + offset,
                         packet.begin() + offset + chunk);
    m_frame_queue.push_back(std::move(frame));
  }
  return true;
}

bool PebbleSimView::_open() {
  if (m_map != nullptr) {
    return true;
  }
  if (m_name.is_empty()) {
    return false;
  }

  CharString name = m_name.utf8();
  int fd = shm_open(name.get_data(), O_RDONLY, 0);
  if (fd < 0) {
    return false;
  }

  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < (off_t)PBL_SIM_SHM_FRAME_OFFSET) {
    close(fd);
    return false;
  }

  void *p = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (p == MAP_FAILED) {
    return false;
  }

  m_map = static_cast<const uint8_t *>(p);
  m_map_size = (size_t)st.st_size;
  return true;
}

void PebbleSimView::_close() {
  if (m_map != nullptr) {
    munmap(const_cast<uint8_t *>(m_map), m_map_size);
    m_map = nullptr;
  }
  m_map_size = 0;
}

bool PebbleSimView::_read_frame() {
  const auto *shm = reinterpret_cast<const pbl_sim_shm *>(m_map);

  uint32_t seq1 = __atomic_load_n(&shm->sequence, __ATOMIC_ACQUIRE);
  if (seq1 == 0 || (seq1 & 1u) != 0 || seq1 == m_last_sequence) {
    return false;
  }

  if (__atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != PBL_SIM_SHM_MAGIC ||
      shm->version != PBL_SIM_SHM_VERSION || shm->format != PBL_SIM_SHM_FORMAT_XRGB2222) {
    return false;
  }

  const uint32_t width = shm->width;
  const uint32_t height = shm->height;
  const uint32_t bytes = shm->frame_bytes;
  if (width == 0 || height == 0 || bytes != width * height ||
      (size_t)PBL_SIM_SHM_FRAME_OFFSET + bytes > m_map_size) {
    return false;
  }

  m_raw.resize(bytes);
  std::memcpy(m_raw.data(), m_map + PBL_SIM_SHM_FRAME_OFFSET, bytes);

  uint32_t mask_rows = shm->mask_rows;
  if (mask_rows > PBL_SIM_SHM_MAX_MASK) {
    mask_rows = PBL_SIM_SHM_MAX_MASK;
  }
  m_mask.resize(mask_rows);
  if (mask_rows > 0) {
    std::memcpy(m_mask.data(), shm->mask, mask_rows);
  }

  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  uint32_t seq2 = __atomic_load_n(&shm->sequence, __ATOMIC_ACQUIRE);
  if (seq1 != seq2) {
    // The writer overtook us; try again next frame.
    return false;
  }

  m_last_sequence = seq2;
  m_width = (int)width;
  m_height = (int)height;
  return true;
}

uint32_t PebbleSimView::_pixel(uint8_t p_value) const {
  if (m_sunlight) {
    return 0xff000000u | s_sunlight_lut[p_value & 0x3fu];
  }
  const uint32_t r = ((p_value >> 4) & 0x3u) * 0x55u;
  const uint32_t g = ((p_value >> 2) & 0x3u) * 0x55u;
  const uint32_t b = (p_value & 0x3u) * 0x55u;
  return 0xff000000u | (r << 16) | (g << 8) | b;
}

void PebbleSimView::_decode() {
  if (m_width <= 0 || m_height <= 0 || m_raw.size() != (size_t)m_width * (size_t)m_height) {
    return;
  }

  const int bytes = m_width * m_height * 4;
  if (m_pixels.size() != bytes) {
    m_pixels.resize(bytes);
  }
  uint8_t *dst = m_pixels.ptrw();

  for (int y = 0; y < m_height; y++) {
    const int qy = (y < m_height / 2) ? y : (m_height - 1 - y);
    for (int x = 0; x < m_width; x++) {
      const int qx = (x < m_width / 2) ? x : (m_width - 1 - x);
      const int index = y * m_width + x;

      uint32_t color;
      bool masked = !m_mask.empty() && qy < (int)m_mask.size() && qx < m_mask[qy];
      if (masked) {
        color = 0xff000000u;
      } else {
        color = _pixel(m_raw[index]);
      }

      dst[index * 4 + 0] = (color >> 16) & 0xffu;
      dst[index * 4 + 1] = (color >> 8) & 0xffu;
      dst[index * 4 + 2] = color & 0xffu;
      dst[index * 4 + 3] = (masked && m_hide_round_corners) ? 0u : 0xffu;
    }
  }

  if (!m_image.is_valid()) {
    m_image.instantiate();
  }
  m_image->set_data(m_width, m_height, false, Image::FORMAT_RGBA8, m_pixels);

  if (!m_texture.is_valid() || m_texture->get_width() != m_width ||
      m_texture->get_height() != m_height) {
    m_texture = ImageTexture::create_from_image(m_image);
    set_texture(m_texture);
  } else {
    m_texture->update(m_image);
  }
}

void PebbleSimView::_process(double delta) {
  reap_simulator();
  _update_input(delta);

  if (!_open()) {
    return;
  }

  if (_read_frame()) {
    _decode();
    m_since_frame = 0.0;
    return;
  }

  // The simulator may have restarted, recreating the object: remap now and
  // then so a new run is picked up without restarting the scene.
  m_since_frame += delta;
  if (m_since_frame > 2.0) {
    _close();
    m_since_frame = 0.0;
  }
}
