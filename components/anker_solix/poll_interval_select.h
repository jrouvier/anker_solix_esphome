#pragma once

#include "esphome/core/defines.h"

#ifdef USE_SELECT

#include "anker_solix.h"
#include "esphome/components/select/select.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"

namespace esphome::anker_solix {

/// How often the MCU is asked for status: 5s, 30s, 5m or Off. Chosen from
/// Home Assistant and kept across restarts.
class PollIntervalSelect : public select::Select, public Component, public Parented<AnkerSolixComponent> {
 public:
  void setup() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void control(size_t index) override;
  void apply_(size_t index);

  ESPPreferenceObject pref_;
};

}  // namespace esphome::anker_solix

#endif  // USE_SELECT
