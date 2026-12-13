# Anker SOLIX C1000 Gen 2 for ESPHome

An [ESPHome](https://esphome.io) external component that replaces the firmware
on the Wi-Fi/Bluetooth module inside an **Anker SOLIX C1000 Gen 2** portable
power station (model A1763). The power station then reports to, and is
controlled from, Home Assistant over your local network, with no Anker
account, cloud or app involved.

The power station's own controller (the "MCU") does all the real work: battery
management, the inverter, the ports and the display. The Wi-Fi module is an
ESP32-C3 that only relays messages between that controller and Anker's cloud.
This component makes the module speak the same serial protocol to the
controller and exposes what it learns as ESPHome entities.

# ⚠️ DANGER: RISK OF ELECTROCUTION, FIRE AND DEATH

> [!CAUTION]
> **This is not a plug-in integration. Read all of this before going any further.**
>
> - You must **open the power station** and flash the ESP32-C3 module over a
>   serial connection. The unit contains a 1 kWh battery and mains-voltage
>   circuitry that can injure or kill you and those around you through
>   electrocution or fire. This cannot be overstated: one slip with a
>   screwdriver can electrocute you and then burn your house down.
> - This software itself could malfunction, or trigger a latent bug
>   in the controller, causing a malfunction resulting in fire and a slow
>   painful death.
> - Running ESPHome on the battery bank, with the ability to OTA update
>   opens new avenues for a malicious person to install their own firmware
>   on your battery bank.
> - Installing **erases the factory module firmware, including credentials
>   that are unique to your unit and cannot be regenerated**. The only way
>   back is a full flash backup that you take yourself beforehand.
> - While this firmware is installed, the **Anker app, Anker cloud and
>   Bluetooth do not work**.
> - You will never receive any future controller firmware updates from
>   Anker. It is possible that at some point in the future a controller
>   firmware bug could be discovered and fixed by Anker, and not having
>   this update could put you at risk.
> - Opening the unit almost certainly voids the warranty.
> - This is an unofficial project, not affiliated with or endorsed by Anker.
>   It comes with no warranty of any kind and is intended to be a reference
>   for qualified researchers, not the general public. Unqualified people
>   should not be opening or modifying their battery bank.

## Status

Everything in [`example.yaml`](example.yaml), sensors and controls, runs on the
author's power station. That is **one unit**:

| | |
|---|---|
| Model | Anker SOLIX C1000 Gen 2 (A1763) |
| Controller (MCU) firmware | v1.1.4.1 |
| Module | ESP32-C3-MINI-1, 4 MB flash |
| ESPHome | 2026.11 |

Other controller firmware versions, and other SOLIX models, are untested.
Other models may use different pins and a different message set; do not
assume this works on them.

## What you get

- **Live readings**, by default every 5 seconds: battery level, health,
  voltage, current, power, temperature and remaining energy; AC, DC, USB-C and
  USB-A power; remaining time; lifetime energy counters for the Home Assistant
  Energy dashboard.
- **Controls**: AC and DC outputs, charge and discharge limits, AC charging
  power, ultrafast charging, output timers, auto power-off, display and clock
  screensaver settings, usage mode, time-of-use schedule, backup charge and
  storm guard.
- **Time sync**: the power station's clock is set from Home Assistant.
- Everything stays on your network. Nothing is sent to Anker.

The full list is in [Entities](#entities).

## What you lose

- The Anker app, over both Wi-Fi and Bluetooth, and all Anker cloud features.
- Firmware updates from Anker, for the module and for the controller.
- The front-panel Wi-Fi/Bluetooth functions: the button and its reset and
  unbind actions do nothing, and the connectivity icon on the display may be
  wrong.

Everything else on the power station works as before, including its buttons,
display, charging, outputs and UPS behaviour. None of that depends on the
module.

## Requirements

- An Anker SOLIX C1000 Gen 2.
- ESPHome **2026.11.0 or newer**, and Home Assistant for time sync and for
  using the entities.
- A 3.3 V USB-to-serial adapter with a 3.3 V power output, and the means to
  connect it to the module's programming pads inside the unit.
- [`esptool`](https://docs.espressif.com/projects/esptool/) on your computer.
- Experience with flashing ESP32 boards by hand. This is not a good first
  ESPHome project.

## Installation

Step-by-step disassembly instructions are not and will not be included. Opening
a battery bank should only be attempted by qualified persons.

### 1. Reach the module

Disconnect everything from the power station and switch it off before opening
it. The Wi-Fi module is an ESP32-C3-MINI-1. There is a row of pads on the
upper right of the front panel PCB marked `J1` with the pads 3V3, TX, RX, MO,
GND and EN. The labels are from the module's point of view:

| Pad | Module pin | Connect to |
|---|---|---|
| TX | GPIO21, UART0 transmit | The adapter's RX |
| RX | GPIO20, UART0 receive | The adapter's TX |
| MO | GPIO9, boot mode | Ground while the module resets, to enter download mode |
| EN | Reset | Ground briefly to reset the module |
| GND | Ground | The adapter's ground |
| 3V3 | 3.3 V supply | The adapter's 3.3 V output |

Leave the power station switched off and disconnected for the whole
procedure, and power the module from the adapter through the 3V3 pad. Use
3.3 V only, for power and for signals: 5 V will destroy the module. In
download mode the radios are off and the module draws little current, so the
3.3 V output of an ordinary USB-to-serial adapter is enough.

Powering the module this way has not been tested by the author.

### 2. Back up the factory firmware

**Do not skip this.** With the module in download mode, read the whole 4 MB
flash, twice, and check that the two copies are identical:

```sh
esptool --chip esp32c3 --port /dev/ttyUSB0 read_flash 0 0x400000 solix-factory-1.bin
esptool --chip esp32c3 --port /dev/ttyUSB0 read_flash 0 0x400000 solix-factory-2.bin
cmp solix-factory-1.bin solix-factory-2.bin && echo "backup verified"
```

Keep the backup somewhere safe and **private**. It contains credentials that
are unique to your power station, along with your Wi-Fi details. Never upload
it, attach it to a bug report or commit it to a repository.

### 3. Create the configuration

Copy [`example.yaml`](example.yaml) into your ESPHome configuration directory,
and [`secrets.yaml.example`](secrets.yaml.example) next to it as
`secrets.yaml`. Fill in your Wi-Fi name and password, an OTA password and an
API encryption key (`openssl rand -base64 32`).

The example pulls the component straight from this repository:

```yaml
external_components:
  - source: github://jrouvier/anker_solix_esphome
    components: [anker_solix]
```

### 4. Build and flash

```sh
esphome compile solix-c1000.yaml
```

This produces `firmware.factory.bin` in
`.esphome/build/solix-c1000/build/`. It is a complete image:
ESPHome's bootloader, partition table and the application. With the module in
download mode, erase the flash and write it at address 0:

```sh
esptool --chip esp32c3 --port /dev/ttyUSB0 erase_flash
esptool --chip esp32c3 --port /dev/ttyUSB0 write_flash 0x0 firmware.factory.bin
```

`esphome run solix-c1000.yaml` with the adapter attached does the same thing in
one step.

Disconnect the adapter, reassemble the unit and switch it on, then add the
device in Home Assistant when it is discovered. Later updates go over Wi-Fi with
`esphome run solix-c1000.yaml`.

### Going back to the factory firmware

Write your backup over the whole flash:

```sh
esptool --chip esp32c3 --port /dev/ttyUSB0 write_flash 0x0 solix-factory-1.bin
```

Without that backup there is no way back.

## Configuration

### `anker_solix`

```yaml
uart:
  - id: mcu_uart
    tx_pin: GPIO7
    rx_pin: GPIO6
    baud_rate: 115200
    rx_buffer_size: 2048

anker_solix:
  id: solix
  uart_id: mcu_uart
  wake_pin: GPIO10
  awake_pin:
    number: GPIO4
    mode:
      input: true
      pulldown: true
  heartbeat_pin: GPIO5
```

The pins are fixed by the power station's wiring. Use the values shown.

| Option | Default | Description |
|---|---|---|
| `uart_id` | | The UART connected to the controller: 115200 baud, 8N1. |
| `wake_pin` | required | Output that wakes the controller before each transmission. GPIO10. |
| `awake_pin` | required | Input that is high while the controller is awake. GPIO4, with the internal pull-down. |
| `heartbeat_pin` | required | Output toggled to show the module is alive. GPIO5. |
| `heartbeat_interval` | `10s` | How often the heartbeat pin is toggled. |
| `poll_interval` | `5s` | How often the controller is asked for status: 1 s to 1 h, or `never`. Overridden by the `poll_interval` select entity when that is configured. |
| `announce_delay` | `500ms` | How long after start-up the module announces itself to the controller. A longer delay (the example uses 20 s) lets a Wi-Fi log viewer attach in time to see the exchange. |
| `module_version` | `0.2.9.6` | Firmware version the module reports to the controller. |
| `hardware_version` | `esp32-c3-mini-1-revision-101` | Hardware name the module reports to the controller. |
| `listen_only` | `false` | Never transmit to the controller; only log what it sends. A sleeping controller sends nothing, so expect silence. |

### Time

The controller has no clock source of its own. Have the module pass on Home
Assistant's time:

```yaml
time:
  - platform: homeassistant
    id: ha_time
    update_interval: 30min
    on_time_sync:
      - lambda: id(solix).sync_time();
```

The time-of-use schedule and the clock screensaver follow this clock, in the
time zone of your ESPHome configuration.

## Entities

Every entity is optional. Add the ones you want under the matching platform,
as in [`example.yaml`](example.yaml):

```yaml
sensor:
  - platform: anker_solix
    battery_soc:
      name: "Battery Level"
```

### Sensors

| Key | Unit | Description |
|---|---|---|
| `battery_soc` | % | Battery level |
| `battery_soh` | % | Battery health |
| `temperature` | °C | Temperature, as the Anker app shows it |
| `temperature_2` | °C | A second temperature that rises under charge or load |
| `output_power` | W | Total output, all ports |
| `ac_output_power` | W | AC outlets |
| `dc_output_power` | W | 12 V DC output |
| `ac_input_power` | W | Drawn from the wall |
| `dc_input_power` | W | DC/solar input |
| `dc_input_voltage` | V | DC/solar input voltage. Non-zero as soon as a source is connected, before it delivers power |
| `usbc_1_power`, `usbc_2_power`, `usbc_3_power` | W | USB-C ports |
| `usba_1_power` | W | USB-A port |
| `remaining_time` | h | Time to full when charging, to empty when discharging |
| `remaining_energy` | Wh | Energy left in the battery |
| `battery_voltage` | V | Battery pack voltage |
| `battery_current` | A | Positive while charging, negative while discharging |
| `battery_power` | W | Voltage × current. Positive while charging |
| `cell_voltage_max`, `cell_voltage_min` | V | Highest and lowest cell |
| `cell_voltage_delta` | mV | Difference between them |
| `charge_counter`, `discharge_counter` | Ah | Lifetime battery charge and discharge |
| `ac_input_energy` | Wh | Lifetime energy drawn from the wall |
| `ac_output_energy` | Wh | Lifetime energy delivered at the AC outlets, including pass-through from the wall |
| `dc_input_energy` | Wh | Lifetime DC/solar input energy |
| `grid_loss_count` | | Times the AC cord was unplugged or the grid failed |
| `running_time` | h | Total time the unit has been running |
| `off_grid_time` | h | Total time without wall power |
| `grid_connected_time` | h | Running time minus off-grid time |
| `ac_input_limit` | W | Current AC charging power limit (read-only; `ac_charge_limit` under numbers sets it) |
| `max_soc`, `min_soc` | % | Current charge and discharge limits (read-only; the selects of the same name set them) |
| `error_code` | | Error code reported by the controller; 0 when there is none |

### Binary sensors

| Key | Description |
|---|---|
| `ac_output` | AC outlets are on |
| `dc_output` | 12 V DC output is on |
| `ac_input_connected` | Wall power is connected |
| `mcu_awake` | The controller is awake (the state of the `awake_pin` line) |

### Text sensors

| Key | Description |
|---|---|
| `working_status` | What the unit is doing, e.g. Idle, Charging, Discharging |
| `battery_status` | What the battery is doing: Standby, Charging, Discharging |
| `serial_number` | The power station's serial number |
| `mcu_version` | Controller firmware version |
| `bms_version` | Battery management system firmware version |

### Switches

| Key | Description |
|---|---|
| `ac_output` | AC outlets |
| `dc_output` | 12 V DC output |
| `ac_fast_charge` | Ultrafast AC charging |
| `display` | Display on/off |
| `port_memory` | Remember which outputs were on |
| `backup_charge` | Planned backup charge (window set by `backup_start` / `backup_end`) |
| `storm_guard` | Storm guard |
| `clock_screensaver` | Clock screensaver |
| `display_night_mode` | Separate night-time brightness window |
| `clock_monday` … `clock_sunday` | Days on which the clock screensaver is shown |

### Numbers

| Key | Range | Description |
|---|---|---|
| `ac_charge_limit` | 100 to 1200 W, step 100 | AC charging power |
| `ac_output_timeout` | 0 to 1440 min, step 5 | Switch the AC output off after this long; 0 = never |
| `dc_output_timeout` | 0 to 1440 min, step 5 | Switch the DC output off after this long; 0 = never |
| `backup_reserve` | 5 to 100 % | Charge held back in time-of-use mode. Must lie between the discharge limit + 5 and the charge limit |

### Selects

| Key | Options | Description |
|---|---|---|
| `poll_interval` | 5s, 30s, 5m, Off | How often the controller is asked for status. Saved across restarts. See [Polling and sleep](#polling-and-sleep) |
| `max_soc` | 80%, 85%, 90%, 95%, 100% | Charge limit |
| `min_soc` | 1%, 5%, 10%, 15%, 20% | Discharge limit |
| `ac_output_mode` | Normal, Smart | Smart switches the output off at very low load |
| `dc_output_mode` | Normal, Smart | As above, for the DC output |
| `display_brightness` | Low, Medium, High | |
| `display_timeout` | Never, 10s, 20s, 30s, 1m, 5m, 30m | |
| `device_timeout` | Never, 30m, 1h, 2h, 4h, 6h, 12h, 24h | How long the idle power station stays on |
| `display_language` | English, Chinese, French, German, Japanese | |
| `usage_mode` | Standard, Time-of-Use | |
| `display_theme` | Theme 1, Theme 2, Theme 3 | |
| `clock_format` | 12h, 24h | |
| `clock_brightness` | 5%, 20% | Clock screensaver brightness |
| `clock_night_brightness` | 5%, 20% | The same, during the night window |

### Date and time

| Key | Type | Description |
|---|---|---|
| `clock_start`, `clock_end` | time | When the clock screensaver is shown |
| `display_night_start`, `display_night_end` | time | Night brightness window |
| `backup_start`, `backup_end` | date and time | Planned backup charge window |

### Text

| Key | Description |
|---|---|
| `tou_schedule` | The time-of-use tariff schedule |

The schedule is up to six comma-separated slots of
`<start hour>-<end hour>=<peak|mid|off>`. For example, off-peak until 3 pm and
peak after that:

```
0-15=off,15-24=peak
```

## What to expect

### Polling and sleep

The controller goes to sleep when the power station is idle and wakes when the
module talks to it. It stays awake for about a minute after each status
request. With the poll interval at **5s** or **30s** the controller therefore
never sleeps; at **5m** it sleeps between polls, and readings update every
five minutes. **Off** leaves it alone entirely, and readings only update when
the power station wakes by itself, for example on a button press.

Keeping the controller awake uses a little more standby power. Choose the
interval that suits how you use the unit.

### Update rates

- Port power, switch states and settings arrive with every poll.
- Battery voltage, current, cell voltages and the lifetime counters come from
  a separate report that the controller sends every 10 seconds while awake.
- Unchanged values are republished at least once a minute.
- Time counters advance in 10-minute steps.

### Accuracy and caveats

- AC loads below roughly 12 W can read as 0 W output.
- The first remaining-time value after a change of state can be wildly wrong
  for one reading.
- `ac_output_energy` includes power passed straight through from the wall, so
  it is not the same as energy taken from the battery.
- The controller reports no AC voltage or frequency.
- The meaning of some fields was worked out by observation, on one unit. The
  [interface description](docs/esp32_mcu_interface.md) rates each one as
  matched, fits or guess.

### Privacy

The module tells the power station's controller its Wi-Fi name, IP address and
signal strength, as the factory firmware does, and writes them to the ESPHome
log. They do not leave your network. The `serial_number` text sensor exposes
the unit's serial number to Home Assistant; leave it out if you would rather
it didn't. Remove serial numbers and network details from logs before posting
them in an issue.

### Debugging actions

`example.yaml` defines two Home Assistant actions for exploring the protocol:
`dump_status`, which logs the next few frames as hex, and `probe_setting`,
which sends an arbitrary setting command to the controller. `probe_setting`
can send values the controller was never meant to receive. Remove both unless
you are working on the component.

## How it works

[`docs/esp32_mcu_interface.md`](docs/esp32_mcu_interface.md) describes the
link between the module and the controller: the pins, the wake-up handshake,
the frame format and the messages. It was written by examining the factory
module firmware and the traffic on a running unit, and describes behaviour
only. The component was written from that description.

The field layouts of the status and setting messages come from the
[anker-solix-api](https://github.com/thomluther/anker-solix-api) project.

## Contributing

Reports from other units are welcome, especially other controller firmware
versions. Please include the `mcu_version` and what did or did not work, and
remove serial numbers and network details from any logs.

## License

[MIT](LICENSE).

Anker and SOLIX are trademarks of their respective owners. This project is
independent and is not affiliated with, authorised by or endorsed by Anker.
