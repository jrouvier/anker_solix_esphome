"""Time-of-day and date/time controls."""

import esphome.codegen as cg
from esphome.components import datetime
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_CONFIG

from . import (
    CONF_ANKER_SOLIX_ID,
    OP_BACKUP,
    OP_DISPLAY,
    TAG_BACKUP,
    TAG_DISPLAY,
    TYPE_INT16,
    TYPE_UINT32,
    AnkerSolixComponent,
    anker_solix_ns,
    setting,
    setup_setting,
)

DEPENDENCIES = ["anker_solix"]

SolixTime = anker_solix_ns.class_("SolixTime", datetime.TimeEntity)
SolixDateTime = anker_solix_ns.class_("SolixDateTime", datetime.DateTimeEntity)


def _time_schema(icon):
    return datetime.time_schema(SolixTime).extend(
        {
            cv.Optional("icon", default=icon): cv.icon,
            cv.Optional(
                "entity_category", default=ENTITY_CATEGORY_CONFIG
            ): cv.entity_category,
        }
    )


def _datetime_schema(icon):
    return datetime.datetime_schema(SolixDateTime).extend(
        {
            cv.Optional("icon", default=icon): cv.icon,
            cv.Optional(
                "entity_category", default=ENTITY_CATEGORY_CONFIG
            ): cv.entity_category,
        }
    )


# Times of day; the device stores minutes from midnight. All four are sent
# together with the clock weekdays and the night switch.
TIMES = {
    "clock_start": (
        _time_schema("mdi:clock-start"),
        setting(OP_DISPLAY, 0xA8, TYPE_INT16, TAG_DISPLAY, 11, 2),
    ),
    "clock_end": (
        _time_schema("mdi:clock-end"),
        setting(OP_DISPLAY, 0xA9, TYPE_INT16, TAG_DISPLAY, 13, 2),
    ),
    "display_night_start": (
        _time_schema("mdi:weather-night"),
        setting(OP_DISPLAY, 0xAE, TYPE_INT16, TAG_DISPLAY, 19, 2),
    ),
    "display_night_end": (
        _time_schema("mdi:weather-sunset-up"),
        setting(OP_DISPLAY, 0xAF, TYPE_INT16, TAG_DISPLAY, 21, 2),
    ),
}

# Planned backup charge window; the device stores Unix times. Command
# argument: 0 = start, 1 = end.
DATETIMES = {
    "backup_start": (
        _datetime_schema("mdi:calendar-start"),
        setting(OP_BACKUP, 0xA7, TYPE_UINT32, TAG_BACKUP, 3, 4, arg=0),
    ),
    "backup_end": (
        _datetime_schema("mdi:calendar-end"),
        setting(OP_BACKUP, 0xA7, TYPE_UINT32, TAG_BACKUP, 7, 4, arg=1),
    ),
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        **{cv.Optional(key): entry[0] for key, entry in TIMES.items()},
        **{cv.Optional(key): entry[0] for key, entry in DATETIMES.items()},
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    for key, (_, definition) in {**TIMES, **DATETIMES}.items():
        if conf := config.get(key):
            var = await datetime.new_datetime(conf)
            await setup_setting(var, parent, definition)
