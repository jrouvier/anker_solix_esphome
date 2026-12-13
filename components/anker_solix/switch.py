"""On/off controls."""

import esphome.codegen as cg
from esphome.components import switch
import esphome.config_validation as cv
from esphome.const import DEVICE_CLASS_OUTLET, ENTITY_CATEGORY_CONFIG

from . import (
    CONF_ANKER_SOLIX_ID,
    OP_AC_SETTINGS,
    OP_BACKUP,
    OP_DC_SETTINGS,
    OP_DEVICE_SETTINGS,
    OP_DISPLAY,
    TAG_BACKUP,
    TAG_DISPLAY,
    TAG_SETTINGS,
    TYPE_UINT8,
    AnkerSolixComponent,
    anker_solix_ns,
    setting,
    setup_setting,
)

DEPENDENCIES = ["anker_solix"]

SolixSwitch = anker_solix_ns.class_("SolixSwitch", switch.Switch)

# key: (schema, setting)
SWITCHES = {
    "ac_output": (
        switch.switch_schema(SolixSwitch, device_class=DEVICE_CLASS_OUTLET),
        setting(OP_AC_SETTINGS, 0xA2, TYPE_UINT8, 0xA7, 0, 1),
    ),
    "dc_output": (
        switch.switch_schema(SolixSwitch, icon="mdi:car-battery"),
        setting(OP_DC_SETTINGS, 0xA2, TYPE_UINT8, 0xB2, 0, 1),
    ),
    "ac_fast_charge": (
        switch.switch_schema(
            SolixSwitch, icon="mdi:battery-charging-high", entity_category=ENTITY_CATEGORY_CONFIG
        ),
        setting(OP_AC_SETTINGS, 0xA7, TYPE_UINT8, TAG_SETTINGS, 20, 1),
    ),
    "display": (
        switch.switch_schema(
            SolixSwitch, icon="mdi:monitor", entity_category=ENTITY_CATEGORY_CONFIG
        ),
        setting(OP_DEVICE_SETTINGS, 0xA2, TYPE_UINT8, TAG_SETTINGS, 21, 1),
    ),
    "port_memory": (
        switch.switch_schema(
            SolixSwitch, icon="mdi:memory", entity_category=ENTITY_CATEGORY_CONFIG
        ),
        setting(OP_DEVICE_SETTINGS, 0xA8, TYPE_UINT8, TAG_SETTINGS, 22, 1),
    ),
}


def _config_switch(icon):
    return switch.switch_schema(
        SolixSwitch, icon=icon, entity_category=ENTITY_CATEGORY_CONFIG
    )


SWITCHES.update(
    {
        # Backup charge options (command argument: 0 = backup charge, 1 = storm guard).
        "backup_charge": (
            _config_switch("mdi:battery-clock"),
            setting(OP_BACKUP, 0xA5, TYPE_UINT8, TAG_BACKUP, 1, 1, arg=0),
        ),
        "storm_guard": (
            _config_switch("mdi:weather-lightning"),
            setting(OP_BACKUP, 0xA5, TYPE_UINT8, TAG_BACKUP, 2, 1, arg=1),
        ),
        # Clock screensaver on/off: the top bit of the theme byte.
        "clock_screensaver": (
            _config_switch("mdi:clock-outline"),
            setting(OP_DISPLAY, 0xA2, TYPE_UINT8, TAG_DISPLAY, 0, 1, mask=0x80, shift=7),
        ),
        # Separate night-time brightness window.
        "display_night_mode": (
            _config_switch("mdi:weather-night"),
            setting(OP_DISPLAY, 0xAB, TYPE_UINT8, TAG_DISPLAY, 16, 1),
        ),
    }
)

# Days on which the clock is shown: one bit each, Monday = bit 0.
for _bit, _day in enumerate(
    ("monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday")
):
    SWITCHES[f"clock_{_day}"] = (
        _config_switch("mdi:calendar-week"),
        setting(
            OP_DISPLAY, 0xAA, TYPE_UINT8, TAG_DISPLAY, 15, 1, mask=1 << _bit, shift=_bit
        ),
    )

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        **{cv.Optional(key): schema for key, (schema, _) in SWITCHES.items()},
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    for key, (_, definition) in SWITCHES.items():
        if conf := config.get(key):
            var = await switch.new_switch(conf)
            await setup_setting(var, parent, definition)
