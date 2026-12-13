#include "anker_solix.h"
#include "status_report.h"

#include "esphome/core/application.h"
#include "esphome/core/log.h"
#include "esphome/core/time.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <esp_app_desc.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_wifi.h>

namespace esphome::anker_solix {

static const char *const TAG = "anker_solix";

static const size_t HEX_BYTES_PER_LINE = 32;

// --- Values the interface description does not pin down -------------------
// The 0x03 connectivity reply carries one-byte BLE and Wi-Fi "state" fields
// whose encodings are not documented. These are GUESSES and only affect what
// the MCU believes about the module (most likely its display icons).
static const uint8_t BLE_STATE_GUESS_OFF = 0;
static const uint8_t WIFI_STATE_GUESS_DISCONNECTED = 0;
static const uint8_t WIFI_STATE_GUESS_CONNECTED = 1;
// OTA policy bits the factory firmware recognises in opcode 0x39.
static const uint32_t OTA_FLAGS_RECOGNISED = 0x17;
// Unchanged sensor values are republished at least this often.
static const uint32_t FULL_PUBLISH_INTERVAL_MS = 60000;

// Reads one TLV header at `data`. Module (function 0x10) TLVs always have a
// one-byte length. Application TLVs normally do too, but a long value (seen in
// the 0x0F/0x401 report) carries a two-byte little-endian length. Nothing in
// the frame marks which form is used, so this applies the same test as the
// anker-solix-api project: the two-byte reading is taken when the byte after
// it is a string (0x00) or binary (0x04) type marker, the value fits, and it
// is followed by a higher tag or the end of the payload.
static bool read_tlv_header(const uint8_t *data, size_t remaining, bool app, size_t *header_len, size_t *value_len) {
  if (remaining < 2)
    return false;
  if (app && remaining >= 4 && (data[3] == 0x00 || data[3] == 0x04)) {
    const size_t wide = (size_t) data[1] | ((size_t) data[2] << 8);
    if (wide > 3 && 3 + wide <= remaining && (3 + wide == remaining || data[3 + wide] > data[0])) {
      *header_len = 3;
      *value_len = wide;
      return true;
    }
  }
  if ((size_t) 2 + data[1] > remaining)
    return false;
  *header_len = 2;
  *value_len = data[1];
  return true;
}

void AnkerSolixComponent::setup() {
  // Wake strobe to the MCU, factory start level low. It is inverted before
  // every transmission; its resting level carries no meaning.
  this->wake_pin_->setup();
  this->wake_pin_->digital_write(false);
  this->wake_state_ = false;

  // Liveness heartbeat, factory start level low.
  this->heartbeat_pin_->setup();
  this->heartbeat_pin_->digital_write(false);
  this->heartbeat_state_ = false;

  // "MCU awake" input; the pull-down comes from the pin's YAML mode.
  this->awake_pin_->setup();
  this->awake_state_ = this->awake_pin_->digital_read();
  this->awake_changed_ms_ = millis();
#ifdef USE_BINARY_SENSOR
  if (this->mcu_awake_binary_sensor_ != nullptr)
    this->mcu_awake_binary_sensor_->publish_state(this->awake_state_);
#endif

  // The heartbeat is driven from the main loop on purpose: if the loop stalls,
  // the square wave stops, which is the factory meaning of "module unhealthy".
  this->set_interval("heartbeat", this->heartbeat_interval_ms_, [this]() {
    this->heartbeat_state_ = !this->heartbeat_state_;
    this->heartbeat_pin_->digital_write(this->heartbeat_state_);
    ESP_LOGV(TAG, "Heartbeat -> %s", this->heartbeat_state_ ? "high" : "low");
  });

  ESP_LOGI(TAG, "t=%" PRIu32 " ms: MCU awake line is %s at start-up", millis(), this->awake_state_ ? "HIGH" : "LOW");

  if (this->listen_only_)
    return;

  // Announce the module the way the factory firmware does: status 0 shortly
  // after the UART opens, then status 2 once start-up has settled. Sending
  // these also wakes the MCU if it was asleep.
  this->set_timeout("status_booting", this->announce_delay_ms_, [this]() {
    this->send_request(FUNC_MODULE, OP_MODULE_STATUS, Payload().u8(0xA1, MODULE_STATUS_BOOTING).data, true);
  });
  this->set_timeout("status_ready", this->announce_delay_ms_ + 2000, [this]() {
    this->send_request(FUNC_MODULE, OP_MODULE_STATUS, Payload().u8(0xA1, MODULE_STATUS_READY).data, true);
  });

  // Polling starts once the boot exchange has had time to finish.
  this->set_timeout("poll_start", this->announce_delay_ms_ + 3000, [this]() {
    this->poll_started_ = true;
    this->last_poll_ms_ = millis() - this->poll_interval_s_ * 1000;  // first poll at once
  });
}

void AnkerSolixComponent::loop() {
  this->poll_awake_pin_();

  uint8_t byte;
  while (this->available() > 0) {
    if (!this->read_byte(&byte))
      break;
    const uint32_t now = millis();
    // Receiver rule: bytes of one frame arrive no more than 200 ms apart.
    if (this->rx_len_ > 0 && now - this->rx_last_byte_ms_ > FRAME_BYTE_TIMEOUT_MS) {
      ESP_LOGW(TAG, "t=%" PRIu32 " ms: partial frame abandoned after a %" PRIu32 " ms gap (%u of %u bytes):", now,
               now - this->rx_last_byte_ms_, (unsigned) this->rx_len_, (unsigned) this->rx_expected_);
      this->log_hex_("  partial", this->rx_, this->rx_len_);
      this->frames_bad_++;
      this->rx_len_ = 0;
      this->rx_expected_ = 0;
    }
    this->rx_last_byte_ms_ = now;
    this->handle_byte_(byte);
  }

  const uint32_t now = millis();
  if (this->rx_len_ > 0 && now - this->rx_last_byte_ms_ > FRAME_BYTE_TIMEOUT_MS) {
    ESP_LOGW(TAG, "t=%" PRIu32 " ms: partial frame timed out (%u of %u bytes):", now, (unsigned) this->rx_len_,
             (unsigned) this->rx_expected_);
    this->log_hex_("  partial", this->rx_, this->rx_len_);
    this->frames_bad_++;
    this->rx_len_ = 0;
    this->rx_expected_ = 0;
  }
  if (this->stray_len_ > 0 && now - this->stray_last_ms_ > FRAME_BYTE_TIMEOUT_MS)
    this->flush_stray_();

  this->poll_();
  this->process_tx_queue_();
}

void AnkerSolixComponent::poll_awake_pin_() {
  const bool state = this->awake_pin_->digital_read();
  if (state == this->awake_state_)
    return;
  const uint32_t now = millis();
  ESP_LOGI(TAG, "t=%" PRIu32 " ms: MCU awake line -> %s (was %s for %" PRIu32 " ms)", now, state ? "HIGH" : "LOW",
           this->awake_state_ ? "HIGH" : "LOW", now - this->awake_changed_ms_);
  this->awake_state_ = state;
  this->awake_changed_ms_ = now;
#ifdef USE_BINARY_SENSOR
  if (this->mcu_awake_binary_sensor_ != nullptr)
    this->mcu_awake_binary_sensor_->publish_state(state);
#endif
}

// ---------------------------------------------------------------------------
// Receive: framing
// ---------------------------------------------------------------------------

void AnkerSolixComponent::handle_byte_(uint8_t byte) {
  if (this->rx_len_ == 0) {
    if (byte == FRAME_START_1) {
      this->rx_[this->rx_len_++] = byte;
    } else {
      this->add_stray_(byte);
    }
    return;
  }

  if (this->rx_len_ == 1) {
    if (byte == FRAME_START_2) {
      this->rx_[this->rx_len_++] = byte;
      return;
    }
    // The 0xFF was not a frame start after all.
    this->add_stray_(FRAME_START_1);
    this->rx_len_ = 0;
    this->handle_byte_(byte);
    return;
  }

  this->rx_[this->rx_len_++] = byte;

  if (this->rx_len_ == 4) {
    this->rx_expected_ = (size_t) this->rx_[2] | ((size_t) this->rx_[3] << 8);
    if (this->rx_expected_ < FRAME_MIN_LEN || this->rx_expected_ >= FRAME_MAX_LEN) {
      ESP_LOGW(TAG, "t=%" PRIu32 " ms: frame start with implausible length %u; treating as stray bytes", millis(),
               (unsigned) this->rx_expected_);
      for (size_t i = 0; i < 4; i++)
        this->add_stray_(this->rx_[i]);
      this->frames_bad_++;
      this->rx_len_ = 0;
      this->rx_expected_ = 0;
    }
    return;
  }

  if (this->rx_len_ > 4 && this->rx_len_ == this->rx_expected_) {
    this->flush_stray_();
    this->handle_frame_();
    this->rx_len_ = 0;
    this->rx_expected_ = 0;
  }
}

void AnkerSolixComponent::handle_frame_() {
  const uint8_t *f = this->rx_;
  const size_t len = this->rx_len_;

  uint8_t checksum = 0;
  for (size_t i = 0; i + 1 < len; i++)
    checksum ^= f[i];
  const bool checksum_ok = checksum == f[len - 1];
  const bool fixed_ok = f[4] == FRAME_FIXED_BYTE;

  const uint8_t flags = f[7] & 0xF0;
  const uint16_t opcode = ((uint16_t) (f[7] & 0x0F) << 8) | f[8];
  const bool reply = opcode >= OPCODE_REPLY;
  const size_t payload_len = len - FRAME_HEADER_LEN - 1;

  char frag[24] = "";
  if ((flags & FLAG_FRAGMENT) != 0 && payload_len >= 1)
    snprintf(frag, sizeof(frag), " fragment %u/%u", f[9] >> 4, f[9] & 0x0F);

  const bool good = checksum_ok && fixed_ok;
  if (good) {
    this->frames_ok_++;
  } else {
    this->frames_bad_++;
  }

  ESP_LOGI(TAG,
           "t=%" PRIu32 " ms: RX #%" PRIu32 ": func=0x%02X opcode=0x%03X (%s) origin=0x%02X flags=0x%02X%s%s "
           "len=%u payload=%u checksum=%s%s",
           millis(), this->frames_ok_ + this->frames_bad_, f[6], opcode, reply ? "reply" : "request", f[5], flags, frag,
           (flags & FLAG_ENCRYPTED) != 0 ? " encrypted" : "", (unsigned) len, (unsigned) payload_len,
           checksum_ok ? "ok" : "BAD", fixed_ok ? "" : " byte4!=0x03");
  if (!checksum_ok)
    ESP_LOGW(TAG, "  checksum: computed 0x%02X, frame carries 0x%02X", checksum, f[len - 1]);
  // Answer first; the MCU retries after about 300 ms. A bad frame is dropped, as the
  // factory receiver does, but still logged.
  const bool handled = good && this->dispatch_frame_(f, len);
  const bool parsed = good && this->check_payload_(f, len);
  // The raw bytes are dumped only when something was not understood: a bad
  // checksum or fixed byte, a fragment or encrypted payload, a payload that is
  // not clean TLV, or a valid message that nothing here handles.
  if (good && !handled)
    ESP_LOGW(TAG, "  not handled: func=0x%02X opcode=0x%03X", f[6], opcode);
  if (!handled || !parsed || this->dump_frames_ > 0)
    this->log_hex_("  rx", f, len);
  if (this->dump_frames_ > 0)
    this->dump_frames_--;
}

// ---------------------------------------------------------------------------
// Protocol
// ---------------------------------------------------------------------------

bool AnkerSolixComponent::dispatch_frame_(const uint8_t *frame, size_t len) {
  const uint8_t origin = frame[5];
  const uint8_t function = frame[6];
  const uint8_t flags = frame[7] & 0xF0;
  const uint16_t opcode = ((uint16_t) (frame[7] & 0x0F) << 8) | frame[8];
  const uint8_t *payload = frame + FRAME_HEADER_LEN;
  const size_t payload_len = len - FRAME_HEADER_LEN - 1;

  // Fragments and encrypted payloads are not interpreted yet.
  if ((flags & (FLAG_FRAGMENT | FLAG_ENCRYPTED)) != 0)
    return false;

  if (opcode >= OPCODE_REPLY) {
    bool handled = this->handle_reply_(function, opcode, payload, payload_len);
    // The status report is a reply: one status byte, then the telemetry TLVs.
    if (function == FUNC_APP && opcode == OP_APP_STATUS && payload_len >= 1 && payload[0] == 0) {
      this->parse_telemetry_(payload + 1, payload_len - 1);
      handled = true;
    }
    return handled;
  }
  if (function == FUNC_MODULE)
    return this->handle_module_request_(origin, opcode, payload, payload_len);
  if (function == FUNC_APP && opcode == OP_APP_TELEMETRY) {
    // Also sent unprompted, for example when the MCU wakes up.
    this->parse_telemetry_(payload, payload_len);
    return true;
  }
  if (function == FUNC_APP && opcode == OP_APP_REPORT)
    return this->parse_report_(payload, payload_len);
  // Other application traffic (0x0F / 0x11) is not interpreted.
  return false;
}

bool AnkerSolixComponent::check_payload_(const uint8_t *frame, size_t len) {
  const uint8_t flags = frame[7] & 0xF0;
  const uint16_t opcode = ((uint16_t) (frame[7] & 0x0F) << 8) | frame[8];
  const uint8_t *payload = frame + FRAME_HEADER_LEN;
  const size_t payload_len = len - FRAME_HEADER_LEN - 1;
  if ((flags & (FLAG_FRAGMENT | FLAG_ENCRYPTED)) != 0)
    return false;
  const bool app = frame[6] != FUNC_MODULE;
  if (opcode >= OPCODE_REPLY) {
    // Replies start with a status byte, then TLVs.
    if (payload_len < 1)
      return false;
    if (payload[0] != 0)
      ESP_LOGW(TAG, "  reply status=0x%02X", payload[0]);
    return this->check_tlvs_(payload + 1, payload_len - 1, app);
  }
  return this->check_tlvs_(payload, payload_len, app);
}

bool AnkerSolixComponent::handle_module_request_(uint8_t origin, uint16_t opcode, const uint8_t *payload,
                                                 size_t len) {
  if (this->listen_only_)
    return false;

  const uint8_t *value;
  size_t value_len;

  switch (opcode) {
    case OP_IDENTITY_PUSH:
      // Device identity and BLE/auth configuration. Nothing is adopted from it
      // yet; acknowledge so the MCU carries on with its boot exchange.
      ESP_LOGI(TAG, "  identity push -> OK");
      this->send_reply_(origin, FUNC_MODULE, opcode, Payload().status(0).data);
      break;

    case OP_OTA_FLAGS: {
      // Factory behaviour: reply with the recognised subset of the bit mask.
      // No update behaviour is implemented behind these flags.
      uint32_t mask = 0;
      if (this->find_tlv_(payload, len, 0xA1, &value, &value_len)) {
        for (size_t i = 0; i < value_len && i < 4; i++)
          mask |= (uint32_t) value[i] << (8 * i);
      }
      const uint32_t accepted = mask & OTA_FLAGS_RECOGNISED;
      ESP_LOGI(TAG, "  OTA flags 0x%08" PRIX32 " -> accepted 0x%08" PRIX32, mask, accepted);
      this->send_reply_(origin, FUNC_MODULE, opcode, Payload().status(0).u32(0xA1, accepted).data);
      break;
    }

    case OP_GET_VERSIONS: {
      const std::string mac = this->mac_text_(true);
      ESP_LOGI(TAG, "  versions -> '%s', '%s', '%s'", this->module_version_.c_str(), this->hardware_version_.c_str(),
               mac.c_str());
      this->send_reply_(origin, FUNC_MODULE, opcode,
                        Payload()
                            .status(0)
                            .text(0xA1, this->module_version_)
                            .text(0xA2, this->hardware_version_)
                            .text(0xA3, mac)
                            .data);
      break;
    }

    case OP_GET_MAC: {
      // A1: 0 = Bluetooth address, non-zero = Wi-Fi address. The Wi-Fi variant
      // may add a country code (A2); none is configured here, so it is omitted.
      bool wifi = false;
      if (this->find_tlv_(payload, len, 0xA1, &value, &value_len) && value_len >= 1)
        wifi = value[0] != 0;
      const std::string mac = this->mac_text_(wifi);
      ESP_LOGI(TAG, "  %s MAC -> '%s'", wifi ? "Wi-Fi" : "Bluetooth", mac.c_str());
      this->send_reply_(origin, FUNC_MODULE, opcode, Payload().status(0).text(0xA1, mac).data);
      break;
    }

    case OP_GET_CONNECTIVITY:
      this->reply_connectivity_(origin);
      break;

    default:
      // Factory behaviour for an opcode the module does not know: no reply.
      return false;
  }
  return true;
}

void AnkerSolixComponent::reply_connectivity_(uint8_t origin) {
  bool connected = false;
  int8_t rssi = 0;
  std::string ssid;
  std::string ip;

  wifi_ap_record_t ap;
  if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
    connected = true;
    rssi = ap.rssi;
    ssid.assign((const char *) ap.ssid, strnlen((const char *) ap.ssid, sizeof(ap.ssid)));
  }
  esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  esp_netif_ip_info_t info;
  if (connected && netif != nullptr && esp_netif_get_ip_info(netif, &info) == ESP_OK && info.ip.addr != 0) {
    char buf[16];
    esp_ip4addr_ntoa(&info.ip, buf, sizeof(buf));
    ip = buf;
  }

  Payload reply;
  reply.status(0)
      .u8(0xA1, BLE_STATE_GUESS_OFF)
      .u8(0xA2, connected ? WIFI_STATE_GUESS_CONNECTED : WIFI_STATE_GUESS_DISCONNECTED)
      .u8(0xA3, (uint8_t) rssi)
      .text(0xA4, ip)
      .u8(0xA5, 0)  // meaning not determined
      .u8(0xA6, connected ? 1 : 0);
  if (!ssid.empty())
    reply.text(0xA8, ssid);

  ESP_LOGI(TAG, "  connectivity -> Wi-Fi %s, RSSI %d, IP '%s', SSID '%s'", connected ? "connected" : "down", rssi,
           ip.c_str(), ssid.c_str());
  this->send_reply_(origin, FUNC_MODULE, OP_GET_CONNECTIVITY, reply.data);
}

bool AnkerSolixComponent::handle_reply_(uint8_t function, uint16_t opcode, const uint8_t *payload, size_t len) {
  if (this->tx_queue_.empty())
    return false;
  PendingTx &pending = this->tx_queue_.front();
  if (!pending.confirm || pending.attempts == 0 || pending.function != function ||
      (uint16_t) (pending.opcode + OPCODE_REPLY) != opcode) {
    return false;
  }
  ESP_LOGI(TAG, "  confirms our func=0x%02X opcode=0x%03X (attempt %u, %" PRIu32 " ms after sending)", function,
           pending.opcode, pending.attempts, millis() - this->last_tx_ms_);
  this->tx_queue_.pop_front();
  return true;
}

bool AnkerSolixComponent::find_tlv_(const uint8_t *payload, size_t len, uint8_t tag, const uint8_t **value,
                                    size_t *value_len) {
  size_t pos = 0;
  while (pos + 2 <= len) {
    const uint8_t item_tag = payload[pos];
    const size_t item_len = payload[pos + 1];
    if (pos + 2 + item_len > len)
      return false;
    if (item_tag == tag) {
      *value = payload + pos + 2;
      *value_len = item_len;
      return true;
    }
    pos += 2 + item_len;
  }
  return false;
}

std::string AnkerSolixComponent::mac_text_(bool wifi) {
  // 12 characters, no separators. Upper case is an assumption.
  uint8_t mac[6] = {0};
  esp_read_mac(mac, wifi ? ESP_MAC_WIFI_STA : ESP_MAC_BT);
  char buf[13];
  snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return buf;
}

// ---------------------------------------------------------------------------
// Telemetry (function 0x0F, opcodes 0x421 and 0x900)
//
// Field layout taken from the A1763 map in the anker-solix-api project. Each
// TLV value is one type byte followed by a packed record; the offsets below
// are into that record. Multi-byte integers are little-endian.
// ---------------------------------------------------------------------------

namespace {

struct Record {
  const uint8_t *data;
  size_t len;
  bool u8(size_t offset, uint8_t *out) const {
    if (offset + 1 > len)
      return false;
    *out = data[offset];
    return true;
  }
  bool s16(size_t offset, int16_t *out) const {
    if (offset + 2 > len)
      return false;
    *out = (int16_t) ((uint16_t) data[offset] | ((uint16_t) data[offset + 1] << 8));
    return true;
  }
  // Four bytes stored least significant first, shown as "v<3>.<2>.<1>.<0>".
  bool version(size_t offset, std::string *out) const {
    if (offset + 4 > len)
      return false;
    char buf[20];
    snprintf(buf, sizeof(buf), "v%u.%u.%u.%u", data[offset + 3], data[offset + 2], data[offset + 1], data[offset]);
    *out = buf;
    return true;
  }
};

const char *working_status_text(uint8_t value) {
  switch (value) {
    case 0:
      return "Idle";
    case 1:
      return "Discharging";
    case 2:
      return "Charging";
    case 3:
      return "Sleep";
    case 4:
      return "Shutdown";
    case 5:
      return "Updating";
    default:
      return nullptr;
  }
}

const char *battery_status_text(uint8_t value) {
  switch (value) {
    case 0:
      return "Standby";
    case 1:
      return "Discharging";
    case 2:
      return "Charging";
    default:
      return nullptr;
  }
}

std::string status_or_number(const char *text, uint8_t value) {
  if (text != nullptr)
    return text;
  char buf[16];
  snprintf(buf, sizeof(buf), "Unknown (%u)", value);
  return buf;
}

}  // namespace

void AnkerSolixComponent::publish_number_(void *sensor, float value) {
#ifdef USE_SENSOR
  auto *s = static_cast<sensor::Sensor *>(sensor);
  if (s == nullptr)
    return;
  if (this->force_publish_ || !s->has_state() || s->get_raw_state() != value)
    s->publish_state(value);
#endif
}

void AnkerSolixComponent::publish_text_(void *sensor, const std::string &value) {
#ifdef USE_TEXT_SENSOR
  auto *s = static_cast<text_sensor::TextSensor *>(sensor);
  if (s == nullptr)
    return;
  if (this->force_publish_ || !s->has_state() || s->get_raw_state() != value)
    s->publish_state(value);
#endif
}

void AnkerSolixComponent::notify_settings_(uint8_t tag, const uint8_t *data, size_t len) {
  for (SettingEntity *entity : this->settings_) {
    if (entity->get_state_tag() != tag)
      continue;
    const size_t offset = entity->get_state_offset();
    const size_t width = entity->get_state_width();
    if (offset + width > len)
      continue;
    int32_t raw;
    if (width == 1) {
      raw = data[offset];
    } else if (width == 2) {
      raw = (int16_t) ((uint16_t) data[offset] | ((uint16_t) data[offset + 1] << 8));
    } else {
      raw = (int32_t) ((uint32_t) data[offset] | ((uint32_t) data[offset + 1] << 8) |
                       ((uint32_t) data[offset + 2] << 16) | ((uint32_t) data[offset + 3] << 24));
    }
    entity->handle_reported(raw);
  }
}

void AnkerSolixComponent::parse_telemetry_(const uint8_t *payload, size_t len) {
  this->telemetry_frames_++;
  const uint32_t now = millis();
  if (now - this->last_full_publish_ms_ >= FULL_PUBLISH_INTERVAL_MS) {
    this->force_publish_ = true;
    this->last_full_publish_ms_ = now;
  }

  size_t pos = 0;
  while (pos < len) {
    const uint8_t tag = payload[pos];
    size_t header_len;
    size_t item_len;
    if (!read_tlv_header(payload + pos, len - pos, true, &header_len, &item_len)) {
      ESP_LOGW(TAG, "  telemetry TLV %02X overruns the frame; rest ignored", tag);
      break;
    }
    pos += header_len + item_len;
    if (item_len < 1)
      continue;
    // Skip the leading type byte.
    const Record r{payload + pos - item_len + 1, item_len - 1};

    uint8_t b = 0;
    int16_t w = 0;
    std::string text;

    this->notify_settings_(tag, r.data, r.len);

    switch (tag) {
      case 0xA2:  // identity: [0]=?, [1]=serial length, [2..]=serial, ...
#ifdef USE_TEXT_SENSOR
        if (r.len >= 2 && (size_t) 2 + r.data[1] <= r.len)
          this->publish_text_(this->serial_number_text_sensor_, std::string((const char *) r.data + 2, r.data[1]));
#endif
        break;

      case 0xA3:  // device state
#ifdef USE_TEXT_SENSOR
        if (r.u8(0, &b))
          this->publish_text_(this->working_status_text_sensor_, status_or_number(working_status_text(b), b));
#endif
#ifdef USE_SENSOR
        if (r.u8(1, &b))
          this->publish_number_(this->error_code_sensor_, b);
#endif
        break;

      case 0xA4:  // settings
        if (r.u8(23, &b))
          this->max_soc_ = b;
        if (r.u8(24, &b))
          this->min_soc_ = b;
#ifdef USE_SENSOR
        if (r.s16(4, &w))
          this->publish_number_(this->ac_input_limit_sensor_, w);
        if (r.u8(23, &b))
          this->publish_number_(this->max_soc_sensor_, b);
        if (r.u8(24, &b))
          this->publish_number_(this->min_soc_sensor_, b);
#endif
        break;

      case 0xA5:  // battery
#ifdef USE_SENSOR
        if (r.u8(0, &b))
          this->publish_number_(this->temperature_sensor_, (int8_t) b);
        if (r.u8(2, &b))
          this->publish_number_(this->battery_soc_sensor_, b);
        if (r.u8(3, &b))
          this->publish_number_(this->battery_soh_sensor_, b);
#endif
#ifdef USE_TEXT_SENSOR
        if (r.u8(1, &b))
          this->publish_text_(this->battery_status_text_sensor_, status_or_number(battery_status_text(b), b));
#endif
        break;

      case 0xA6:  // power totals
#ifdef USE_SENSOR
        if (r.s16(0, &w))
          this->publish_number_(this->output_power_sensor_, w);
        if (r.s16(2, &w))
          this->publish_number_(this->ac_input_power_sensor_, w);
        if (r.s16(4, &w))
          this->publish_number_(this->dc_input_power_sensor_, w);
        if (r.s16(6, &w))  // unsigned, tenths of an hour
          this->publish_number_(this->remaining_time_sensor_, (uint16_t) w * 0.1f);
#endif
        break;

      case 0xA7:  // AC
#ifdef USE_BINARY_SENSOR
        if (r.u8(0, &b) && this->ac_output_binary_sensor_ != nullptr)
          this->ac_output_binary_sensor_->publish_state(b != 0);
        if (r.u8(3, &b) && this->ac_input_connected_binary_sensor_ != nullptr)
          this->ac_input_connected_binary_sensor_->publish_state(b != 0);
#endif
#ifdef USE_SENSOR
        if (r.s16(1, &w))
          this->publish_number_(this->ac_output_power_sensor_, w);
#endif
        break;

#ifdef USE_SENSOR
      case 0xAA:
        if (r.s16(1, &w))
          this->publish_number_(this->usbc_1_power_sensor_, w);
        break;
      case 0xAB:
        if (r.s16(1, &w))
          this->publish_number_(this->usbc_2_power_sensor_, w);
        break;
      case 0xAC:
        if (r.s16(1, &w))
          this->publish_number_(this->usbc_3_power_sensor_, w);
        break;
      case 0xAE:
        if (r.s16(1, &w))
          this->publish_number_(this->usba_1_power_sensor_, w);
        break;
#endif

      case 0xB2:  // 12 V DC output
#ifdef USE_BINARY_SENSOR
        if (r.u8(0, &b) && this->dc_output_binary_sensor_ != nullptr)
          this->dc_output_binary_sensor_->publish_state(b != 0);
#endif
#ifdef USE_SENSOR
        if (r.s16(1, &w))
          this->publish_number_(this->dc_output_power_sensor_, w);
#endif
        break;

      case TAG_STATUS_TOU: {
        // [0] active tariff, [1] usage mode, [2] backup reserve, [3] [4] charge
        // limits, [5] slot count, then 3 bytes per slot, then the backup state.
        if (r.len < 6)
          break;
        this->usage_mode_ = r.data[1];
        const size_t count = r.data[5];
        const size_t tail = 6 + 3 * count;
        if (count > TOU_MAX_SLOTS || tail > r.len)
          break;
        if (this->tou_listener_ != nullptr)
          this->tou_listener_->on_tou_schedule(r.data + 6, count);
        if (r.len - tail >= 11) {
          const uint8_t *t = r.data + tail;
          this->backup_switch_ = t[1];
          this->backup_start_ = (uint32_t) t[3] | ((uint32_t) t[4] << 8) | ((uint32_t) t[5] << 16) | ((uint32_t) t[6] << 24);
          this->backup_end_ = (uint32_t) t[7] | ((uint32_t) t[8] << 8) | ((uint32_t) t[9] << 16) | ((uint32_t) t[10] << 24);
          this->backup_known_ = true;
        }
        this->notify_settings_(TAG_STATUS_BACKUP, r.data + tail, r.len - tail);
        break;
      }

      case TAG_STATUS_DISPLAY:  // theme, clock and night settings
        if (r.len >= 23) {
          int16_t value;
          if (r.s16(11, &value))
            this->clock_start_ = value;
          if (r.s16(13, &value))
            this->clock_end_ = value;
          this->clock_weekdays_ = r.data[15];
          this->night_switch_ = r.data[16];
          if (r.s16(19, &value))
            this->night_start_ = value;
          if (r.s16(21, &value))
            this->night_end_ = value;
          this->clock_known_ = true;
        }
        break;

      case 0xF9:  // firmware versions
#ifdef USE_TEXT_SENSOR
        if (r.version(0, &text))
          this->publish_text_(this->mcu_version_text_sensor_, text);
        if (r.version(16, &text))
          this->publish_text_(this->bms_version_text_sensor_, text);
#endif
        break;

      default:
        break;
    }
  }
  this->force_publish_ = false;
}

// ---------------------------------------------------------------------------
// Status report (function 0x0F, opcode 0x401)
//
// TLV A2 holds a type byte and a Protocol Buffers message; status_report.cpp
// decodes it. Only readings the other telemetry does not provide are published.
// ---------------------------------------------------------------------------

bool AnkerSolixComponent::parse_report_(const uint8_t *payload, size_t len) {
  const uint8_t *message = nullptr;
  size_t message_len = 0;
  size_t pos = 0;
  while (pos < len) {
    size_t header_len;
    size_t item_len;
    if (!read_tlv_header(payload + pos, len - pos, true, &header_len, &item_len))
      return false;
    if (payload[pos] == 0xA2 && item_len >= 1 && payload[pos + header_len] == APP_TYPE_RECORD) {
      message = payload + pos + header_len + 1;
      message_len = item_len - 1;
      break;
    }
    pos += header_len + item_len;
  }
  // Integers with no established meaning are logged one per line, for study.
  auto log_unknown = [](void *, const char *path, int64_t value) {
    ESP_LOGD(TAG, "Unknown 0x401 field %s = %lld", path, (long long) value);
    App.feed_wdt();
  };
  StatusReport report;
  if (message == nullptr || !decode_status_report(message, message_len, &report, log_unknown, nullptr)) {
    ESP_LOGW(TAG, "  status report could not be decoded");
    return false;
  }
  this->report_frames_++;

#ifdef USE_SENSOR
  if (report.has_words) {
    // Temperatures are in tenths of a kelvin.
    this->publish_number_(this->temperature_2_sensor_, report.words[REPORT_WORD_TEMPERATURE_2] * 0.1f - 273.15f);
    this->publish_number_(this->cell_voltage_max_sensor_, report.words[REPORT_WORD_CELL_MAX] * 0.001f);
    this->publish_number_(this->cell_voltage_min_sensor_, report.words[REPORT_WORD_CELL_MIN] * 0.001f);
    // Derived: spread between the highest and lowest cell, in millivolts.
    this->publish_number_(this->cell_voltage_delta_sensor_,
                          (int32_t) report.words[REPORT_WORD_CELL_MAX] - (int32_t) report.words[REPORT_WORD_CELL_MIN]);
    // Reported as tenths of an amp plus 30000, larger meaning discharge.
    // Published with charging positive.
    this->publish_number_(this->battery_current_sensor_, (30000 - (int32_t) report.words[REPORT_WORD_CURRENT]) * 0.1f);
  }
  if (report.remaining_energy_wh != StatusReport::ABSENT)
    this->publish_number_(this->remaining_energy_sensor_, report.remaining_energy_wh);
  if (report.pack_voltage_a_tenth_v != StatusReport::ABSENT)
    this->publish_number_(this->battery_voltage_sensor_, report.pack_voltage_a_tenth_v * 0.1f);
  // Derived: pack voltage times battery current, positive while charging.
  // Rounded to a watt; the inputs are only good to 0.1 V and 0.1 A.
  if (report.has_words && report.pack_voltage_a_tenth_v != StatusReport::ABSENT) {
    const float volts = report.pack_voltage_a_tenth_v * 0.1f;
    const float amps = (30000 - (int32_t) report.words[REPORT_WORD_CURRENT]) * 0.1f;
    // Published with every report, changed or not, so that an energy
    // integration fed from it advances steadily.
    if (this->battery_power_sensor_ != nullptr)
      this->battery_power_sensor_->publish_state(roundf(volts * amps));
  }
  if (report.charge_total_tenth_ah != StatusReport::ABSENT)
    this->publish_number_(this->charge_counter_sensor_, report.charge_total_tenth_ah * 0.1f);
  if (report.discharge_total_tenth_ah != StatusReport::ABSENT)
    this->publish_number_(this->discharge_counter_sensor_, report.discharge_total_tenth_ah * 0.1f);
  // The two counter sets are parts of one total (one counts inside time-of-use
  // schedule periods, the other outside them), so lifetime energy is their sum.
  const int64_t in_18 = report.counters_18[REPORT_COUNTER_AC_INPUT_ENERGY];
  const int64_t in_19 = report.counters_19[REPORT_COUNTER_AC_INPUT_ENERGY];
  if (in_18 != StatusReport::ABSENT && in_19 != StatusReport::ABSENT)
    this->publish_number_(this->ac_input_energy_sensor_, in_18 + in_19);
  const int64_t out_18 = report.counters_18[REPORT_COUNTER_AC_OUTPUT_ENERGY];
  const int64_t out_19 = report.counters_19[REPORT_COUNTER_AC_OUTPUT_ENERGY];
  if (out_18 != StatusReport::ABSENT && out_19 != StatusReport::ABSENT)
    this->publish_number_(this->ac_output_energy_sensor_, out_18 + out_19);
  const int64_t dc_18 = report.counters_18[REPORT_COUNTER_DC_INPUT_ENERGY];
  const int64_t dc_19 = report.counters_19[REPORT_COUNTER_DC_INPUT_ENERGY];
  if (dc_18 != StatusReport::ABSENT && dc_19 != StatusReport::ABSENT)
    this->publish_number_(this->dc_input_energy_sensor_, dc_18 + dc_19);
  // Hundredths of a volt.
  if (report.live[REPORT_LIVE_DC_INPUT_VOLTAGE] != StatusReport::ABSENT)
    this->publish_number_(this->dc_input_voltage_sensor_, report.live[REPORT_LIVE_DC_INPUT_VOLTAGE] * 0.01f);
  if (report.grid_loss_count != StatusReport::ABSENT)
    this->publish_number_(this->grid_loss_count_sensor_, report.grid_loss_count);
  // Ten-minute units, published in hours.
  if (report.running_time_10min != StatusReport::ABSENT)
    this->publish_number_(this->running_time_sensor_, report.running_time_10min / 6.0f);
  // Time without grid is a counter of its own (field 6.7).
  if (report.off_grid_time_10min != StatusReport::ABSENT) {
    this->publish_number_(this->off_grid_time_sensor_, report.off_grid_time_10min / 6.0f);
    // Derived: total running time minus the time without grid.
    if (report.running_time_10min >= report.off_grid_time_10min) {
      this->publish_number_(this->grid_connected_time_sensor_,
                            (report.running_time_10min - report.off_grid_time_10min) / 6.0f);
    }
  }
#endif

  ESP_LOGD(TAG, "  report: %lld Wh, %.1f V, %.1f A, cells %u-%u mV, SoC %lld %%, out %lld W, in %lld W",
           (long long) report.remaining_energy_wh, report.pack_voltage_a_tenth_v * 0.1f,
           (30000 - (int32_t) report.words[REPORT_WORD_CURRENT]) * 0.1f, report.words[REPORT_WORD_CELL_MIN],
           report.words[REPORT_WORD_CELL_MAX], (long long) report.live[REPORT_LIVE_SOC],
           (long long) report.live[REPORT_LIVE_OUTPUT_POWER], (long long) report.live[REPORT_LIVE_INPUT_POWER]);
  return true;
}

// ---------------------------------------------------------------------------
// Transmit
// ---------------------------------------------------------------------------

std::vector<uint8_t> AnkerSolixComponent::build_frame_(uint8_t function, uint16_t opcode, uint8_t origin,
                                                       const std::vector<uint8_t> &payload) {
  const size_t total = FRAME_HEADER_LEN + payload.size() + 1;
  std::vector<uint8_t> frame;
  frame.reserve(total);
  frame.push_back(FRAME_START_1);
  frame.push_back(FRAME_START_2);
  frame.push_back((uint8_t) (total & 0xFF));
  frame.push_back((uint8_t) (total >> 8));
  frame.push_back(FRAME_FIXED_BYTE);
  frame.push_back(origin);
  frame.push_back(function);
  frame.push_back((uint8_t) ((opcode >> 8) & 0x0F));
  frame.push_back((uint8_t) (opcode & 0xFF));
  frame.insert(frame.end(), payload.begin(), payload.end());
  uint8_t checksum = 0;
  for (uint8_t b : frame)
    checksum ^= b;
  frame.push_back(checksum);
  return frame;
}

void AnkerSolixComponent::send_request(uint8_t function, uint16_t opcode, const std::vector<uint8_t> &payload,
                                       bool confirm, uint8_t origin) {
  if (this->listen_only_) {
    ESP_LOGW(TAG, "listen_only is set; request func=0x%02X opcode=0x%03X not sent", function, opcode);
    return;
  }
  if (FRAME_HEADER_LEN + payload.size() + 1 >= FRAME_MAX_LEN) {
    ESP_LOGE(TAG, "Request func=0x%02X opcode=0x%03X is too large for one frame; not sent", function, opcode);
    return;
  }
  this->tx_queue_.push_back(PendingTx{this->build_frame_(function, opcode, origin, payload), function, opcode, confirm, 0});
}

void AnkerSolixComponent::request_status() {
  // The one-shot status request the app/cloud sends: A1 route, FE Unix time
  // (a uint32 behind its type byte). The MCU answers with opcode 0x900.
  const uint32_t now = (uint32_t)::time(nullptr);
  const uint8_t time_value[5] = {APP_TYPE_UINT32, (uint8_t) now, (uint8_t) (now >> 8), (uint8_t) (now >> 16),
                                 (uint8_t) (now >> 24)};
  Payload payload;
  payload.u8(0xA1, APP_ROUTE).raw(0xFE, time_value, 5);
  this->send_request(FUNC_APP, OP_APP_STATUS_REQUEST, payload.data, true, ORIGIN_APP);
}

bool SettingEntity::send_setting_(int32_t value) {
  if (this->solix_ == nullptr)
    return false;
  if (this->state_mask_ != 0) {
    if (!this->raw_known_) {
      ESP_LOGW(TAG, "Setting not sent: its current value is not known yet (no status report received)");
      return false;
    }
    value = (this->raw_ & ~(int32_t) this->state_mask_) | ((value << this->state_shift_) & this->state_mask_);
  }
  if (!this->solix_->send_setting(this->command_opcode_, this->command_tag_, this->command_type_, value,
                                  this->command_arg_))
    return false;
  // So that a second change made before the next status report builds on this one.
  if (this->state_mask_ != 0)
    this->raw_ = value;
  return true;
}

static void add_app_value(Payload &payload, uint8_t tag, uint8_t type, int32_t value) {
  const uint8_t bytes[5] = {type, (uint8_t) value, (uint8_t) (value >> 8), (uint8_t) (value >> 16),
                            (uint8_t) (value >> 24)};
  const size_t width = type == APP_TYPE_UINT8 ? 1 : (type == APP_TYPE_INT16 ? 2 : 4);
  payload.raw(tag, bytes, 1 + width);
}

void AnkerSolixComponent::add_transaction_id_(Payload &payload) {
  // The time in milliseconds as 13 ASCII digits behind a text type byte.
  char id[1 + 13 + 1];
  id[0] = (char) APP_TYPE_TEXT;
  const unsigned long long ms = (unsigned long long) ::time(nullptr) * 1000ULL + millis() % 1000;
  snprintf(id + 1, sizeof(id) - 1, "%013llu", ms % 10000000000000ULL);
  payload.raw(0xFD, (const uint8_t *) id, 1 + 13);
}

bool AnkerSolixComponent::send_setting(uint16_t opcode, uint8_t tag, uint8_t type, int32_t value, uint8_t arg) {
  // Layout used by the app/cloud for setting commands:
  //   A1 route, the setting TLV(s) with each value behind its type byte, FD transaction ID.
  static const char *const NOT_KNOWN = "not sent: it depends on values no status report has delivered yet";
  Payload payload;
  payload.u8(0xA1, APP_ROUTE);

  if (opcode == OP_APP_DEVICE_SETTINGS && (tag == TAG_MAX_SOC || tag == TAG_MIN_SOC)) {
    // Upper and lower charge limits.
    const int32_t max_soc = tag == TAG_MAX_SOC ? value : this->max_soc_;
    const int32_t min_soc = tag == TAG_MIN_SOC ? value : this->min_soc_;
    if (max_soc < 0 || min_soc < 0) {
      ESP_LOGW(TAG, "Charge limits %s", NOT_KNOWN);
      return false;
    }
    add_app_value(payload, TAG_MAX_SOC, APP_TYPE_UINT8, max_soc);
    add_app_value(payload, TAG_MIN_SOC, APP_TYPE_UINT8, min_soc);
    this->max_soc_ = max_soc;
    this->min_soc_ = min_soc;

  } else if (opcode == OP_APP_DISPLAY && (tag == TAG_CLOCK_START || tag == TAG_CLOCK_END ||
                                          tag == TAG_CLOCK_WEEKDAYS || tag == TAG_NIGHT_SWITCH ||
                                          tag == TAG_NIGHT_START || tag == TAG_NIGHT_END)) {
    // Clock display schedule and the night settings.
    if (!this->clock_known_) {
      ESP_LOGW(TAG, "Clock schedule %s", NOT_KNOWN);
      return false;
    }
    if (tag == TAG_CLOCK_START)
      this->clock_start_ = value;
    if (tag == TAG_CLOCK_END)
      this->clock_end_ = value;
    if (tag == TAG_CLOCK_WEEKDAYS)
      this->clock_weekdays_ = value;
    if (tag == TAG_NIGHT_SWITCH)
      this->night_switch_ = value;
    if (tag == TAG_NIGHT_START)
      this->night_start_ = value;
    if (tag == TAG_NIGHT_END)
      this->night_end_ = value;
    add_app_value(payload, TAG_CLOCK_START, APP_TYPE_INT16, this->clock_start_);
    add_app_value(payload, TAG_CLOCK_END, APP_TYPE_INT16, this->clock_end_);
    add_app_value(payload, TAG_CLOCK_WEEKDAYS, APP_TYPE_UINT8, this->clock_weekdays_);
    add_app_value(payload, TAG_NIGHT_SWITCH, APP_TYPE_UINT8, this->night_switch_);
    add_app_value(payload, TAG_NIGHT_START, APP_TYPE_INT16, this->night_start_);
    add_app_value(payload, TAG_NIGHT_END, APP_TYPE_INT16, this->night_end_);

  } else if (opcode == OP_APP_BACKUP && tag == TAG_BACKUP_WINDOW) {
    // Planned backup charge window: plan ID, the backup switch as it is, a
    // "window follows" flag, then target charge level, a zero and both times.
    if (!this->backup_known_ || this->max_soc_ < 0) {
      ESP_LOGW(TAG, "Backup charge window %s", NOT_KNOWN);
      return false;
    }
    uint32_t start = arg == 0 ? (uint32_t) value : this->backup_start_;
    uint32_t end = arg == 1 ? (uint32_t) value : this->backup_end_;
    // A window that was never set reads as zero: start now, no fixed end.
    if (start == 0)
      start = (uint32_t)::time(nullptr);
    if (end == 0)
      end = 0xFFFFFFFF;
    if (end <= start) {
      ESP_LOGW(TAG, "Backup charge window not sent: it would end before it starts");
      return false;
    }
    add_app_value(payload, 0xA3, APP_TYPE_UINT8, BACKUP_PLAN_ID);
    add_app_value(payload, 0xA4, APP_TYPE_UINT8, BACKUP_OPTION_SWITCH);
    add_app_value(payload, 0xA5, APP_TYPE_UINT8, this->backup_switch_);
    add_app_value(payload, 0xA6, APP_TYPE_UINT8, 1);
    const uint8_t window[11] = {APP_TYPE_RECORD,          (uint8_t) this->max_soc_, 0,
                                (uint8_t) start,          (uint8_t) (start >> 8),   (uint8_t) (start >> 16),
                                (uint8_t) (start >> 24),  (uint8_t) end,            (uint8_t) (end >> 8),
                                (uint8_t) (end >> 16),    (uint8_t) (end >> 24)};
    payload.raw(TAG_BACKUP_WINDOW, window, sizeof(window));
    this->backup_start_ = start;
    this->backup_end_ = end;

  } else if (opcode == OP_APP_BACKUP) {
    // Backup option on/off: plan ID, which option, its new state.
    add_app_value(payload, 0xA3, APP_TYPE_UINT8, BACKUP_PLAN_ID);
    add_app_value(payload, 0xA4, APP_TYPE_UINT8, arg);
    add_app_value(payload, 0xA5, APP_TYPE_UINT8, value);
    if (arg == BACKUP_OPTION_SWITCH)
      this->backup_switch_ = value != 0;

  } else {
    add_app_value(payload, tag, type, value);
  }

  this->add_transaction_id_(payload);
  ESP_LOGI(TAG, "Setting: opcode=0x%03X tag=0x%02X value=%" PRId32, opcode, tag, value);
  this->send_request(FUNC_APP, opcode, payload.data, true, ORIGIN_APP);
  // Read the result back rather than trusting the request.
  this->request_status();
  return true;
}

bool AnkerSolixComponent::set_tou_schedule(const std::vector<uint8_t> &slots) {
  // The schedule command repeats the usage mode, carries two fields the app
  // always sends as zero, the slot count, and the slots without a count byte.
  const size_t count = slots.size() / 3;
  if (slots.size() % 3 != 0 || count == 0 || count > TOU_MAX_SLOTS) {
    ESP_LOGW(TAG, "Time-of-use schedule not sent: it needs 1 to %u slots", (unsigned) TOU_MAX_SLOTS);
    return false;
  }
  if (this->usage_mode_ < 0) {
    ESP_LOGW(TAG, "Time-of-use schedule not sent: the usage mode is not known yet (no status report received)");
    return false;
  }
  Payload payload;
  payload.u8(0xA1, APP_ROUTE);
  add_app_value(payload, 0xA2, APP_TYPE_UINT8, this->usage_mode_);
  add_app_value(payload, 0xA3, APP_TYPE_UINT8, 0);
  add_app_value(payload, 0xA4, APP_TYPE_UINT8, 0);
  add_app_value(payload, 0xA6, APP_TYPE_UINT8, (int32_t) count);
  std::vector<uint8_t> record;
  record.push_back(APP_TYPE_RECORD);
  record.insert(record.end(), slots.begin(), slots.end());
  payload.raw(0xA7, record.data(), record.size());
  this->add_transaction_id_(payload);
  ESP_LOGI(TAG, "Setting: time-of-use schedule with %u slot(s)", (unsigned) count);
  this->send_request(FUNC_APP, OP_APP_TOU, payload.data, true, ORIGIN_APP);
  this->request_status();
  return true;
}

void AnkerSolixComponent::probe(uint16_t opcode, uint8_t tag, uint8_t type, int32_t value) {
  Payload payload;
  payload.u8(0xA1, APP_ROUTE);
  add_app_value(payload, tag, type, value);
  this->add_transaction_id_(payload);
  ESP_LOGW(TAG, "PROBE: opcode=0x%03X tag=0x%02X type=0x%02X value=%" PRId32, opcode, tag, type, value);
  this->dump_frames_ = 4;
  this->send_request(FUNC_APP, opcode, payload.data, true, ORIGIN_APP);
  this->request_status();
}

void AnkerSolixComponent::dump_status() {
  this->dump_frames_ = 3;
  this->request_status();
}

void AnkerSolixComponent::sync_time() {
  // A1 = UTC seconds, A2 = offset in seconds, daylight saving included; 4 bytes
  // each, no type byte on this function. The MCU computes local time as
  // UTC minus A2, so A2 is seconds WEST of UTC (+28800 for UTC-8). Established
  // on the unit: sending -28800 made its clock read UTC+8.
  const time_t now = ::time(nullptr);
  if (now < 1704067200) {  // 2024-01-01: the clock has not been set
    ESP_LOGW(TAG, "Time not sent to the MCU: the module's own clock is not set");
    return;
  }
  ESPTime local = ESPTime::from_epoch_local(now);
  local.recalc_timestamp_utc(false);
  const int32_t offset = (int32_t) (now - local.timestamp);
  ESP_LOGI(TAG, "Time sync to MCU: %lld, offset west of UTC %" PRId32 " s", (long long) now, offset);
  this->send_request(FUNC_MODULE, OP_TIME_SYNC, Payload().u32(0xA1, (uint32_t) now).u32(0xA2, (uint32_t) offset).data,
                     true);
}

void AnkerSolixComponent::set_poll_interval(uint32_t seconds) {
  if (seconds == this->poll_interval_s_)
    return;
  ESP_LOGI(TAG, "Poll interval: %" PRIu32 " s%s", seconds, seconds == 0 ? " (polling off)" : "");
  this->poll_interval_s_ = seconds;
}

void AnkerSolixComponent::poll_() {
  if (this->listen_only_ || !this->poll_started_ || this->poll_interval_s_ == 0)
    return;
  const uint32_t now = millis();
  if (now - this->last_poll_ms_ < this->poll_interval_s_ * 1000)
    return;
  this->last_poll_ms_ = now;
  // Never stack polls: if the previous one is still waiting its turn or its
  // reply, skip this round.
  for (const auto &pending : this->tx_queue_) {
    if (pending.function == FUNC_APP && pending.opcode == OP_APP_STATUS_REQUEST)
      return;
  }
  this->request_status();
}

void AnkerSolixComponent::send_reply_(uint8_t origin, uint8_t function, uint16_t request_opcode,
                                      const std::vector<uint8_t> &payload) {
  // A reply repeats the request's origin byte and is never itself confirmed,
  // so it goes out at once rather than through the request queue.
  this->transmit_(this->build_frame_(function, request_opcode + OPCODE_REPLY, origin, payload));
}

void AnkerSolixComponent::transmit_(const std::vector<uint8_t> &frame) {
  // Wake handshake, done for every frame whether or not the MCU is awake:
  // invert the strobe, wait one tick, and repeat until the MCU raises its
  // awake line or 100 rounds have passed. The frame is written either way.
  uint8_t rounds = 0;
  bool awake = false;
  while (rounds < WAKE_MAX_ROUNDS && !awake) {
    this->wake_state_ = !this->wake_state_;
    this->wake_pin_->digital_write(this->wake_state_);
    delay(1);
    rounds++;
    awake = this->awake_pin_->digital_read();
    if ((rounds & 0x0F) == 0)
      App.feed_wdt();
  }
  if (!awake)
    this->wake_failures_++;

  this->write_array(frame.data(), frame.size());
  this->last_tx_ms_ = millis();
  this->frames_sent_++;

  const uint16_t opcode = ((uint16_t) (frame[7] & 0x0F) << 8) | frame[8];
  ESP_LOGI(TAG, "t=%" PRIu32 " ms: TX #%" PRIu32 ": func=0x%02X opcode=0x%03X (%s) len=%u, wake rounds=%u%s",
           this->last_tx_ms_, this->frames_sent_, frame[6], opcode, opcode >= OPCODE_REPLY ? "reply" : "request",
           (unsigned) frame.size(), rounds, awake ? "" : " - MCU NEVER SIGNALLED AWAKE");
}

void AnkerSolixComponent::process_tx_queue_() {
  if (this->tx_queue_.empty())
    return;
  PendingTx &pending = this->tx_queue_.front();
  const uint32_t since_tx = millis() - this->last_tx_ms_;

  if (pending.attempts == 0) {
    // Leave a short gap after whatever was sent last.
    if (this->frames_sent_ > 0 && since_tx < TX_GAP_MS)
      return;
  } else {
    if (since_tx < TX_RETRY_MS)
      return;
    if (pending.attempts >= TX_MAX_ATTEMPTS) {
      ESP_LOGW(TAG, "t=%" PRIu32 " ms: no reply to func=0x%02X opcode=0x%03X after %u attempts; giving up", millis(),
               pending.function, pending.opcode, pending.attempts);
      this->requests_unconfirmed_++;
      this->tx_queue_.pop_front();
      return;
    }
  }

  pending.attempts++;
  this->transmit_(pending.frame);
  if (!pending.confirm)
    this->tx_queue_.pop_front();
}

// ---------------------------------------------------------------------------
// Logging helpers
// ---------------------------------------------------------------------------

void AnkerSolixComponent::add_stray_(uint8_t byte) {
  if (this->stray_len_ == sizeof(this->stray_))
    this->flush_stray_();
  this->stray_[this->stray_len_++] = byte;
  this->stray_last_ms_ = millis();
  this->stray_total_++;
}

void AnkerSolixComponent::flush_stray_() {
  if (this->stray_len_ == 0)
    return;
  ESP_LOGW(TAG, "t=%" PRIu32 " ms: %u byte(s) outside any frame:", millis(), (unsigned) this->stray_len_);
  this->log_hex_("  stray", this->stray_, this->stray_len_);
  this->stray_len_ = 0;
}

void AnkerSolixComponent::log_hex_(const char *prefix, const uint8_t *data, size_t len) {
  static const char HEX_DIGITS[] = "0123456789ABCDEF";
  char line[HEX_BYTES_PER_LINE * 3 + 1];
  for (size_t offset = 0; offset < len; offset += HEX_BYTES_PER_LINE) {
    size_t pos = 0;
    for (size_t i = offset; i < len && i < offset + HEX_BYTES_PER_LINE; i++) {
      line[pos++] = HEX_DIGITS[data[i] >> 4];
      line[pos++] = HEX_DIGITS[data[i] & 0x0F];
      line[pos++] = ' ';
    }
    line[pos > 0 ? pos - 1 : 0] = '\0';
    ESP_LOGI(TAG, "%s %04X: %s", prefix, (unsigned) offset, line);
    // A maximum-size frame is ~35 lines; keep the watchdog and Wi-Fi fed.
    App.feed_wdt();
  }
}

bool AnkerSolixComponent::check_tlvs_(const uint8_t *data, size_t len, bool app) {
  size_t pos = 0;
  while (pos < len) {
    size_t header_len;
    size_t item_len;
    if (!read_tlv_header(data + pos, len - pos, app, &header_len, &item_len)) {
      ESP_LOGW(TAG, "  payload is not clean TLV from offset %u", (unsigned) pos);
      return false;
    }
    pos += header_len + item_len;
  }
  return true;
}

void AnkerSolixComponent::log_slots_() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
  if (running != nullptr) {
    ESP_LOGCONFIG(TAG, "  Running slot: %s @ 0x%06" PRIX32 " (%" PRIu32 " KB)", running->label, running->address,
                  running->size / 1024);
  }
  if (other == nullptr) {
    ESP_LOGCONFIG(TAG, "  Other slot: none");
    return;
  }
  esp_app_desc_t desc;
  if (esp_ota_get_partition_description(other, &desc) == ESP_OK) {
    ESP_LOGCONFIG(TAG, "  Other slot: %s @ 0x%06" PRIX32 " holds '%s' version '%s'", other->label, other->address,
                  desc.project_name, desc.version);
  } else {
    ESP_LOGCONFIG(TAG, "  Other slot: %s @ 0x%06" PRIX32 " holds no readable application", other->label,
                  other->address);
  }
}

void AnkerSolixComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "Anker SOLIX MCU link (%s):",
                this->listen_only_ ? "listen only, nothing is sent to the MCU" : "module housekeeping active");
  LOG_PIN("  Wake strobe pin: ", this->wake_pin_);
  LOG_PIN("  MCU awake pin: ", this->awake_pin_);
  LOG_PIN("  Heartbeat pin: ", this->heartbeat_pin_);
  ESP_LOGCONFIG(TAG,
                "  Heartbeat interval: %" PRIu32 " ms\n"
                "  Reported module version: '%s'\n"
                "  Reported hardware string: '%s'\n"
                "  MCU awake line: %s\n"
                "  Received: %" PRIu32 " good, %" PRIu32 " bad frames; %" PRIu32 " stray bytes\n"
                "  Sent: %" PRIu32 " frames; %" PRIu32 " request(s) never confirmed; %" PRIu32 " wake failure(s)\n"
                "  Status poll interval: %" PRIu32 " s (0 = off); %" PRIu32 " status reply/replies decoded\n"
                "  0x401 reports decoded: %" PRIu32 "\n"
                "  Control entities: %u",
                this->heartbeat_interval_ms_, this->module_version_.c_str(), this->hardware_version_.c_str(),
                this->awake_state_ ? "HIGH" : "LOW", this->frames_ok_, this->frames_bad_, this->stray_total_,
                this->frames_sent_, this->requests_unconfirmed_, this->wake_failures_, this->poll_interval_s_,
                this->telemetry_frames_, this->report_frames_, (unsigned) this->settings_.size());
  this->log_slots_();
}

}  // namespace esphome::anker_solix
