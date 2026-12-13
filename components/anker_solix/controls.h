#pragma once

// Control entities: each sends one setting command to the MCU and shows the
// value the MCU reports back in its status report.

#include "anker_solix.h"
#include "esphome/core/defines.h"

#ifdef USE_SWITCH
#include "esphome/components/switch/switch.h"
#endif
#ifdef USE_NUMBER
#include "esphome/components/number/number.h"
#endif
#ifdef USE_SELECT
#include "esphome/components/select/select.h"
#endif
#ifdef USE_DATETIME_TIME
#include "esphome/components/datetime/time_entity.h"
#endif
#ifdef USE_DATETIME_DATETIME
#include "esphome/components/datetime/datetime_entity.h"
#endif
#ifdef USE_TEXT
#include "esphome/components/text/text.h"
#endif

#include <vector>

namespace esphome::anker_solix {

#ifdef USE_SWITCH
class SolixSwitch : public switch_::Switch, public SettingEntity {
 protected:
  void on_setting_value(int32_t value) override;
  void write_state(bool state) override;
  bool known_{false};
};
#endif

#ifdef USE_NUMBER
class SolixNumber : public number::Number, public SettingEntity {
 public:
  /// Device units per entity unit, e.g. 60 for an entity in minutes whose
  /// setting is stored in seconds.
  void set_multiplier(int32_t multiplier) { this->multiplier_ = multiplier; }

 protected:
  void on_setting_value(int32_t value) override;
  void control(float value) override;
  int32_t multiplier_{1};
};
#endif

#ifdef USE_SELECT
class SolixSelect : public select::Select, public SettingEntity {
 public:
  /// The device value for each option, in option order.
  void set_values(const std::vector<int32_t> &values) { this->values_ = values; }

 protected:
  void on_setting_value(int32_t value) override;
  void control(size_t index) override;
  std::vector<int32_t> values_;
};
#endif

#ifdef USE_DATETIME_TIME
/// A time of day; the device stores minutes from midnight.
class SolixTime : public datetime::TimeEntity, public SettingEntity {
 protected:
  void on_setting_value(int32_t value) override;
  void control(const datetime::TimeCall &call) override;
  void show_(int32_t minutes);
};
#endif

#ifdef USE_DATETIME_DATETIME
/// A date and time; the device stores a Unix time.
class SolixDateTime : public datetime::DateTimeEntity, public SettingEntity {
 protected:
  void on_setting_value(int32_t value) override;
  void control(const datetime::DateTimeCall &call) override;
  void show_(time_t timestamp);
  time_t shown_{0};
};
#endif

#ifdef USE_TEXT
/// The time-of-use schedule as text, e.g. "0-15=off,15-24=peak".
class TouScheduleText : public text::Text, public TouScheduleListener {
 public:
  void set_solix_parent(AnkerSolixComponent *parent) { this->solix_ = parent; }
  void on_tou_schedule(const uint8_t *slots, size_t count) override;

 protected:
  void control(const std::string &value) override;
  AnkerSolixComponent *solix_{nullptr};
};
#endif

}  // namespace esphome::anker_solix
