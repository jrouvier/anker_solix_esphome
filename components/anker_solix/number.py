"""Numeric controls."""

import esphome.codegen as cg
from esphome.components import number
import esphome.config_validation as cv
from esphome.const import (
    DEVICE_CLASS_BATTERY,
    DEVICE_CLASS_POWER,
    ENTITY_CATEGORY_CONFIG,
    UNIT_MINUTE,
    UNIT_PERCENT,
    UNIT_WATT,
)

from . import (
    CONF_ANKER_SOLIX_ID,
    OP_AC_SETTINGS,
    OP_DC_SETTINGS,
    OP_TOU,
    TAG_SETTINGS,
    TAG_TOU,
    TYPE_INT16,
    TYPE_UINT8,
    TYPE_UINT32,
    AnkerSolixComponent,
    anker_solix_ns,
    setting,
    setup_setting,
)

DEPENDENCIES = ["anker_solix"]

SolixNumber = anker_solix_ns.class_("SolixNumber", number.Number)


def _timeout_schema():
    return number.number_schema(
        SolixNumber,
        unit_of_measurement=UNIT_MINUTE,
        icon="mdi:timer-off-outline",
        entity_category=ENTITY_CATEGORY_CONFIG,
    )


# key: (schema, setting, min, max, step, device units per entity unit)
NUMBERS = {
    # AC charging power limit in watts.
    "ac_charge_limit": (
        number.number_schema(
            SolixNumber,
            unit_of_measurement=UNIT_WATT,
            device_class=DEVICE_CLASS_POWER,
            entity_category=ENTITY_CATEGORY_CONFIG,
        ),
        setting(OP_AC_SETTINGS, 0xA4, TYPE_INT16, TAG_SETTINGS, 4, 2),
        100,
        1200,
        100,
        1,
    ),
    # Output auto-off timers: minutes in the entity, seconds on the device
    # (0 to 86400 in steps of 300). 0 disables the timer.
    "ac_output_timeout": (
        _timeout_schema(),
        setting(OP_AC_SETTINGS, 0xA3, TYPE_UINT32, TAG_SETTINGS, 0, 4),
        0,
        1440,
        5,
        60,
    ),
    "dc_output_timeout": (
        _timeout_schema(),
        setting(OP_DC_SETTINGS, 0xA3, TYPE_UINT32, TAG_SETTINGS, 8, 4),
        0,
        1440,
        5,
        60,
    ),
}

# Charge level held back in time-of-use mode. The device expects it to lie
# between the discharge limit + 5 and the charge limit.
NUMBERS["backup_reserve"] = (
    number.number_schema(
        SolixNumber,
        unit_of_measurement=UNIT_PERCENT,
        device_class=DEVICE_CLASS_BATTERY,
        entity_category=ENTITY_CATEGORY_CONFIG,
    ),
    setting(OP_TOU, 0xA5, TYPE_UINT8, TAG_TOU, 2, 1),
    5,
    100,
    1,
    1,
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        **{cv.Optional(key): entry[0] for key, entry in NUMBERS.items()},
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    for key, (_, definition, min_value, max_value, step, multiplier) in NUMBERS.items():
        if conf := config.get(key):
            var = await number.new_number(
                conf, min_value=min_value, max_value=max_value, step=step
            )
            cg.add(var.set_multiplier(multiplier))
            await setup_setting(var, parent, definition)
