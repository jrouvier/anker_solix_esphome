#include "controls.h"

#include "esphome/core/log.h"

#include <cctype>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace esphome::anker_solix {

static const char *const TAG = "anker_solix.control";

// Each entity shows the requested value straight away, provided the command
// could be sent, and is then corrected if need be by the status report that
// follows every setting command.

#ifdef USE_SWITCH
void SolixSwitch::write_state(bool state) {
  if (!this->send_setting_(state ? 1 : 0))
    return;
  this->known_ = true;
  this->publish_state(state);
}

void SolixSwitch::on_setting_value(int32_t value) {
  const bool state = value != 0;
  if (this->known_ && this->state == state)
    return;
  this->known_ = true;
  this->publish_state(state);
}
#endif

#ifdef USE_NUMBER
void SolixNumber::control(float value) {
  if (this->send_setting_((int32_t) lroundf(value * this->multiplier_)))
    this->publish_state(value);
}

void SolixNumber::on_setting_value(int32_t value) {
  const float state = (float) value / this->multiplier_;
  if (this->has_state() && this->state == state)
    return;
  this->publish_state(state);
}
#endif

#ifdef USE_SELECT
void SolixSelect::control(size_t index) {
  if (index >= this->values_.size())
    return;
  if (this->send_setting_(this->values_[index]))
    this->publish_state(index);
}

void SolixSelect::on_setting_value(int32_t value) {
  for (size_t index = 0; index < this->values_.size(); index++) {
    if (this->values_[index] != value)
      continue;
    const auto active = this->active_index();
    if (!active.has_value() || active.value() != index)
      this->publish_state(index);
    return;
  }
  ESP_LOGW(TAG, "Select (command 0x%03X tag 0x%02X): the MCU reports %" PRId32 ", which is not one of the options",
           this->command_opcode_, this->command_tag_, value);
}
#endif

#ifdef USE_DATETIME_TIME
void SolixTime::show_(int32_t minutes) {
  this->hour_ = minutes / 60;
  this->minute_ = minutes % 60;
  this->second_ = 0;
  this->publish_state();
}

void SolixTime::control(const datetime::TimeCall &call) {
  const int32_t hour = call.get_hour().value_or(this->hour_);
  const int32_t minute = call.get_minute().value_or(this->minute_);
  const int32_t minutes = hour * 60 + minute;
  if (minutes < 0 || minutes > 1439)
    return;
  if (this->send_setting_(minutes))
    this->show_(minutes);
}

void SolixTime::on_setting_value(int32_t value) {
  if (value < 0 || value > 1439)
    return;
  if (this->has_state() && this->hour_ * 60 + this->minute_ == value)
    return;
  this->show_(value);
}
#endif

#ifdef USE_DATETIME_DATETIME
void SolixDateTime::show_(time_t timestamp) {
  const ESPTime local = ESPTime::from_epoch_local(timestamp);
  this->year_ = local.year;
  this->month_ = local.month;
  this->day_ = local.day_of_month;
  this->hour_ = local.hour;
  this->minute_ = local.minute;
  this->second_ = local.second;
  this->shown_ = timestamp;
  this->publish_state();
}

void SolixDateTime::control(const datetime::DateTimeCall &call) {
  ESPTime local{};
  local.year = call.get_year().value_or(this->year_);
  local.month = call.get_month().value_or(this->month_);
  local.day_of_month = call.get_day().value_or(this->day_);
  local.hour = call.get_hour().value_or(this->hour_);
  local.minute = call.get_minute().value_or(this->minute_);
  local.second = call.get_second().value_or(this->second_);
  local.recalc_timestamp_local();
  // The device field is an unsigned 32-bit Unix time; 0 and 0xFFFFFFFF are
  // reserved ("not set" and "no fixed end").
  if (local.timestamp <= 0 || local.timestamp >= 0xFFFFFFFFLL) {
    ESP_LOGW(TAG, "Backup charge window: not a usable date and time");
    return;
  }
  if (this->send_setting_((int32_t) (uint32_t) local.timestamp))
    this->show_(local.timestamp);
}

void SolixDateTime::on_setting_value(int32_t value) {
  // 0 = never set, 0xFFFFFFFF (-1 here) = no fixed end: nothing to show.
  const uint32_t timestamp = (uint32_t) value;
  if (timestamp == 0 || timestamp == 0xFFFFFFFF)
    return;
  if (this->has_state() && this->shown_ == (time_t) timestamp)
    return;
  this->show_((time_t) timestamp);
}
#endif

#ifdef USE_TEXT
static const char *tariff_name(uint8_t tariff) {
  switch (tariff) {
    case 1:
      return "peak";
    case 2:
      return "mid";
    case 3:
      return "off";
    default:
      return nullptr;
  }
}

void TouScheduleText::on_tou_schedule(const uint8_t *slots, size_t count) {
  std::string text;
  for (size_t i = 0; i < count; i++) {
    const uint8_t *slot = slots + 3 * i;
    char buf[24];
    const char *name = tariff_name(slot[0]);
    if (name != nullptr) {
      snprintf(buf, sizeof(buf), "%u-%u=%s", slot[1], slot[2], name);
    } else {
      snprintf(buf, sizeof(buf), "%u-%u=%u", slot[1], slot[2], slot[0]);
    }
    if (!text.empty())
      text += ',';
    text += buf;
  }
  if (!this->has_state() || this->state != text)
    this->publish_state(text);
}

void TouScheduleText::control(const std::string &value) {
  // "<start>-<end>=<peak|mid|off|1|2|3>" separated by commas; spaces ignored.
  std::string compact;
  for (char c : value) {
    if (!isspace((unsigned char) c))
      compact += (char) tolower((unsigned char) c);
  }
  std::vector<uint8_t> slots;
  size_t pos = 0;
  while (pos < compact.size()) {
    size_t end = compact.find(',', pos);
    if (end == std::string::npos)
      end = compact.size();
    const std::string item = compact.substr(pos, end - pos);
    pos = end + 1;
    if (item.empty())
      continue;
    unsigned start_hour;
    unsigned end_hour;
    char tariff_text[8];
    if (sscanf(item.c_str(), "%u-%u=%7[a-z0-9]", &start_hour, &end_hour, tariff_text) != 3) {
      ESP_LOGW(TAG, "Time-of-use schedule: cannot read '%s' (expected e.g. 0-15=off)", item.c_str());
      return;
    }
    uint8_t tariff = 0;
    const std::string name = tariff_text;
    if (name == "peak" || name == "1") {
      tariff = 1;
    } else if (name == "mid" || name == "2") {
      tariff = 2;
    } else if (name == "off" || name == "3") {
      tariff = 3;
    }
    if (tariff == 0 || start_hour >= end_hour || end_hour > 24) {
      ESP_LOGW(TAG, "Time-of-use schedule: '%s' is not a valid slot (hours 0-24, tariff peak, mid or off)",
               item.c_str());
      return;
    }
    slots.push_back(tariff);
    slots.push_back((uint8_t) start_hour);
    slots.push_back((uint8_t) end_hour);
  }
  // The text shown is replaced by what the MCU reports back.
  if (this->solix_ != nullptr && this->solix_->set_tou_schedule(slots))
    this->on_tou_schedule(slots.data(), slots.size() / 3);
}
#endif

}  // namespace esphome::anker_solix
