#pragma once

// Decoder for the MCU's 0x0F / 0x401 status report: a Protocol Buffers message
// sent every 10 s while the MCU is awake. Field meanings are from section 6.8
// of docs/esp32_mcu_interface.md, which rates each one as matched, fits or guess.
//
// This file has no ESPHome dependencies so the decoder can be tested on a PC.

#include <cstddef>
#include <cstdint>

namespace esphome::anker_solix {

struct StatusReport {
  static const int64_t ABSENT = -1;
  static const size_t WORD_COUNT = 16;
  static const size_t COUNTER_COUNT = 8;
  static const size_t LIVE_COUNT = 10;

  // Field 1: product number.
  char product[16] = {0};

  // Field 14.1: sixteen little-endian 16-bit words.
  bool has_words = false;
  uint16_t words[WORD_COUNT] = {0};
  // Fields 14.2 to 14.6.
  int64_t remaining_energy_wh = ABSENT;      // 14.2 (fits)
  int64_t charge_total_tenth_ah = ABSENT;    // 14.3 (fits)
  int64_t discharge_total_tenth_ah = ABSENT; // 14.4 (fits)
  int64_t health_tenth_percent = ABSENT;     // 14.5 (matched)
  int64_t cycle_count_guess = ABSENT;        // 14.6 (guess)

  // Field 6.7: total time without grid, 10-minute units (fits, two ticks).
  int64_t off_grid_time_10min = ABSENT;
  // Field 6.8: count of grid-loss events (fits, two events).
  int64_t grid_loss_count = ABSENT;

  // Fields 15.3 and 15.4: pack voltage, two measurements, 0.1 V (fits).
  int64_t pack_voltage_a_tenth_v = ABSENT;
  int64_t pack_voltage_b_tenth_v = ABSENT;
  // Field 15.8: 4096 while charging is held off at a charge limit below 100 %
  // (fits, two episodes).
  int64_t charge_hold_flags = ABSENT;

  // Fields 18.1-18.8 and 19.1-19.8: two copies of one counter set that are
  // parts of one total. Index 0 is entry 1. Per section 6.8, set 18 counts
  // while a time-of-use schedule period of any tier is in effect and set 19
  // when none is (standard mode, or an hour the schedule leaves uncovered).
  int64_t counters_18[COUNTER_COUNT];
  int64_t counters_19[COUNTER_COUNT];

  // Field 22: total running time in 10-minute units (matched).
  int64_t running_time_10min = ABSENT;

  // Fields 23.1-23.10: live readings. Index 0 is entry 1: state of charge,
  // total output W, AC output W, total input W (AC plus DC), DC input W,
  // DC input voltage (0.01 V), battery state, remaining time (0.1 h).
  int64_t live[LIVE_COUNT];

  StatusReport() {
    for (auto &c : this->counters_18)
      c = ABSENT;
    for (auto &c : this->counters_19)
      c = ABSENT;
    for (auto &c : this->live)
      c = ABSENT;
  }
};

// Named positions, to keep the tables in section 6.8 recognisable.
static const size_t REPORT_WORD_TEMPERATURE = 0;         // 0.1 K (matched)
static const size_t REPORT_WORD_TEMPERATURE_2 = 2;       // 0.1 K (fits)
static const size_t REPORT_WORD_CELL_MAX = 4;            // mV (fits)
static const size_t REPORT_WORD_CELL_MIN = 5;            // mV (fits)
static const size_t REPORT_WORD_CURRENT = 15;            // 0.1 A + 30000; above = discharge (fits)
// Entries of each counter set (index = entry - 1).
static const size_t REPORT_COUNTER_ACTIVE_TIME = 0;      // entry 1, 10 min the set was active (fits)
// Entry 2: 10 min with the grid present and the battery below its charge limit (fits).
static const size_t REPORT_COUNTER_BELOW_LIMIT_ON_GRID_TIME = 1;
static const size_t REPORT_COUNTER_AC_INPUT_ENERGY = 2;  // entry 3, Wh (fits)
static const size_t REPORT_COUNTER_AC_OUTPUT_ENERGY = 3; // entry 4, Wh, pass-through included (fits)
static const size_t REPORT_COUNTER_DC_INPUT_ENERGY = 6;  // entry 7, Wh (fits)
static const size_t REPORT_COUNTER_USB_ENERGY = 7;       // entry 8, Wh (guess)
// Entries of the live readings (field 23).
static const size_t REPORT_LIVE_SOC = 0;                 // % (matched)
static const size_t REPORT_LIVE_OUTPUT_POWER = 1;        // W, all ports (matched)
static const size_t REPORT_LIVE_INPUT_POWER = 3;         // W, AC plus DC (matched)
static const size_t REPORT_LIVE_DC_INPUT_POWER = 4;      // W (matched)
static const size_t REPORT_LIVE_DC_INPUT_VOLTAGE = 5;    // 0.01 V (fits)

/// Called once for every non-zero integer in the report that has no
/// established meaning: `path` is the field as written in section 6.8 ("23.9", or "20.3"),
/// or "14.1[7]" for a word of the 14.1 blob.
using UnknownFieldCallback = void (*)(void *context, const char *path, int64_t value);

/// Decode the protobuf message (the bytes after TLV A2's type byte).
/// Returns false if the bytes are not a well-formed protobuf message; unknown
/// fields are skipped, so a longer message from other firmware still decodes.
/// With `on_unknown`, integers without an established meaning are reported.
bool decode_status_report(const uint8_t *data, size_t len, StatusReport *out,
                          UnknownFieldCallback on_unknown = nullptr, void *context = nullptr);

}  // namespace esphome::anker_solix
