"""Choice controls, plus the module's own poll-interval setting."""

import esphome.codegen as cg
from esphome.components import select
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_CONFIG

from . import (
    CONF_ANKER_SOLIX_ID,
    OP_AC_SETTINGS,
    OP_DC_SETTINGS,
    OP_DEVICE_SETTINGS,
    OP_DISPLAY,
    OP_TOU,
    TAG_DISPLAY,
    TAG_SETTINGS,
    TAG_TOU,
    TYPE_INT16,
    TYPE_UINT8,
    AnkerSolixComponent,
    anker_solix_ns,
    setting,
    setup_setting,
)

DEPENDENCIES = ["anker_solix"]

CONF_POLL_INTERVAL = "poll_interval"

# Option label -> seconds between status requests (0 = polling off). The first
# entry is the default. Keep in step with POLL_SECONDS in poll_interval_select.cpp.
POLL_OPTIONS = {"5s": 5, "30s": 30, "5m": 300, "Off": 0}

PollIntervalSelect = anker_solix_ns.class_(
    "PollIntervalSelect", select.Select, cg.Component
)

SolixSelect = anker_solix_ns.class_("SolixSelect", select.Select)


def _config_select(icon):
    return select.select_schema(
        SolixSelect, icon=icon, entity_category=ENTITY_CATEGORY_CONFIG
    )


# key: (schema, setting, {option label: device value})
SELECTS = {
    # Upper and lower charge limits. The device takes them as a pair; the
    # component fills in the one that is not being changed.
    "max_soc": (
        _config_select("mdi:battery-arrow-up"),
        setting(OP_DEVICE_SETTINGS, 0xAA, TYPE_UINT8, TAG_SETTINGS, 23, 1),
        {"80%": 80, "85%": 85, "90%": 90, "95%": 95, "100%": 100},
    ),
    "min_soc": (
        _config_select("mdi:battery-arrow-down"),
        setting(OP_DEVICE_SETTINGS, 0xAB, TYPE_UINT8, TAG_SETTINGS, 24, 1),
        {"1%": 1, "5%": 5, "10%": 10, "15%": 15, "20%": 20},
    ),
    # Smart = the output switches itself off at very low load.
    "ac_output_mode": (
        _config_select("mdi:power-socket"),
        setting(OP_AC_SETTINGS, 0xA6, TYPE_UINT8, TAG_SETTINGS, 7, 1),
        {"Normal": 0, "Smart": 1},
    ),
    "dc_output_mode": (
        _config_select("mdi:car-battery"),
        setting(OP_DC_SETTINGS, 0xA4, TYPE_UINT8, TAG_SETTINGS, 12, 1),
        {"Normal": 0, "Smart": 1},
    ),
    "display_brightness": (
        _config_select("mdi:brightness-6"),
        setting(OP_DEVICE_SETTINGS, 0xA3, TYPE_UINT8, TAG_SETTINGS, 17, 1),
        {"Low": 1, "Medium": 2, "High": 3},
    ),
    # Seconds on the device.
    "display_timeout": (
        _config_select("mdi:monitor-off"),
        setting(OP_DEVICE_SETTINGS, 0xA4, TYPE_INT16, TAG_SETTINGS, 15, 2),
        {"Never": 0, "10s": 10, "20s": 20, "30s": 30, "1m": 60, "5m": 300, "30m": 1800},
    ),
    # Minutes on the device: how long the idle power station stays on.
    "device_timeout": (
        _config_select("mdi:power-sleep"),
        setting(OP_DEVICE_SETTINGS, 0xA6, TYPE_INT16, TAG_SETTINGS, 13, 2),
        {
            "Never": 0,
            "30m": 30,
            "1h": 60,
            "2h": 120,
            "4h": 240,
            "6h": 360,
            "12h": 720,
            "24h": 1440,
        },
    ),
}

SELECTS.update(
    {
        "display_language": (
            _config_select("mdi:translate"),
            setting(OP_DEVICE_SETTINGS, 0xA9, TYPE_UINT8, TAG_SETTINGS, 25, 1),
            {"English": 0, "Chinese": 1, "French": 2, "German": 3, "Japanese": 4},
        ),
        # Standard = plain backup; Time-of-Use follows the tariff schedule.
        "usage_mode": (
            _config_select("mdi:home-battery"),
            setting(OP_TOU, 0xA2, TYPE_UINT8, TAG_TOU, 1, 1),
            {"Standard": 0, "Time-of-Use": 1},
        ),
        # Built-in display themes: the low three bits of the theme byte.
        "display_theme": (
            _config_select("mdi:palette"),
            setting(OP_DISPLAY, 0xA2, TYPE_UINT8, TAG_DISPLAY, 0, 1, mask=0x07, shift=0),
            {"Theme 1": 0, "Theme 2": 1, "Theme 3": 2},
        ),
        "clock_format": (
            _config_select("mdi:clock-digital"),
            setting(OP_DISPLAY, 0xA7, TYPE_UINT8, TAG_DISPLAY, 10, 1),
            {"12h": 0, "24h": 1},
        ),
        # Brightness of the clock screen, by day and during the night window.
        "clock_brightness": (
            _config_select("mdi:brightness-5"),
            setting(OP_DISPLAY, 0xAC, TYPE_UINT8, TAG_DISPLAY, 17, 1),
            {"5%": 0, "20%": 1},
        ),
        "clock_night_brightness": (
            _config_select("mdi:brightness-3"),
            setting(OP_DISPLAY, 0xAD, TYPE_UINT8, TAG_DISPLAY, 18, 1),
            {"5%": 0, "20%": 1},
        ),
    }
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        **{cv.Optional(key): entry[0] for key, entry in SELECTS.items()},
        # How often the MCU is asked for status. The choice made in Home
        # Assistant is kept across restarts and overrides the anker_solix
        # component's own poll_interval.
        cv.Optional(CONF_POLL_INTERVAL): select.select_schema(
            PollIntervalSelect,
            icon="mdi:timer-sync-outline",
            entity_category=ENTITY_CATEGORY_CONFIG,
        ).extend(cv.COMPONENT_SCHEMA),
    }
)


async def to_code(config):
    if conf := config.get(CONF_POLL_INTERVAL):
        var = await select.new_select(conf, options=list(POLL_OPTIONS))
        await cg.register_component(var, conf)
        await cg.register_parented(var, config[CONF_ANKER_SOLIX_ID])

    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    for key, (_, definition, options) in SELECTS.items():
        if conf := config.get(key):
            var = await select.new_select(conf, options=list(options))
            cg.add(var.set_values(list(options.values())))
            await setup_setting(var, parent, definition)
