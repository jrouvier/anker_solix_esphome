"""Text states decoded from the MCU's telemetry."""

import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC

from . import CONF_ANKER_SOLIX_ID, AnkerSolixComponent

DEPENDENCIES = ["anker_solix"]

TEXT_SENSORS = {
    "working_status": text_sensor.text_sensor_schema(icon="mdi:state-machine"),
    "battery_status": text_sensor.text_sensor_schema(icon="mdi:battery-sync"),
    "serial_number": text_sensor.text_sensor_schema(
        icon="mdi:identifier", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
    ),
    "mcu_version": text_sensor.text_sensor_schema(
        icon="mdi:chip", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
    ),
    "bms_version": text_sensor.text_sensor_schema(
        icon="mdi:chip", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
    ),
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        **{cv.Optional(key): schema for key, schema in TEXT_SENSORS.items()},
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    for key in TEXT_SENSORS:
        if conf := config.get(key):
            sens = await text_sensor.new_text_sensor(conf)
            cg.add(getattr(parent, f"set_{key}_text_sensor")(sens))
