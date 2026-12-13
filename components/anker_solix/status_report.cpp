#include "status_report.h"

#include <cstdio>
#include <cstring>

namespace esphome::anker_solix {

namespace {

// Minimal Protocol Buffers reader: just enough to walk fields.
enum WireType : uint8_t { WIRE_VARINT = 0, WIRE_FIXED64 = 1, WIRE_BYTES = 2, WIRE_FIXED32 = 5 };

struct Field {
  uint32_t number;
  uint8_t wire_type;
  uint64_t value;        // varint and fixed types
  const uint8_t *bytes;  // length-delimited
  size_t size;
};

class Reader {
 public:
  Reader(const uint8_t *data, size_t len) : pos_(data), end_(data + len) {}

  bool at_end() const { return this->pos_ >= this->end_; }

  /// Reads the next field. Returns false on malformed input.
  bool next(Field *field) {
    uint64_t key;
    if (!this->varint_(&key))
      return false;
    field->number = (uint32_t) (key >> 3);
    field->wire_type = (uint8_t) (key & 0x07);
    field->value = 0;
    field->bytes = nullptr;
    field->size = 0;
    if (field->number == 0)
      return false;
    switch (field->wire_type) {
      case WIRE_VARINT:
        return this->varint_(&field->value);
      case WIRE_FIXED64:
        return this->fixed_(8, &field->value);
      case WIRE_FIXED32:
        return this->fixed_(4, &field->value);
      case WIRE_BYTES: {
        uint64_t size;
        if (!this->varint_(&size) || size > (uint64_t) (this->end_ - this->pos_))
          return false;
        field->bytes = this->pos_;
        field->size = (size_t) size;
        this->pos_ += size;
        return true;
      }
      default:
        return false;  // groups and reserved wire types
    }
  }

 protected:
  bool varint_(uint64_t *out) {
    uint64_t result = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
      if (this->pos_ >= this->end_)
        return false;
      const uint8_t byte = *this->pos_++;
      result |= (uint64_t) (byte & 0x7F) << shift;
      if ((byte & 0x80) == 0) {
        *out = result;
        return true;
      }
    }
    return false;
  }

  bool fixed_(size_t width, uint64_t *out) {
    if ((size_t) (this->end_ - this->pos_) < width)
      return false;
    uint64_t result = 0;
    for (size_t i = 0; i < width; i++)
      result |= (uint64_t) this->pos_[i] << (8 * i);
    this->pos_ += width;
    *out = result;
    return true;
  }

  const uint8_t *pos_;
  const uint8_t *end_;
};

// Where integers without an established meaning are sent.
struct Unknowns {
  UnknownFieldCallback callback;
  void *context;

  // Zero values are not reported: most unknown fields are constant zeros.
  void field(uint32_t parent, uint32_t number, int64_t value) const {
    if (this->callback == nullptr || value == 0)
      return;
    char path[24];
    if (parent == 0) {
      snprintf(path, sizeof(path), "%u", (unsigned) number);
    } else {
      snprintf(path, sizeof(path), "%u.%u", (unsigned) parent, (unsigned) number);
    }
    this->callback(this->context, path, value);
  }

  void word(uint32_t parent, uint32_t number, size_t index, int64_t value) const {
    if (this->callback == nullptr || value == 0)
      return;
    char path[32];
    snprintf(path, sizeof(path), "%u.%u[%u]", (unsigned) parent, (unsigned) number, (unsigned) index);
    this->callback(this->context, path, value);
  }
};

// A nested message of plain varints. Entries 1..count are stored in `out`;
// those whose bit is not set in `known` (bit 0 = entry 1), and any entry
// beyond `count`, are reported as unknown.
bool read_varint_set(const Field &parent, int64_t *out, size_t count, uint32_t known, const Unknowns &unknowns) {
  Reader reader(parent.bytes, parent.size);
  Field field;
  while (!reader.at_end()) {
    if (!reader.next(&field))
      return false;
    if (field.wire_type != WIRE_VARINT)
      continue;
    const bool stored = field.number >= 1 && field.number <= count;
    if (stored)
      out[field.number - 1] = (int64_t) field.value;
    if (!stored || field.number > 32 || (known & (1u << (field.number - 1))) == 0)
      unknowns.field(parent.number, field.number, (int64_t) field.value);
  }
  return true;
}

// Words of the 14.1 blob with an established meaning (section 6.8): 0 and 2
// temperatures, 3 battery state, 4 and 5 cell voltages, 15 current.
const uint32_t KNOWN_WORDS = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 15);

bool read_battery(const Field &parent, StatusReport *out, const Unknowns &unknowns) {
  Reader reader(parent.bytes, parent.size);
  Field field;
  while (!reader.at_end()) {
    if (!reader.next(&field))
      return false;
    if (field.number == 1 && field.wire_type == WIRE_BYTES) {
      if (field.size == StatusReport::WORD_COUNT * 2) {
        for (size_t i = 0; i < StatusReport::WORD_COUNT; i++) {
          out->words[i] = (uint16_t) (field.bytes[2 * i] | (field.bytes[2 * i + 1] << 8));
          if ((KNOWN_WORDS & (1u << i)) == 0)
            unknowns.word(parent.number, field.number, i, out->words[i]);
        }
        out->has_words = true;
      }
    } else if (field.wire_type == WIRE_VARINT) {
      const int64_t value = (int64_t) field.value;
      switch (field.number) {
        case 2:
          out->remaining_energy_wh = value;
          break;
        case 3:
          out->charge_total_tenth_ah = value;
          break;
        case 4:
          out->discharge_total_tenth_ah = value;
          break;
        case 5:
          out->health_tenth_percent = value;
          break;
        case 6:
          // Only a guess at its meaning, so it is reported as unknown too.
          out->cycle_count_guess = value;
          unknowns.field(parent.number, field.number, value);
          break;
        default:
          unknowns.field(parent.number, field.number, value);
          break;
      }
    }
  }
  return true;
}

// A nested message nothing is known about: report every varint in it. Bytes
// that are not a message (text, for instance) are ignored.
void report_unknown_message(const Field &parent, const Unknowns &unknowns) {
  if (unknowns.callback == nullptr)
    return;
  // First make sure the whole thing parses, so text is not half-reported.
  {
    Reader check(parent.bytes, parent.size);
    Field field;
    while (!check.at_end()) {
      if (!check.next(&field))
        return;
    }
  }
  Reader reader(parent.bytes, parent.size);
  Field field;
  while (!reader.at_end() && reader.next(&field)) {
    if (field.wire_type == WIRE_VARINT)
      unknowns.field(parent.number, field.number, (int64_t) field.value);
  }
}

}  // namespace

// Entries with an established meaning, as bit masks (bit 0 = entry 1).
// 6: 7 is the time without grid, 8 the count of grid-loss events.
const uint32_t KNOWN_6 = (1u << 6) | (1u << 7);
// 15: 3 and 4 are the pack voltage, 8 the charge-held-off flag.
const uint32_t KNOWN_15 = (1u << 2) | (1u << 3) | (1u << 7);
// 18 and 19 (same layout): 1 is the time the set was active, 3 AC input
// energy, 4 AC output energy and 7 DC input energy; 2 is the time with the
// grid present and the battery below its charge limit; 5 is a time counter of
// unresolved meaning, 6 never moved and 8 (USB energy) is a guess.
// Every entry is logged, including the ones with a meaning, until the whole
// set is decoded with confidence.
const uint32_t KNOWN_COUNTERS = 0;
// 23: state of charge, four powers, DC input voltage, battery state,
// remaining time.
const uint32_t KNOWN_LIVE = 0xFF;

bool decode_status_report(const uint8_t *data, size_t len, StatusReport *out, UnknownFieldCallback on_unknown,
                          void *context) {
  const Unknowns unknowns{on_unknown, context};
  Reader reader(data, len);
  Field field;
  while (!reader.at_end()) {
    if (!reader.next(&field))
      return false;

    if (field.wire_type == WIRE_VARINT) {
      if (field.number == 22) {
        out->running_time_10min = (int64_t) field.value;
      } else {
        unknowns.field(0, field.number, (int64_t) field.value);
      }
      continue;
    }
    if (field.wire_type != WIRE_BYTES)
      continue;

    switch (field.number) {
      case 1: {
        const size_t size = field.size < sizeof(out->product) - 1 ? field.size : sizeof(out->product) - 1;
        memcpy(out->product, field.bytes, size);
        out->product[size] = '\0';
        break;
      }
      case 14:
        if (!read_battery(field, out, unknowns))
          return false;
        break;
      case 6: {
        int64_t values[8];
        for (auto &v : values)
          v = StatusReport::ABSENT;
        if (!read_varint_set(field, values, 8, KNOWN_6, unknowns))
          return false;
        out->off_grid_time_10min = values[6];
        out->grid_loss_count = values[7];
        break;
      }
      case 15: {
        int64_t values[8];
        for (auto &v : values)
          v = StatusReport::ABSENT;
        if (!read_varint_set(field, values, 8, KNOWN_15, unknowns))
          return false;
        out->pack_voltage_a_tenth_v = values[2];
        out->pack_voltage_b_tenth_v = values[3];
        out->charge_hold_flags = values[7];
        break;
      }
      case 18:
        if (!read_varint_set(field, out->counters_18, StatusReport::COUNTER_COUNT, KNOWN_COUNTERS, unknowns))
          return false;
        break;
      case 19:
        if (!read_varint_set(field, out->counters_19, StatusReport::COUNTER_COUNT, KNOWN_COUNTERS, unknowns))
          return false;
        break;
      case 23:
        if (!read_varint_set(field, out->live, StatusReport::LIVE_COUNT, KNOWN_LIVE, unknowns))
          return false;
        break;
      default:
        report_unknown_message(field, unknowns);
        break;
    }
  }
  return true;
}

}  // namespace esphome::anker_solix
