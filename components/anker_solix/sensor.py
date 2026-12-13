"""Numeric sensors decoded from the MCU's telemetry (function 0x0F, opcode 0x421)."""

import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import (
    DEVICE_CLASS_BATTERY,
    DEVICE_CLASS_CURRENT,
    DEVICE_CLASS_ENERGY,
    DEVICE_CLASS_ENERGY_STORAGE,
    DEVICE_CLASS_VOLTAGE,
    DEVICE_CLASS_DURATION,
    DEVICE_CLASS_POWER,
    DEVICE_CLASS_TEMPERATURE,
    ENTITY_CATEGORY_DIAGNOSTIC,
    STATE_CLASS_MEASUREMENT,
    STATE_CLASS_TOTAL_INCREASING,
    UNIT_AMPERE,
    UNIT_CELSIUS,
    UNIT_HOUR,
    UNIT_PERCENT,
    UNIT_VOLT,
    UNIT_WATT,
    UNIT_WATT_HOURS,
)

from . import CONF_ANKER_SOLIX_ID, AnkerSolixComponent

DEPENDENCIES = ["anker_solix"]


def _power(**kwargs):
    return sensor.sensor_schema(
        unit_of_measurement=UNIT_WATT,
        device_class=DEVICE_CLASS_POWER,
        state_class=STATE_CLASS_MEASUREMENT,
        accuracy_decimals=0,
        **kwargs,
    )


def _percent(**kwargs):
    return sensor.sensor_schema(
        unit_of_measurement=UNIT_PERCENT,
        state_class=STATE_CLASS_MEASUREMENT,
        accuracy_decimals=0,
        **kwargs,
    )


SENSORS = {
    "battery_soc": _percent(device_class=DEVICE_CLASS_BATTERY),
    "battery_soh": _percent(
        icon="mdi:battery-heart-variant", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
    ),
    "temperature": sensor.sensor_schema(
        unit_of_measurement=UNIT_CELSIUS,
        device_class=DEVICE_CLASS_TEMPERATURE,
        state_class=STATE_CLASS_MEASUREMENT,
        accuracy_decimals=0,
    ),
    "output_power": _power(),
    "ac_output_power": _power(),
    "dc_output_power": _power(),
    "ac_input_power": _power(),
    "dc_input_power": _power(),
    "usbc_1_power": _power(),
    "usbc_2_power": _power(),
    "usbc_3_power": _power(),
    "usba_1_power": _power(),
    "remaining_time": sensor.sensor_schema(
        unit_of_measurement=UNIT_HOUR,
        device_class=DEVICE_CLASS_DURATION,
        state_class=STATE_CLASS_MEASUREMENT,
        accuracy_decimals=1,
    ),
    "ac_input_limit": _power(entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    "max_soc": _percent(
        icon="mdi:battery-arrow-up", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
    ),
    "min_soc": _percent(
        icon="mdi:battery-arrow-down", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
    ),
    "error_code": sensor.sensor_schema(
        icon="mdi:alert-circle-outline",
        accuracy_decimals=0,
        entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
    ),
}


def _voltage(decimals, **kwargs):
    return sensor.sensor_schema(
        unit_of_measurement=UNIT_VOLT,
        device_class=DEVICE_CLASS_VOLTAGE,
        state_class=STATE_CLASS_MEASUREMENT,
        accuracy_decimals=decimals,
        **kwargs,
    )


def _counter(unit, diagnostic=True, **kwargs):
    if diagnostic:
        kwargs["entity_category"] = ENTITY_CATEGORY_DIAGNOSTIC
    return sensor.sensor_schema(
        unit_of_measurement=unit,
        state_class=STATE_CLASS_TOTAL_INCREASING,
        **kwargs,
    )


# From the MCU's 0x401 status report (protobuf, every 10 s while it is awake).
# See section 6.8 of docs/esp32_mcu_interface.md for how sure each meaning is.
SENSORS.update(
    {
        # Remaining energy; moves in steps of 2 Wh.
        "remaining_energy": sensor.sensor_schema(
            unit_of_measurement=UNIT_WATT_HOURS,
            device_class=DEVICE_CLASS_ENERGY_STORAGE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=0,
        ),
        "battery_voltage": _voltage(1),
        # Positive while charging, negative while discharging.
        "battery_current": sensor.sensor_schema(
            unit_of_measurement=UNIT_AMPERE,
            device_class=DEVICE_CLASS_CURRENT,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
        ),
        # Derived: pack voltage times battery current. Positive while charging.
        "battery_power": _power(),
        "cell_voltage_max": _voltage(3, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
        "cell_voltage_min": _voltage(3, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
        # Derived: highest minus lowest cell voltage.
        "cell_voltage_delta": sensor.sensor_schema(
            unit_of_measurement="mV",
            device_class=DEVICE_CLASS_VOLTAGE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=0,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        # A second temperature that rises under charge or load.
        "temperature_2": sensor.sensor_schema(
            unit_of_measurement=UNIT_CELSIUS,
            device_class=DEVICE_CLASS_TEMPERATURE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        # Cumulative battery charge and discharge.
        "charge_counter": _counter("Ah", accuracy_decimals=1, icon="mdi:counter"),
        "discharge_counter": _counter("Ah", accuracy_decimals=1, icon="mdi:counter"),
        # Lifetime AC energy: the sum of the report's two counter sets (one
        # counts inside time-of-use schedule periods, the other outside them).
        # Output includes pass-through from the wall, so it is not battery
        # throughput.
        "ac_input_energy": _counter(
            UNIT_WATT_HOURS,
            diagnostic=False,
            accuracy_decimals=0,
            device_class=DEVICE_CLASS_ENERGY,
        ),
        "ac_output_energy": _counter(
            UNIT_WATT_HOURS,
            diagnostic=False,
            accuracy_decimals=0,
            device_class=DEVICE_CLASS_ENERGY,
        ),
        # Lifetime DC/solar input energy, again the sum of both sets.
        "dc_input_energy": _counter(
            UNIT_WATT_HOURS,
            diagnostic=False,
            accuracy_decimals=0,
            device_class=DEVICE_CLASS_ENERGY,
        ),
        # DC/solar input voltage. Shows before any power is drawn, so a
        # non-zero value means a source is connected; about 0.4 V with none.
        "dc_input_voltage": _voltage(2),
        # Times the AC cord was unplugged or the grid failed.
        "grid_loss_count": _counter(
            "", accuracy_decimals=0, icon="mdi:transmission-tower-off"
        ),
        # Total time the unit has been running.
        "running_time": _counter(
            UNIT_HOUR, accuracy_decimals=1, device_class=DEVICE_CLASS_DURATION
        ),
        # Derived: running time minus the time without grid.
        "grid_connected_time": _counter(
            UNIT_HOUR, accuracy_decimals=1, device_class=DEVICE_CLASS_DURATION
        ),
        # Total time with the AC cord unplugged (field 6.7 of the report).
        "off_grid_time": _counter(
            UNIT_HOUR, accuracy_decimals=1, device_class=DEVICE_CLASS_DURATION
        ),
    }
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ANKER_SOLIX_ID): cv.use_id(AnkerSolixComponent),
        **{cv.Optional(key): schema for key, schema in SENSORS.items()},
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ANKER_SOLIX_ID])
    for key in SENSORS:
        if conf := config.get(key):
            sens = await sensor.new_sensor(conf)
            cg.add(getattr(parent, f"set_{key}_sensor")(sens))
