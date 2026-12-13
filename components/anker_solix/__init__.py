"""Anker SOLIX C1000 Gen 2 Wi-Fi module replacement: MCU link.

Drives the three GPIO lines the way the main MCU expects, logs every frame in
both directions, announces the module, answers the MCU's boot queries and its
30 s connectivity poll, polls the MCU for status and decodes the reports into
sensors. Controls are in switch.py, number.py, select.py, datetime.py and
text.py; read-only entities in sensor.py, binary_sensor.py and text_sensor.py.

Written from the behavioural description in docs/esp32_mcu_interface.md only.
"""

import esphome.codegen as cg
from esphome.components import uart
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome import pins

CODEOWNERS = ["@jrouvier"]
DEPENDENCIES = ["uart", "esp32"]

CONF_WAKE_PIN = "wake_pin"
CONF_AWAKE_PIN = "awake_pin"
CONF_HEARTBEAT_PIN = "heartbeat_pin"
CONF_HEARTBEAT_INTERVAL = "heartbeat_interval"
CONF_MODULE_VERSION = "module_version"
CONF_HARDWARE_VERSION = "hardware_version"
CONF_LISTEN_ONLY = "listen_only"
CONF_ANNOUNCE_DELAY = "announce_delay"
CONF_POLL_INTERVAL = "poll_interval"
CONF_ANKER_SOLIX_ID = "anker_solix_id"

anker_solix_ns = cg.esphome_ns.namespace("anker_solix")

# Setting commands (function 0x0F) and value type bytes, shared by the control
# platforms. Field layout from the A1763 maps in the anker-solix-api project.
OP_BACKUP = 0x05E
OP_TOU = 0x090
OP_DISPLAY = 0x091
OP_AC_SETTINGS = 0x101
OP_DC_SETTINGS = 0x102
OP_DEVICE_SETTINGS = 0x103
TYPE_UINT8 = 0x01
TYPE_INT16 = 0x02
TYPE_UINT32 = 0x03
# Records in the status report: device settings, time-of-use, display/clock.
TAG_SETTINGS = 0xA4
TAG_TOU = 0xD9
TAG_DISPLAY = 0xDA
# The backup state that follows the schedule inside 0xD9; the component hands
# it out as a record of its own (TAG_STATUS_BACKUP in anker_solix.h).
TAG_BACKUP = 0x01


def setting(
    opcode,
    tag,
    value_type,
    state_tag,
    state_offset,
    state_width,
    *,
    arg=0,
    mask=None,
    shift=0,
):
    """Describe one setting: how to change it and where its value is reported.

    arg: extra command argument (see AnkerSolixComponent::send_setting).
    mask/shift: the setting is only these bits of the reported value.
    """
    return {
        "command": (opcode, tag, value_type, arg),
        "state": (state_tag, state_offset, state_width),
        "mask": None if mask is None else (mask, shift),
    }


async def setup_setting(var, parent, definition):
    cg.add(var.set_solix_parent(parent))
    cg.add(var.set_command(*definition["command"]))
    cg.add(var.set_state_source(*definition["state"]))
    if definition["mask"] is not None:
        cg.add(var.set_state_mask(*definition["mask"]))
    cg.add(parent.register_setting(var))


AnkerSolixComponent = anker_solix_ns.class_(
    "AnkerSolixComponent", cg.Component, uart.UARTDevice
)

CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(AnkerSolixComponent),
            cv.Required(CONF_WAKE_PIN): pins.gpio_output_pin_schema,
            cv.Required(CONF_AWAKE_PIN): pins.gpio_input_pin_schema,
            cv.Required(CONF_HEARTBEAT_PIN): pins.gpio_output_pin_schema,
            cv.Optional(
                CONF_HEARTBEAT_INTERVAL, default="10s"
            ): cv.positive_time_period_milliseconds,
            # What the module tells the MCU about itself (opcode 0x1F). The
            # defaults are the values the factory module firmware reports.
            cv.Optional(CONF_MODULE_VERSION, default="0.2.9.6"): cv.All(
                cv.string_strict, cv.Length(min=1, max=32)
            ),
            cv.Optional(
                CONF_HARDWARE_VERSION, default="esp32-c3-mini-1-revision-101"
            ): cv.All(cv.string_strict, cv.Length(min=1, max=64)),
            # How long after start-up the module announces itself (opcode
            # 0x27). The factory firmware does it about 500 ms after opening
            # the UART; a longer delay lets a network log client attach first.
            cv.Optional(
                CONF_ANNOUNCE_DELAY, default="500ms"
            ): cv.positive_time_period_milliseconds,
            # How often the module asks the MCU for a status report (a
            # one-shot request, opcode 0x100). "never" turns polling off. The
            # select platform's poll_interval entity overrides this at run time.
            # The MCU stays awake for about a minute after each request, so
            # an interval under a minute keeps it awake permanently.
            cv.Optional(CONF_POLL_INTERVAL, default="5s"): cv.Any(
                cv.one_of("never", lower=True),
                cv.All(
                    cv.positive_time_period_seconds,
                    cv.Range(min=cv.TimePeriod(seconds=1), max=cv.TimePeriod(seconds=3600)),
                ),
            ),
            # true = never transmit to the MCU; only log what it sends.
            cv.Optional(CONF_LISTEN_ONLY, default=False): cv.boolean,
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(uart.UART_DEVICE_SCHEMA)
)

FINAL_VALIDATE_SCHEMA = uart.final_validate_device_schema(
    "anker_solix",
    baud_rate=115200,
    require_rx=True,
    data_bits=8,
    parity="NONE",
    stop_bits=1,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await uart.register_uart_device(var, config)

    cg.add(var.set_wake_pin(await cg.gpio_pin_expression(config[CONF_WAKE_PIN])))
    cg.add(var.set_awake_pin(await cg.gpio_pin_expression(config[CONF_AWAKE_PIN])))
    cg.add(
        var.set_heartbeat_pin(
            await cg.gpio_pin_expression(config[CONF_HEARTBEAT_PIN])
        )
    )
    cg.add(var.set_heartbeat_interval(config[CONF_HEARTBEAT_INTERVAL]))
    cg.add(var.set_module_version(config[CONF_MODULE_VERSION]))
    cg.add(var.set_hardware_version(config[CONF_HARDWARE_VERSION]))
    cg.add(var.set_listen_only(config[CONF_LISTEN_ONLY]))
    cg.add(var.set_announce_delay(config[CONF_ANNOUNCE_DELAY]))
    interval = config[CONF_POLL_INTERVAL]
    cg.add(var.set_poll_interval(0 if interval == "never" else interval))
