#pragma once

#include "esphome/components/uart/uart.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/hal.h"

#ifdef USE_SENSOR
#include "esphome/components/sensor/sensor.h"
#endif
#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif

#include <deque>
#include <string>
#include <vector>

namespace esphome::anker_solix {

// Frame layout (both directions), from docs/esp32_mcu_interface.md section 6.1:
//   0     0xFF
//   1     0x09
//   2..3  total frame length, little-endian, including the checksum
//   4     0x03
//   5     origin marker
//   6     function ID
//   7     flags (high nibble) | opcode bits 11..8 (low nibble)
//   8     opcode bits 7..0
//   9..   payload
//   last  XOR of every preceding byte
static const uint8_t FRAME_START_1 = 0xFF;
static const uint8_t FRAME_START_2 = 0x09;
static const uint8_t FRAME_FIXED_BYTE = 0x03;
static const size_t FRAME_HEADER_LEN = 9;
static const size_t FRAME_MIN_LEN = FRAME_HEADER_LEN + 1;
static const size_t FRAME_MAX_LEN = 1100;  // declared length must be below this
static const uint32_t FRAME_BYTE_TIMEOUT_MS = 200;

static const uint8_t FLAG_FRAGMENT = 0x80;
static const uint8_t FLAG_ENCRYPTED = 0x40;
static const uint16_t OPCODE_REPLY = 0x800;

static const uint8_t ORIGIN_MODULE = 0x01;
static const uint8_t ORIGIN_APP = 0x00;  // frames that originate from the app/cloud side

// Function IDs (section 6.4).
static const uint8_t FUNC_MODULE = 0x10;
static const uint8_t FUNC_APP = 0x0F;

// Function 0x0F (application traffic) opcodes.
static const uint16_t OP_APP_STATUS_REQUEST = 0x100;  // one-shot; answered with 0x900
static const uint16_t OP_APP_REPORT = 0x401;  // protobuf status report, every 10 s
static const uint16_t OP_APP_TELEMETRY = 0x421;
static const uint16_t OP_APP_STATUS = 0x900;  // reply to 0x100: status byte, then the 0x421 content
// Route byte the app/cloud puts in TLV A1 of its requests.
static const uint8_t APP_ROUTE = 0x22;
// Setting commands: each carries the route, one setting TLV and a transaction ID.
static const uint16_t OP_APP_AC_SETTINGS = 0x101;
static const uint16_t OP_APP_DC_SETTINGS = 0x102;
static const uint16_t OP_APP_DEVICE_SETTINGS = 0x103;
// The two charge-limit settings travel together in one 0x103 command.
static const uint8_t TAG_MAX_SOC = 0xAA;
static const uint8_t TAG_MIN_SOC = 0xAB;
// Time-of-use: usage mode, backup reserve and the tariff schedule.
static const uint16_t OP_APP_TOU = 0x090;
// Backup charge: on/off options and the planned charge window.
static const uint16_t OP_APP_BACKUP = 0x05E;
static const uint8_t TAG_BACKUP_WINDOW = 0xA7;
static const uint8_t BACKUP_PLAN_ID = 3;
static const uint8_t BACKUP_OPTION_SWITCH = 0;
static const uint8_t BACKUP_OPTION_STORM_GUARD = 1;
// Display theme and clock. The clock schedule fields travel together.
static const uint16_t OP_APP_DISPLAY = 0x091;
static const uint8_t TAG_CLOCK_START = 0xA8;
static const uint8_t TAG_CLOCK_END = 0xA9;
static const uint8_t TAG_CLOCK_WEEKDAYS = 0xAA;
static const uint8_t TAG_NIGHT_SWITCH = 0xAB;
static const uint8_t TAG_NIGHT_START = 0xAE;
static const uint8_t TAG_NIGHT_END = 0xAF;
// Status report TLVs with these settings.
static const uint8_t TAG_STATUS_TOU = 0xD9;
static const uint8_t TAG_STATUS_DISPLAY = 0xDA;
// Not a real TLV: the part of 0xD9 that follows its variable-length tariff
// schedule, handed to the control entities as a record of its own:
//   [0] backup status, [1] backup switch, [2] storm guard,
//   [3..6] window start, [7..10] window end (Unix time, little-endian).
static const uint8_t TAG_STATUS_BACKUP = 0x01;
static const size_t TOU_MAX_SLOTS = 6;
// Module -> MCU time sync (function 0x10).
static const uint16_t OP_TIME_SYNC = 0x26;
// Value type bytes that lead every application TLV value.
static const uint8_t APP_TYPE_TEXT = 0x00;
static const uint8_t APP_TYPE_UINT8 = 0x01;
static const uint8_t APP_TYPE_INT16 = 0x02;
static const uint8_t APP_TYPE_RECORD = 0x04;
static const uint8_t APP_TYPE_UINT32 = 0x03;

// Function 0x10 opcodes the component handles (section 6.6).
static const uint16_t OP_GET_MAC = 0x02;
static const uint16_t OP_GET_CONNECTIVITY = 0x03;
static const uint16_t OP_IDENTITY_PUSH = 0x0D;
static const uint16_t OP_GET_VERSIONS = 0x1F;
static const uint16_t OP_MODULE_STATUS = 0x27;
static const uint16_t OP_OTA_FLAGS = 0x39;

static const uint8_t MODULE_STATUS_BOOTING = 0;
static const uint8_t MODULE_STATUS_READY = 2;

// Transmit timing (sections 4.2 and 6.3).
static const uint8_t WAKE_MAX_ROUNDS = 100;
static const uint8_t TX_MAX_ATTEMPTS = 3;
static const uint32_t TX_RETRY_MS = 350;
static const uint32_t TX_GAP_MS = 30;

/// Appends TLV items (tag, length, value) to a payload. Tags must be added in
/// ascending order; the MCU-side parser is expected to ignore any that are not.
class Payload {
 public:
  Payload &status(uint8_t value) {
    this->data.push_back(value);
    return *this;
  }
  Payload &raw(uint8_t tag, const uint8_t *value, size_t len) {
    if (len > 255)
      len = 255;
    this->data.push_back(tag);
    this->data.push_back((uint8_t) len);
    this->data.insert(this->data.end(), value, value + len);
    return *this;
  }
  Payload &u8(uint8_t tag, uint8_t value) { return this->raw(tag, &value, 1); }
  Payload &u32(uint8_t tag, uint32_t value) {
    const uint8_t bytes[4] = {(uint8_t) value, (uint8_t) (value >> 8), (uint8_t) (value >> 16), (uint8_t) (value >> 24)};
    return this->raw(tag, bytes, 4);
  }
  Payload &text(uint8_t tag, const std::string &value) {
    return this->raw(tag, (const uint8_t *) value.data(), value.size());
  }

  std::vector<uint8_t> data;
};

class AnkerSolixComponent;

/// Base for the control entities (switch.py, number.py, select.py,
/// datetime.py). Each one knows which command changes its setting and where
/// the setting's current value sits in the MCU's status report.
class SettingEntity {
 public:
  void set_solix_parent(AnkerSolixComponent *parent) { this->solix_ = parent; }
  /// The command that changes the setting: opcode, TLV tag, value type byte,
  /// and an extra argument some commands need (see send_setting).
  void set_command(uint16_t opcode, uint8_t tag, uint8_t type, uint8_t arg = 0) {
    this->command_opcode_ = opcode;
    this->command_tag_ = tag;
    this->command_type_ = type;
    this->command_arg_ = arg;
  }
  /// Where the current value is reported: status TLV tag, byte offset in its
  /// record, and width in bytes (1, 2 or 4; little-endian).
  void set_state_source(uint8_t tag, uint8_t offset, uint8_t width) {
    this->state_tag_ = tag;
    this->state_offset_ = offset;
    this->state_width_ = width;
  }
  /// For a setting that is only some bits of the reported value. The other
  /// bits are kept as last reported when the setting is changed.
  void set_state_mask(uint8_t mask, uint8_t shift) {
    this->state_mask_ = mask;
    this->state_shift_ = shift;
  }
  uint8_t get_state_tag() const { return this->state_tag_; }
  uint8_t get_state_offset() const { return this->state_offset_; }
  uint8_t get_state_width() const { return this->state_width_; }

  /// Called by the component with the raw value from the status report.
  void handle_reported(int32_t raw) {
    this->raw_ = raw;
    this->raw_known_ = true;
    this->on_setting_value(this->state_mask_ != 0 ? (raw & this->state_mask_) >> this->state_shift_ : raw);
  }

 protected:
  /// Called with the value the MCU reports for this setting.
  virtual void on_setting_value(int32_t value) = 0;
  /// Returns false when the command could not be sent.
  bool send_setting_(int32_t value);

  AnkerSolixComponent *solix_{nullptr};
  uint16_t command_opcode_{0};
  uint8_t command_tag_{0};
  uint8_t command_type_{APP_TYPE_UINT8};
  uint8_t command_arg_{0};
  uint8_t state_tag_{0};
  uint8_t state_offset_{0};
  uint8_t state_width_{1};
  uint8_t state_mask_{0};
  uint8_t state_shift_{0};
  int32_t raw_{0};
  bool raw_known_{false};
};

/// Implemented by the text entity that shows the time-of-use schedule.
class TouScheduleListener {
 public:
  /// `slots` holds `count` entries of 3 bytes: tariff (1 peak, 2 mid, 3 off),
  /// start hour, end hour.
  virtual void on_tou_schedule(const uint8_t *slots, size_t count) = 0;
};

class AnkerSolixComponent : public Component, public uart::UARTDevice {
#ifdef USE_SENSOR
  SUB_SENSOR(battery_soc)
  SUB_SENSOR(battery_soh)
  SUB_SENSOR(temperature)
  SUB_SENSOR(output_power)
  SUB_SENSOR(ac_output_power)
  SUB_SENSOR(dc_output_power)
  SUB_SENSOR(ac_input_power)
  SUB_SENSOR(dc_input_power)
  SUB_SENSOR(usbc_1_power)
  SUB_SENSOR(usbc_2_power)
  SUB_SENSOR(usbc_3_power)
  SUB_SENSOR(usba_1_power)
  SUB_SENSOR(remaining_time)
  SUB_SENSOR(ac_input_limit)
  SUB_SENSOR(max_soc)
  SUB_SENSOR(min_soc)
  SUB_SENSOR(error_code)
  // From the 0x401 status report.
  SUB_SENSOR(remaining_energy)
  SUB_SENSOR(battery_voltage)
  SUB_SENSOR(battery_current)
  SUB_SENSOR(battery_power)
  SUB_SENSOR(cell_voltage_max)
  SUB_SENSOR(cell_voltage_min)
  SUB_SENSOR(cell_voltage_delta)
  SUB_SENSOR(temperature_2)
  SUB_SENSOR(charge_counter)
  SUB_SENSOR(discharge_counter)
  SUB_SENSOR(ac_input_energy)
  SUB_SENSOR(ac_output_energy)
  SUB_SENSOR(dc_input_energy)
  SUB_SENSOR(dc_input_voltage)
  SUB_SENSOR(grid_loss_count)
  SUB_SENSOR(running_time)
  SUB_SENSOR(grid_connected_time)
  SUB_SENSOR(off_grid_time)
#endif
#ifdef USE_BINARY_SENSOR
  SUB_BINARY_SENSOR(ac_output)
  SUB_BINARY_SENSOR(dc_output)
  SUB_BINARY_SENSOR(ac_input_connected)
  SUB_BINARY_SENSOR(mcu_awake)
#endif
#ifdef USE_TEXT_SENSOR
  SUB_TEXT_SENSOR(working_status)
  SUB_TEXT_SENSOR(battery_status)
  SUB_TEXT_SENSOR(serial_number)
  SUB_TEXT_SENSOR(mcu_version)
  SUB_TEXT_SENSOR(bms_version)
#endif

 public:
  void set_wake_pin(GPIOPin *pin) { this->wake_pin_ = pin; }
  void set_awake_pin(GPIOPin *pin) { this->awake_pin_ = pin; }
  void set_heartbeat_pin(GPIOPin *pin) { this->heartbeat_pin_ = pin; }
  void set_heartbeat_interval(uint32_t ms) { this->heartbeat_interval_ms_ = ms; }
  void set_module_version(const std::string &value) { this->module_version_ = value; }
  void set_hardware_version(const std::string &value) { this->hardware_version_ = value; }
  void set_listen_only(bool value) { this->listen_only_ = value; }
  void set_announce_delay(uint32_t ms) { this->announce_delay_ms_ = ms; }
  /// Seconds between status requests to the MCU; 0 turns polling off.
  void set_poll_interval(uint32_t seconds);
  uint32_t get_poll_interval() const { return this->poll_interval_s_; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  /// Queue a request to the MCU. With `confirm`, it is resent (3 attempts,
  /// 350 ms apart) until the MCU's reply (opcode + 0x800) arrives.
  void send_request(uint8_t function, uint16_t opcode, const std::vector<uint8_t> &payload, bool confirm,
                    uint8_t origin = ORIGIN_MODULE);

  /// Ask the MCU for one status report (opcode 0x100, answered with 0x900).
  void request_status();

  /// Change one setting on the power station, then ask for a fresh status
  /// report. `type` is the value type byte (uint8, int16 or uint32).
  /// Returns false, with a warning in the log, when the command cannot be built
  /// yet because it depends on values no status report has delivered.
  ///
  /// Most commands carry just the one setting. Three groups are sent together,
  /// with the members not being changed kept at their last reported values:
  /// the charge limits (0x103 AA/AB), the clock schedule (0x091 A8-AB, AE, AF)
  /// and the backup charge window (0x05E A7; `arg` 0 = start, 1 = end). For the
  /// backup options (0x05E A5) `arg` picks the option: 0 switch, 1 storm guard.
  bool send_setting(uint16_t opcode, uint8_t tag, uint8_t type, int32_t value, uint8_t arg = 0);
  void register_setting(SettingEntity *entity) { this->settings_.push_back(entity); }

  /// Replace the time-of-use schedule. `slots` is 3 bytes per slot: tariff
  /// (1 peak, 2 mid, 3 off), start hour, end hour. At most 6 slots.
  bool set_tou_schedule(const std::vector<uint8_t> &slots);
  void set_tou_schedule_listener(TouScheduleListener *listener) { this->tou_listener_ = listener; }

  /// Send the current time and the offset west of UTC to the MCU (opcode 0x26).
  void sync_time();

  /// Debugging aids for exploring commands. probe() sends one application
  /// command with a single setting TLV exactly as given (no grouping), then
  /// asks for status; both it and dump_status() make the next few received
  /// frames print as hex whether or not they were understood.
  void probe(uint16_t opcode, uint8_t tag, uint8_t type, int32_t value);
  void dump_status();

 protected:
  struct PendingTx {
    std::vector<uint8_t> frame;
    uint8_t function;
    uint16_t opcode;
    bool confirm;
    uint8_t attempts;
  };

  // Receive path
  void poll_awake_pin_();
  void handle_byte_(uint8_t byte);
  void handle_frame_();
  void add_stray_(uint8_t byte);
  void flush_stray_();
  void log_hex_(const char *prefix, const uint8_t *data, size_t len);
  // Both return false when the payload could not be parsed as TLV.
  bool check_tlvs_(const uint8_t *data, size_t len, bool app);
  bool check_payload_(const uint8_t *frame, size_t len);
  void log_slots_();

  // Protocol. These return true when the frame was handled.
  bool dispatch_frame_(const uint8_t *frame, size_t len);
  bool handle_module_request_(uint8_t origin, uint16_t opcode, const uint8_t *payload, size_t len);
  bool handle_reply_(uint8_t function, uint16_t opcode, const uint8_t *payload, size_t len);
  void reply_connectivity_(uint8_t origin);
  bool find_tlv_(const uint8_t *payload, size_t len, uint8_t tag, const uint8_t **value, size_t *value_len);
  std::string mac_text_(bool wifi);

  // Telemetry
  void parse_telemetry_(const uint8_t *payload, size_t len);
  bool parse_report_(const uint8_t *payload, size_t len);
  void publish_number_(void *sensor, float value);
  void publish_text_(void *sensor, const std::string &value);
  void notify_settings_(uint8_t tag, const uint8_t *data, size_t len);
  void add_transaction_id_(Payload &payload);

  // Transmit path
  std::vector<uint8_t> build_frame_(uint8_t function, uint16_t opcode, uint8_t origin,
                                    const std::vector<uint8_t> &payload);
  void send_reply_(uint8_t origin, uint8_t function, uint16_t request_opcode, const std::vector<uint8_t> &payload);
  void transmit_(const std::vector<uint8_t> &frame);
  void process_tx_queue_();
  void poll_();

  GPIOPin *wake_pin_{nullptr};
  GPIOPin *awake_pin_{nullptr};
  GPIOPin *heartbeat_pin_{nullptr};
  uint32_t heartbeat_interval_ms_{10000};
  bool heartbeat_state_{false};
  bool wake_state_{false};
  bool listen_only_{false};
  uint32_t announce_delay_ms_{500};
  uint32_t poll_interval_s_{5};
  std::vector<SettingEntity *> settings_;
  // Last reported charge limits, needed because they are set as a pair.
  int16_t max_soc_{-1};
  int16_t min_soc_{-1};
  // Last reported values that grouped commands have to repeat.
  TouScheduleListener *tou_listener_{nullptr};
  int16_t usage_mode_{-1};
  bool backup_known_{false};
  uint8_t backup_switch_{0};
  uint32_t backup_start_{0};
  uint32_t backup_end_{0};
  bool clock_known_{false};
  int16_t clock_start_{0};
  int16_t clock_end_{0};
  uint8_t clock_weekdays_{0};
  uint8_t night_switch_{0};
  int16_t night_start_{0};
  int16_t night_end_{0};
  uint32_t last_poll_ms_{0};
  bool poll_started_{false};
  uint32_t telemetry_frames_{0};
  uint32_t report_frames_{0};
  uint32_t last_full_publish_ms_{0};
  bool force_publish_{true};

  std::string module_version_;
  std::string hardware_version_;

  bool awake_state_{false};
  uint32_t awake_changed_ms_{0};

  uint8_t rx_[FRAME_MAX_LEN];
  size_t rx_len_{0};
  size_t rx_expected_{0};
  uint32_t rx_last_byte_ms_{0};

  // Bytes that arrived outside any frame; logged rather than dropped so that
  // nothing the MCU sends goes unseen.
  uint8_t stray_[32];
  size_t stray_len_{0};
  uint32_t stray_last_ms_{0};

  std::deque<PendingTx> tx_queue_;
  uint32_t last_tx_ms_{0};

  uint32_t frames_ok_{0};
  uint32_t frames_bad_{0};
  uint32_t stray_total_{0};
  uint32_t frames_sent_{0};
  uint32_t requests_unconfirmed_{0};
  uint32_t wake_failures_{0};
  uint8_t dump_frames_{0};
};

}  // namespace esphome::anker_solix
