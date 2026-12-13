#include "poll_interval_select.h"

#ifdef USE_SELECT

#include "esphome/core/log.h"

namespace esphome::anker_solix {

static const char *const TAG = "anker_solix.select";

// Seconds for each option, in the order select.py lists them: 5s, 30s, 5m, Off.
static const uint32_t POLL_SECONDS[] = {5, 30, 300, 0};
static const size_t POLL_OPTION_COUNT = sizeof(POLL_SECONDS) / sizeof(POLL_SECONDS[0]);
static const uint8_t DEFAULT_INDEX = 0;  // 5s

void PollIntervalSelect::setup() {
  this->pref_ = this->make_entity_preference<uint8_t>();
  uint8_t index;
  if (!this->pref_.load(&index) || index >= POLL_OPTION_COUNT)
    index = DEFAULT_INDEX;
  this->apply_(index);
}

void PollIntervalSelect::control(size_t index) {
  if (index >= POLL_OPTION_COUNT)
    return;
  const uint8_t stored = (uint8_t) index;
  this->pref_.save(&stored);
  this->apply_(index);
}

void PollIntervalSelect::apply_(size_t index) {
  this->parent_->set_poll_interval(POLL_SECONDS[index]);
  this->publish_state(index);
}

void PollIntervalSelect::dump_config() { LOG_SELECT("", "Anker SOLIX poll interval", this); }

}  // namespace esphome::anker_solix

#endif  // USE_SELECT
