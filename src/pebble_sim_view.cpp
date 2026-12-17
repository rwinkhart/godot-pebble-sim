#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "pebble_sim_view.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/error_macros.hpp>
#include <godot_cpp/core/property_info.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <fcntl.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "sim_shm.h"

using namespace godot;

extern char **environ;

namespace {

pid_t s_sim_pid = -1;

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
                      const String &p_bt_mac, bool p_bluetooth_hci) {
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

  const String addon_dir = settings->globalize_path("res://addons/pebble-sim");
  const String wrapper_path = addon_dir.path_join("bin/pebble_sim_launch_wrapper");

  String pebbleos_path = p_pebbleos_path;
  if (pebbleos_path.is_empty()) {
    pebbleos_path = addon_dir.path_join("pebbleos");
  } else {
    pebbleos_path = settings->globalize_path(pebbleos_path);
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
  char *argv[] = {
      const_cast<char *>(wrapper.get_data()),
      const_cast<char *>(pebbleos.get_data()),
      const_cast<char *>("-F"),
      const_cast<char *>(shm.get_data()),
      const_cast<char *>("-a"),
      const_cast<char *>(bt_mac.get_data()),
      nullptr,
      nullptr,
      nullptr,
      nullptr,
  };
  if (p_bluetooth_hci) {
    argv[6] = const_cast<char *>("-b");
    argv[7] = const_cast<char *>("9000");
  }

  posix_spawn_file_actions_t actions;
  int err = posix_spawn_file_actions_init(&actions);
  if (err != 0) {
    ERR_PRINT("PebbleSim: failed to initialize spawn actions");
    return;
  }
  posix_spawn_file_actions_addchdir_np(&actions, workdir.get_data());

  pid_t pid = -1;
  err = posix_spawn(&pid, wrapper.get_data(), &actions, nullptr, argv, environ);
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

PebbleSimView::PebbleSimView() = default;

PebbleSimView::~PebbleSimView() {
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

  ClassDB::bind_method(D_METHOD("set_bluetooth_hci", "enabled"), &PebbleSimView::set_bluetooth_hci);
  ClassDB::bind_method(D_METHOD("get_bluetooth_hci"), &PebbleSimView::get_bluetooth_hci);
  ADD_PROPERTY(PropertyInfo(Variant::BOOL, "bluetooth_hci"), "set_bluetooth_hci", "get_bluetooth_hci");
}

void PebbleSimView::_ready() {
  set_process(true);
  // Watch pixels are not meant to be smoothed.
  set_texture_filter(TEXTURE_FILTER_NEAREST);
  launch_simulator(m_name, m_pebbleos_path, m_pebbleos_bt_mac, m_bluetooth_hci);
}

void PebbleSimView::_exit_tree() {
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

void PebbleSimView::set_bluetooth_hci(bool p_enabled) {
  m_bluetooth_hci = p_enabled;
}

bool PebbleSimView::get_bluetooth_hci() const {
  return m_bluetooth_hci;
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
      if (!m_mask.empty() && qy < (int)m_mask.size() && qx < m_mask[qy]) {
        color = 0xff000000u;
      } else {
        color = _pixel(m_raw[index]);
      }

      dst[index * 4 + 0] = (color >> 16) & 0xffu;
      dst[index * 4 + 1] = (color >> 8) & 0xffu;
      dst[index * 4 + 2] = color & 0xffu;
      dst[index * 4 + 3] = 0xffu;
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
