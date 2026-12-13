"""On/off states decoded from the MCU's telemetry, plus the MCU-awake line."""

import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import (
    DEVICE_CLASS_PLUG,
    DEVICE_CLASS_POWER,
    DEVICE_CLASS_RUNNING,
    ENTITY_CATEGORY_DIAGNOSTIC,
)

from . import CONF_ANKER_SOLIX_ID, AnkerSolixComponent

DEPENDENCIES = ["anker_solix"]

BINARY_SENSORS = {
    "ac_output": binary_sensor.binary_sensor_schema(device_class=DEVICE_CLASS_POWER),
    "dc_output": binary_sensor.binary_sensor_schema(device_class=DEVICE_CLASS_POWER),
    "ac_input_connected": binary_sensor.binary_sensor_schema(
        device_class=DEVICE_CLASS_PLUG
    ),
    # The GPIO4 line itself, not a telemetry field.
    "mcu_awake": binary_sensor.binary_sensor_schema(
        device_class=DEVICE_CLASS_RUNNING, entity_category=ENTITY_CATEGORY_DIAGNOSTIC
    ),
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        **{cv.Optional(key): schema for key, schema in BINARY_SENSORS.items()},
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    for key in BINARY_SENSORS:
        if conf := config.get(key):
            sens = await binary_sensor.new_binary_sensor(conf)
            cg.add(getattr(parent, f"set_{key}_binary_sensor")(sens))
