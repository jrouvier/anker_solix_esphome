"""Text controls."""

import esphome.codegen as cg
from esphome.components import text
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_CONFIG

from . import CONF_ANKER_SOLIX_ID, AnkerSolixComponent, anker_solix_ns

DEPENDENCIES = ["anker_solix"]

CONF_TOU_SCHEDULE = "tou_schedule"

TouScheduleText = anker_solix_ns.class_("TouScheduleText", text.Text)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        # The time-of-use tariff schedule as text: up to six comma-separated
        # slots of "<start hour>-<end hour>=<peak|mid|off>", for example
        #   0-15=off,15-24=peak
        cv.Optional(CONF_TOU_SCHEDULE): text.text_schema(
            TouScheduleText,
            icon="mdi:calendar-clock",
            entity_category=ENTITY_CATEGORY_CONFIG,
            mode="TEXT",
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    if conf := config.get(CONF_TOU_SCHEDULE):
        var = await text.new_text(conf, min_length=0, max_length=80)
        cg.add(var.set_solix_parent(parent))
        cg.add(parent.set_tou_schedule_listener(var))
