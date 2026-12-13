# Anker SOLIX C1000 Gen 2 — ESP32 hardware interface and MCU link

Clean-room interface description for writing a replacement firmware for the
Wi-Fi/BLE module. It describes **behaviour only**: no code, pseudocode or
addresses from the factory firmware are reproduced here.

| | |
|---|---|
| Device | Anker SOLIX C1000 Gen 2 (model/PN `A1763`; that is the name the unit advertises over BLE). |
| Module | ESP32-C3-MINI-1 (single-core RISC-V, 4 MB flash), reports hardware string `esp32-c3-mini-1-revision-101` |
| Factory firmware examined | ESP-IDF app `anker_module` v0.2.9.6 (built 2025-11-07), the active `ota_1` slot |
| MCU firmware on the test unit | v1.1.4.1 |

## How this was established

Each statement below carries one of these labels:

- **[static]** — read from the factory firmware image (disassembly, cross-checked
  with a Ghidra decompile).
- **[log]** — seen in the module's own UART0 console output captured from a
  running unit.
- **[inferred]** — an interpretation that fits the evidence but was not directly
  observed.

Nothing here was measured with a logic analyser or oscilloscope, and the MCU's
firmware was not examined. Everything about what the **MCU** does with a signal
is therefore inferred from the ESP32 side. The open questions are collected in
[§9](#9-not-yet-known).

## 1. Is the ESP32 only a proxy? — Yes

Confirmed. **[static] [log]**

- The module has exactly one data link to the rest of the power station: a
  UART to the main MCU. Besides that UART it drives two output pins and reads
  one input pin (§2). It uses no ADC, I²C, SPI peripheral, PWM or other I/O.
- The ESP32 holds no battery, inverter or port state of its own. Telemetry
  arrives from the MCU as ready-made frames and is forwarded to the cloud/app;
  commands from the cloud/app are forwarded to the MCU. For those frames the
  ESP32 looks only at a routing byte, not at the content.
- The device serial number, part number and BLE advertising name are **not**
  stored in the ESP32 image; the MCU sends them to the module at every boot.
- What the ESP32 does own: Wi-Fi/BLE/cloud connectivity, time sync, OTA
  download and transfer, and a small set of "module" messages it exchanges
  with the MCU about its own state (§6).

## 2. Pin map

Only five GPIOs are used by the application. **[static]**, with the three
non-UART pins also confirmed by the boot log **[log]**.

| GPIO | Direction | Function | Electrical setup |
|---|---|---|---|
| **7** | out | **UART1 TX → MCU** | push-pull, driven by the UART |
| **6** | in | **UART1 RX ← MCU** | UART input |
| **10** | out | **MCU wake strobe.** Toggled before every transmission until the MCU signals it is awake (§4). | push-pull, no pulls, starts low |
| **4** | in | **MCU-awake / wake-ESP line.** High while the MCU is awake; also the ESP32's own wake source (§4). | input, **internal pull-down**, no interrupt |
| **5** | out | **Liveness heartbeat.** Inverted about every 10 s while the module is healthy (§5). | push-pull, no pulls, starts low |
| 2 | — (unused) | **Legacy baud-select line; leave it alone.** Not touched by v0.2.9.6, but the older v0.2.4.6 image drove it (§6.7). Also a boot strapping pin. | not configured (board holds it high) |
| 20 / 21 | in / out | UART0 RX / TX: ROM boot messages, ESP-IDF log and a debug console (§7). Default ESP32-C3 pins; whether they reach a header or test pads was not checked. | default |

Pins the application never touches: GPIO0, 1, 2, 3, 8, 9, 18, 19 (2, 8 and 9
matter only as boot strapping pins in this version). GPIO11–17 are the module's internal
flash and are not available on an ESP32-C3-MINI-1.

There is **no** ESP32-controlled reset, enable or boot-mode line to the MCU.
The module cannot reset the MCU electrically; it can only ask over the UART.

### Pin gotchas

- **GPIO4–7 are the ESP32-C3's JTAG pins** (MTMS, MTDI, MTCK, MTDO). All four
  are in use here, so pad-JTAG debugging is not possible on the assembled
  board. The built-in USB-JTAG (GPIO18/19) would be the alternative, but it is
  unknown whether those pins are routed anywhere.
- **GPIO4's pull-down matters.** With the internal pull-down, an undriven line
  reads "MCU asleep". The MCU drives it high actively.
- **Keep the outputs alive in light sleep.** The factory firmware enables
  automatic light sleep and the option that isolates GPIOs during sleep, then
  explicitly exempts GPIO5 and GPIO10 so they keep their level. A replacement
  that uses light sleep must do the same or both lines will float/glitch every
  time the chip sleeps. **[static] [log]**
- **Strapping pins.** The ROM reports boot mode `0xd` (normal SPI boot), i.e.
  the board holds GPIO2, 8 and 9 high at reset. Nothing in the application
  drives them. **[log]**
- **The "baud-switch" pin is GPIO2, and the current firmware no longer uses
  it.** v0.2.9.6 has a provision for an output that is driven around a
  baud-rate change, but it is configured as "none" (the firmware logs the pin
  number as −1) and the switch is negotiated by message instead. The older
  v0.2.4.6 image used **GPIO2** for this: idle high, pulled low while the link
  ran at 921600. GPIO5 is not that pin. **[static] [log]**
  **[inferred]** GPIO2 is therefore probably still wired to the MCU. A
  replacement firmware should leave it as an input (or drive it high) and
  never pull it low, in case the MCU still treats low as "switch to 921600".

## 3. UART link parameters

**[static] [log]**

- Controller: UART1, TX = GPIO7, RX = GPIO6.
- **115200 baud, 8 data bits, no parity, 1 stop bit, no hardware flow
  control** (RTS/CTS unused), no signal inversion.
- Factory receive buffer 2048 bytes; no transmit buffer (writes block).
- The link is **plaintext** in normal operation. Frames captured on the unit
  are unencrypted and pass the checksum as-is. The protocol has an optional
  encryption handshake, but the ESP32 never starts it on this link.
- **Optional 921600 mode.** Used only to speed up MCU firmware updates. The
  ESP32 asks the MCU to switch (§6.7); on success both sides change speed. The
  link always starts, and falls back to, 115200. A replacement firmware that
  does not transfer MCU firmware can ignore this entirely.

## 4. Waking the MCU and being woken by it

The MCU sleeps when the power station is idle. Two lines form a handshake.

### 4.1 Signals

- **GPIO4 (MCU → ESP32): "MCU awake".** High while the MCU is awake and
  listening, low while it sleeps. **[log]**: the line drops about 2 s after
  the MCU's last message when the unit goes idle, and while it is low the MCU
  sends nothing at all (not even its 30 s status poll).
- **GPIO10 (ESP32 → MCU): "wake up".** The MCU reacts to *changes* on this
  line. **[inferred]** — the ESP32 only ever inverts it; it never holds a
  particular level, so edges rather than a level must be what the MCU detects.
  The older v0.2.4.6 image inverts it just **once** per frame (then waits
  2 ms and polls GPIO4 every 1 ms for up to 100 ms), so a single edge in
  either direction is evidently enough. **[static]**

### 4.2 Transmit procedure (ESP32 → MCU)

The factory firmware does this for **every** frame, whether or not the MCU is
already awake. **[static]**

1. Invert GPIO10.
2. Wait one RTOS tick (1 ms).
3. Read GPIO4. If it is low, go back to step 1. Give up waiting after 100
   rounds (about 100 ms).
4. Write the frame to the UART — also when the 100 rounds ran out without
   GPIO4 ever going high.

Consequences worth knowing:

- GPIO10 changes state at least once per frame, even when the MCU is awake.
  Its resting level is therefore arbitrary (high or low).
- There is no extra settling delay between GPIO4 going high and the first
  byte, beyond the ≤1 ms polling step.
- **[log]** This works as a wake-up: with the MCU asleep (GPIO4 low for over
  two minutes), a command arriving from the cloud was queued for the UART,
  GPIO4 went high within roughly 15–25 ms, and the MCU's reply arrived about
  25 ms after that.

### 4.3 Receive side (MCU → ESP32)

- When the MCU wakes on its own (button press, load change, etc.) it raises
  GPIO4 first and transmits afterwards. **[log]**: about 190 ms between GPIO4
  rising and the first frame in the one clean example captured.
- The factory firmware uses GPIO4 in three ways **[static]**:
  1. as a **light-sleep wake source**, triggered by a high *level*;
  2. as a **stay-awake condition**: while GPIO4 is high the chip refuses to
     enter automatic light sleep;
  3. to pick a Wi-Fi power-save setting about 100 ms after each change
     (logged as "min modem" when high, "max modem" when low).
- So the MCU uses GPIO4 to guarantee the ESP32's UART is running before it
  sends. **A replacement firmware that never sleeps can treat GPIO4 purely as
  the "MCU awake" input for step 3 above.** One that does use light sleep
  must wake on GPIO4 high and stay awake while it is high, or it will drop the
  start of the MCU's frames.

## 5. GPIO5 heartbeat

**[static] [log]** A periodic health check runs every 10 s. At the end of each
pass in which nothing is wrong, the firmware inverts GPIO5 — giving a square
wave with a period of about 20 s.

The toggle does **not** depend on Wi-Fi or the cloud being connected: an
unprovisioned or offline module still toggles. It is skipped only on a pass
that detects a fault:

- more than 4 network sockets open (leak; the module requests a reboot);
- Wi-Fi reports "not connected" while the cloud link claims to be connected
  (inconsistent state; reboot after about 11 such passes in a row);
- free heap below about 3 KB (reboot after about 11 such passes in a row);
- an internal watchdog timestamp not refreshed for more than 30 s (reboot);
- the device is bound to an account but the cloud-client task is not running,
  for about 19 passes in a row (reboot; the earlier passes still toggle).
  That task is started at boot on any bound device, before Wi-Fi is up, and
  stops only when the firmware shuts it down for unbinding or re-binding — so
  this check is about the task existing, not about being online. It is not
  applied to an unbound device, or within 120 s of starting a bind;
- an internal "fatal error" flag is set.

**[inferred]** This looks like a "module is alive" signal for the MCU, possibly
feeding a supervisor that power-cycles the module if it stops. What the MCU
actually does with it is unknown. **Safe default for a replacement firmware:
keep inverting GPIO5 every 10 s**, and stop only when the firmware itself is
unhealthy.

## 6. Talking to the MCU

### 6.1 Frame format

Identical in both directions. **[static]**, and checked against real frames
recovered from the logs **[log]** (length field and checksum both match).

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `0xFF` start byte 1 |
| 1 | 1 | `0x09` start byte 2 |
| 2 | 2 | Total frame length in bytes, little-endian, counting everything from offset 0 through the checksum |
| 4 | 1 | `0x03` — fixed; the receiver rejects anything else |
| 5 | 1 | Origin marker. The ESP32 sends `0x01` on frames it originates; frames originating from the cloud/app carry `0x00`. Not checked on receive. A reply repeats the request's value. |
| 6 | 1 | Function ID (which family of messages) |
| 7 | 1 | Flags (high nibble) and opcode bits 11–8 (low nibble) |
| 8 | 1 | Opcode bits 7–0 |
| 9 … | n | Payload |
| last | 1 | Checksum: XOR of every preceding byte of the frame |

Flag bits in byte 7:

| Bit | Meaning |
|---|---|
| `0x80` | Fragment of a larger message; an extra byte follows at offset 9 (§6.3) |
| `0x40` | Payload is encrypted (not used on this link in practice) |
| `0x08` | **Reply.** This is opcode bit 11: a reply to opcode `X` carries opcode `X + 0x800` |

So the 12-bit opcode is `(byte7 & 0x0F) << 8 | byte8`; values `0x000–0x7FF` are
requests/notifications and `0x800–0xFFF` are replies.

Receiver rules a replacement must satisfy **[static]**:

- A frame's declared length must be **under 1100 bytes**.
- Bytes within one frame must arrive **no more than 200 ms apart**, or the
  receiver discards the partial frame.
- A frame with a bad checksum or a wrong byte at offset 4 is dropped silently.

### 6.2 Payload

- **Requests and notifications:** a list of TLV items —
  `tag (1 byte), length (1 byte), value`. Tags start at `0xA1` and **must be
  in ascending order**; the factory parser silently ignores an item whose tag
  is not higher than the previous one. Multi-byte integers are little-endian.
- **Replies:** one **status byte first** (`0x00` = OK), then the TLV list.
  A reply with no data is just the single status byte.

Worked examples (computed from the rules above):

| Meaning | Bytes |
|---|---|
| ESP32 → MCU, function `0x10`, opcode `0x27` "module status", value 0 | `FF 09 0D 00 03 01 10 00 27 A1 01 00 6E` |
| ESP32 → MCU, plain "OK" reply to the MCU's opcode `0x0D` | `FF 09 0B 00 03 01 10 08 0D 00 EA` |

### 6.3 Acknowledgement, retries and fragments

**[static]**, retry timing also seen in **[log]**.

- There is no separate ACK frame. A request is acknowledged by its **reply**
  (same function ID, opcode + `0x800`). Replies are never acknowledged.
- When the factory firmware wants confirmation it sends up to **3 times**,
  waiting about 300 ms (350 ms observed) after each attempt, then gives up.
  Messages that do not need confirmation are sent once.
- Only one confirmed request is outstanding at a time. After a frame that
  needs no confirmation the sender pauses about 30 ms before the next one.
- **Fragments:** a message too large for one frame is split. Each piece is a
  complete frame with flag `0x80` set and one extra byte at offset 9 —
  high nibble = piece number (starting at 1), low nibble = total pieces —
  followed by up to 989 payload bytes. Pieces are sent 10 ms apart and
  reassembled into at most 5000 bytes. Ordinary control traffic never needs
  this; large telemetry pushes can.

### 6.4 Function IDs

| Function ID | Purpose |
|---|---|
| `0x10` | **Module ↔ MCU housekeeping**: the messages the ESP32 itself answers or originates |
| `0x0F`, `0x11` | **Application traffic** between the MCU and the app/cloud. The ESP32 forwards these without interpreting them, using TLV `A1` as a one-byte route (low nibble = source, high nibble = destination). Telemetry is function `0x0F`, opcode `0x421`. |
| `0x0C` | Factory test |
| `0x01`, `0x02`, `0x0D`, `0x13` | Session/auth and Wi-Fi provisioning, used on the BLE side; not needed for the MCU link |

Only function `0x10` is catalogued in full here (§6.6).

### 6.5 What actually happens on the wire

Message traffic recorded on the test unit. **[log]**

**At power-on** (ESP32 console timestamps, ms after reset):

| t (ms) | Direction | Function / opcode | Meaning |
|---|---|---|---|
| ~1170 | — | — | UART1 opened |
| ~1670 | ESP32 → MCU | `0x10` / `0x27` | "module status" = 0 (booting). MCU replies with `0x827`. |
| ~1720 | MCU → ESP32 | `0x10` / `0x0D` | Device identity push: serial number, part number, firmware type strings, MCU version, BLE advertising name and auth settings. ESP32 replies "OK". |
| ~1890 | MCU → ESP32 | `0x10` / `0x39` | Sets OTA behaviour flags. ESP32 replies (7-byte payload). |
| ~1900 | MCU → ESP32 | `0x10` / `0x1F` | Asks for module versions. ESP32 replies with three text TLVs `A1`–`A3` (firmware version, hardware string, MAC). |
| ~1930 | MCU → ESP32 | `0x10` / `0x02` | Asks for MAC / Wi-Fi country code. ESP32 replies with `A1` (12 bytes) and, when a country code is set, `A2` (4 bytes). |
| ~1940 | MCU → ESP32 | `0x0F` / `0x421` | First telemetry push (for the cloud/app) |
| ~2075 | ESP32 → MCU | `0x10` / `0x27` | "module status" again, later with value 2 once initialised |

**Steady state:**

- **MCU → ESP32 `0x10` / `0x03` every 30 s while the MCU is awake.** This is
  the MCU's poll of the module's connectivity. The ESP32 replies each time
  with status + TLVs `A1` BLE state, `A2` Wi-Fi state, `A3` RSSI (1 byte),
  `A4` IP address text, `A5` (1 byte, meaning not determined), `A6`
  connected-to-access-point flag, and `A8` SSID when one is known (a 36-byte
  payload on the test unit). **This is the only periodic
  exchange on the link**; the ESP32 sends no heartbeat frames of its own.
- **MCU → ESP32 `0x0F` / `0x421`** telemetry pushes, unsolicited, whenever the
  MCU has something to report.
- **MCU → ESP32 `0x0F` / `0x401`** status report, unsolicited, every 10 s
  while the MCU is awake. Decoded in [§6.8](#68-the-0x0f--0x401-status-report-decoded-from-captures).
- **ESP32 → MCU `0x10` / `0x26`** time sync (`A1` = UTC seconds, 4 bytes;
  `A2` = timezone offset, 4 bytes) after the module obtains network time. Not
  sent while the time is implausibly old.
- **ESP32 → MCU `0x10` / `0x04` and `0x27`** on connectivity or module state
  changes, and `0x14` to pass on the result of a cloud settings query.
- **Cloud/app → ESP32 → MCU `0x0F` / various** (e.g. `0x57`, `0x89`, `0x100`–
  `0x103`), each answered by the MCU with the matching `+0x800` reply, which
  the ESP32 routes back.

**Every 30 minutes** the factory firmware runs two timers, and both end in a
frame to the MCU — which **wakes the MCU if it was asleep** (it then stays
awake for about a minute). **[log] [static]**

- A cloud settings query (the "device point switch"), whose result is passed
  to the MCU as `0x10` / `0x14` with one byte in TLV `A1` (0 when the query
  failed). No confirmation is requested.
- A timezone/daylight-saving refresh, followed a moment later by the time
  sync `0x10` / `0x26`.

Neither is something the MCU asks for, so a replacement firmware can drop the
first and send the time sync only when it is useful.

**[inferred]** The minimum a replacement firmware needs in order to look like
a healthy module is therefore: perform the wake handshake before sending,
announce itself with `0x27`, reply "OK" to the identity push `0x0D`, and answer
the 30 s `0x03` poll (plus `0x1F`/`0x02`/`0x39` at boot). How the MCU behaves
when these are missing was not tested.

### 6.6 The complete function `0x10` message set

The messages in §6.5 are the ones that happened to occur in the captured
logs. This section lists **every** function-`0x10` message the factory
firmware implements, taken from its dispatch table (41 entries) and from every
place it originates a frame. **[static]** Field meanings marked "?" were not
determined.

Two general rules first:

- **An opcode the module does not know gets no reply at all** — the factory
  firmware silently ignores it. The MCU therefore already has to cope with
  silence for opcodes a given module version lacks. **[static]**; the MCU's
  actual tolerance is **[inferred]**.
- Unless a row says otherwise, the reply to a command is a single status
  byte: `0` = accepted, `1` = a required field was missing or the request
  could not be carried out.

#### MCU → ESP32: queries (the reply carries data)

| Opcode | Request | Reply (after the status byte) | Seen in logs |
|---|---|---|---|
| `0x03` | — | Connectivity status, see §6.5 | yes, every 30 s |
| `0x02` | `A1` 1 byte: which address (0 = Bluetooth, non-zero = Wi-Fi) | `A1` 12 bytes: that MAC address as text; plus `A2` 4 bytes: Wi-Fi country code, only for the Wi-Fi variant | yes, at boot |
| `0x1F` | — | `A1` module firmware version, `A2` module hardware string, `A3` MAC address, all text | yes, at boot |
| `0x22` | — | `A1` 4 bytes: Wi-Fi signal strength. Status 1 when there is no reading. | no |
| `0x32` | — | `A1`: the serial number the module has stored (up to 20 characters). Status 1 if none. | no |
| `0x3C` | — | The stored network settings: `A1` SSID, `A2` Wi-Fi password in encrypted form, `A3` and `A4` two stored cloud-binding strings | no |
| `0x3F` | — | `A1` 1 byte flag (?) | no |
| `0x4A` | — | `A1` 4 bytes: current UTC time in seconds, `A2` 4 bytes: timezone offset in seconds | no |
| `0x4B` | — | `A1` bound-to-account flag, `A2` BLE-client-connected flag, `A3` cloud-connection state | no |

#### MCU → ESP32: commands (status-only reply)

| Opcode | Fields | Effect in the factory firmware | Seen in logs |
|---|---|---|---|
| `0x0D` | `A1`–`BB`, a long list | Device identity and BLE/auth configuration push (§6.5). The module adopts the serial number, part number, advertising name and related settings from it. | yes, at boot |
| `0x39` | `A1` bit mask | Sets OTA policy flags (bits 0, 1, 2 and 4 are recognised). The reply adds `A1`, 4 bytes: the bits that were accepted. | yes, at boot |
| `0x01` | `A3` text | Set Wi-Fi country code | no |
| `0x05` | `A1` 1 byte | BLE pairing mode: 0 = leave, non-zero = enter | no |
| `0x24` | `A1` 1 byte | BLE off (0) / on (non-zero) | no |
| `0x23` | `A1` 1 byte | Non-zero = turn Wi-Fi off; 0 = the opposite action (believed to be Wi-Fi on). The reply is sent before the action. | no |
| `0x25` | `A1` 1 byte: 0 = BLE, non-zero = Wi-Fi; `A2` 1 byte: action 0–3 | Finer-grained radio control (off / on / pairing / reconnect variants) | no |
| `0x21` | `A1` SSID (≤32), `A2` password (≤64), `A3` optional 6-byte BSSID | Join this Wi-Fi network | no |
| `0x3B` | `A1` SSID, `A2` password (encrypted), `A3`–`A5` cloud-binding strings | Join this Wi-Fi network and store cloud-binding information | no |
| `0x07` | `A1` 1 byte | Non-zero: unbind the device from its account and clear Wi-Fi settings. The module follows up with its own `0x06` (bind status = 0). | no |
| `0x56` | `A1` 1 byte | Clear stored information: 0 = BLE pairing identity, 1 = Wi-Fi settings, 2 = both | no |
| `0x33` | `A1` text | Set the serial number | no |
| `0x20` | `A1` 1 byte | Factory-test mode on/off | no |
| `0x38` | `A1` 1 byte (0, 1, 2) | Module log verbosity | no |
| `0x53` | `A1` 1 byte | 1 = request a fast BLE connection interval. Status 1 if no BLE client is connected. | no |
| `0x55` | — | "Authentication completed" notice from the MCU (BLE pairing flow). The module follows up with `0x54` carrying 0. | no |
| `0x31` | — | No action; replies "OK" | no |
| `0x66` | `A1` 1 byte enable, `A2` 2 bytes port | Start or stop the module's Modbus-TCP server | no |

#### MCU → ESP32: firmware-update and file-transfer commands

Only relevant if the replacement firmware is to carry firmware updates.

| Opcode | Purpose |
|---|---|
| `0x0F` | MCU reports update type, percentage and result (`A1`–`A3`) |
| `0x29`, `0x2A` | Start, then stream, a module firmware image supplied by the MCU (`0x2A` replies with `A1` = next packet index) |
| `0x30` | Debug/override of the update state machine (`A1`–`A3`) |
| `0x34` | Give the module a download URL and size for an update |
| `0x36` | Ask the module to check the cloud for updates. **No reply is sent.** |
| `0x37` | Set update type and version strings |
| `0x3D` | Ask the module to download a file over HTTP(S) for the MCU (`A1` chunk size, `A2` URL, `A3` timeout) |

#### ESP32 → MCU: messages the module originates

"Confirm" means the factory firmware waits for the MCU's reply and retries
(§6.3).

| Opcode | Fields | Meaning | Confirm | Seen in logs |
|---|---|---|---|---|
| `0x27` | `A1` 1 byte | Module status (0 at start of boot, 2 once initialised; other values ?) | yes | yes |
| `0x04` | `A1` BLE state, `A2` Wi-Fi state, 1 byte each | Connectivity changed | yes | yes |
| `0x06` | `A1` 1 byte | Account-binding status | yes | no |
| `0x26` | `A1`, `A2` 4 bytes each | Time sync (§6.5) | yes | yes |
| `0x14` | `A1` 1 byte | Result of the periodic cloud settings query (§6.5) | no | yes |
| `0x28` | `A1` 1 byte | A permit/flow-control flag for the MCU (exact meaning ?) | yes | no |
| `0x4E` | `A1` 2 bytes | BLE MTU changed | yes | no |
| `0x4F` | `A1` 1 byte | A flag related to keeping account-binding data (exact meaning ?) | yes | no |
| `0x54` | `A1` 1 byte | BLE authorisation state (exact meaning ?) | yes | no |
| `0x0A`, `0x12`, `0x35`, `0x3A` | — | Update status, update failure, download progress, "update available" | — | no |
| `0x0B`, `0x0C` | — | Start of, and data packets for, an MCU firmware transfer. Replies `0x80B`/`0x80C` drive the transfer. | — | no |
| `0x10`, `0x11` | — | Requests for the MCU's own log: its size, then its data. The answers arrive as `0x810` (`A1` size) and `0x811` (`A1`, `A2`). | — | no |
| `0x3E` | — | Chunks of a file downloaded on the MCU's behalf (`0x3D`) | — | no |
| `0x63` | `A1` 1 byte | Baud-rate change request (§6.7); reply `0x863` | yes | no |
| `0x67` | — | A Modbus-TCP request relayed to the MCU; the MCU's answer comes back as `0x867` | — | no |
| `0x83D` | status byte only | Late result of a file download, sent in reply form | no | no |

Replies from the MCU that the factory firmware acts on, beyond simply
matching them to a pending request: `0x80B`, `0x80C`, `0x810`, `0x811`,
`0x863`, `0x867`.

#### What a replacement firmware should implement

**[inferred]** — a suggested order of priority, since the MCU's reaction to a
missing reply has not been tested:

1. **Always:** `0x0D`, `0x39`, `0x1F`, `0x02` (boot exchange), `0x03` (30 s
   poll), and originate `0x27`. These are the only function-`0x10` messages
   the MCU sent unprompted in several hours of logs.
2. **To keep the power station's own controls working** (its Wi-Fi/BLE
   button, reset-network and unbind actions go through the MCU): `0x05`,
   `0x24`, `0x23`, `0x25`, `0x56`, `0x07`, and originate `0x04` when
   connectivity changes so the MCU can update its display. Without these the
   front-panel connectivity functions will do nothing, or the icon will be
   wrong.
3. **Cheap to answer correctly and harmless:** `0x22`, `0x4A`, `0x4B`,
   `0x32`, `0x31`, `0x38`, `0x3F`, plus originating `0x26` when the module
   has a trustworthy clock (the MCU may have no other time source).
4. **Only if the feature is wanted:** Wi-Fi provisioning by the MCU (`0x21`,
   `0x3B`, `0x3C`, `0x01`), Modbus-TCP (`0x66`, `0x67`/`0x867`), firmware
   update and file transfer (the third table), factory test (`0x20`).

For anything not implemented, the two defensible behaviours are to stay
silent (what the factory firmware does for unknown opcodes) or to reply with
status `1`. Replying `0` to a command that was not actually carried out is
the one thing to avoid.

### 6.7 Changing baud rate (only for MCU firmware transfer)

**[static]** ESP32 → MCU function `0x10`, opcode `0x63`, TLV `A1` = one byte:
`0` for 115200, `1` for 921600. Example request for 921600:
`FF 09 0D 00 03 01 10 00 63 A1 01 01 2B`. A reply with status 0 means the MCU
has switched; the ESP32 then reconfigures its own UART and holds off
transmitting for 50 ms. With no reply inside 3 s the factory firmware retries
once and then stays at 115200.

The older v0.2.4.6 image had no such message. It signalled the switch on
**GPIO2** instead: normally high, driven low when the ESP32 moved to 921600
(followed by a 300 ms pause), and returned high when it went back to 115200.

### 6.8 The `0x0F` / `0x401` status report (decoded from captures)

Unlike the rest of this document, this section comes from **frames captured by
a replacement firmware** running on the module of the test unit (MCU firmware
v1.1.4.1), not from the factory image. Field meanings were worked out by
changing one thing at a time (charging, an AC load, a USB-C load, running from
the battery) and comparing against values the same firmware already reads
from the MCU's other telemetry. Each row says how sure it is:

- **matched** — tracks an already-known reading value for value.
- **fits** — the numbers and their rate of change agree with the stated
  meaning, but there is no independent reading to compare with.
- **guess** — plausible only.

The evidence is two evenings and one nine-hour capture from one unit.

**The test unit is modified.** Its owner has wired an external battery pack,
about 2.4 times the capacity of the internal one, in parallel with the
internal battery. This is not a factory port; the C1000 Gen 2 has none. The
MCU and BMS do not know the pack exists, which matters for reading the
figures below:

- Everything in field 14 (battery current, remaining energy, charge and
  discharge totals, cell voltages) and the state of charge and remaining time
  describe the **internal battery only**.
- The AC, DC and USB power and energy figures describe the **whole unit**.
- So on this unit the battery figures and the output figures do not balance
  whenever the external pack is carrying part of the load. In one capture the
  unit reported about 260 W of AC output while the internal battery supplied
  about 100 W. The pack was disconnected for the first
  evening of captures, and there the two sides agreed to within conversion
  losses (a 1,417 W load drew about 1,500 W from the battery), as they should
  on an unmodified unit.

**Behaviour.** The MCU sends this frame unsolicited **every 10 seconds** while
it is awake. It is addressed to the cloud/app (route byte `0x1A`), so nothing
on the ESP32 has to answer it; the replacement firmware sent no reply and the
MCU kept sending.

**Frame layout.**

| Part | Content |
|---|---|
| Header | Function `0x0F`, flag bits clear, opcode `0x401`, origin `0x01` |
| TLV `A1` | 1 byte, route `0x1A` |
| TLV `A2` | **Two-byte little-endian length**, then a type byte `0x04`, then a Protocol Buffers message (about 275 bytes) |
| TLV `A3` | One-byte length, type byte `0x04`, then a NUL-terminated ASCII name (`charging_pps_series_c_0005` on the test unit) |

Two things to get right in a parser:

- `A2` carries a 16-bit length where `A1` and `A3` carry 8 bits. Only this one
  message was examined, so the rule that selects the wide length is not known;
  the type byte and the `A2` position are the only hints.
- The frame is 322 or 323 bytes depending on the values, because protobuf
  integers vary in width. Decode the protobuf; do not use fixed offsets.

**Protobuf fields.** Numbers are protobuf field numbers; `23.4` means field 4
inside the nested message in field 23. All integers are varints.

Live readings:

| Field | Meaning | Unit | Confidence |
|---|---|---|---|
| 1 | Product number, as text | — | matched |
| 23.1 | Battery state of charge | % | matched |
| 23.2 | Total output power, all ports | W | matched |
| 23.3 | AC output power | W | matched |
| 23.4 | Total input power, AC plus DC/solar. (With only the wall connected it equals AC input power; with the unit on battery and a DC source connected it equalled DC input power while AC input was 0.) | W | matched |
| 23.5 | DC/solar input power | W | matched |
| 23.6 | DC/solar input voltage: followed a bench supply at about 20 V and then 30 V, dipping slightly once it delivered power; 40 with nothing connected | 0.01 V | fits |
| 23.7 | Battery state: 0 idle, 1 discharging, 2 charging | — | fits |
| 15.8 | Reads 4096 (bit 12) while charging is being held off because the battery is at or above a charge limit set below 100 %; zero otherwise, including when the battery is full at 100 % | flag | fits (two episodes) |
| 23.8 | Remaining time (to full when charging, to empty when discharging) | 0.1 h | matched |
| 14.5 | Battery state of health | 0.1 % | matched |
| 14.2 | Remaining energy; moves in steps of 2 and reads 1000 at 100 % on the test unit | Wh | fits |
| 15.3, 15.4 | Battery pack voltage, two measurements about 0.2 V apart | 0.1 V | fits |

Field 14.1 is a 32-byte blob: sixteen little-endian 16-bit words.

| Word | Meaning | Unit | Confidence |
|---|---|---|---|
| 0 | Temperature (the one the app shows) | 0.1 K | matched |
| 2 | A second temperature; rises steadily under charge or load | 0.1 K | fits |
| 1 | Sits at 3000–3002; possibly a third temperature | 0.1 K | guess |
| 3 | Battery state: 0 idle, 256 discharging, 512 charging | — | fits |
| 4, 5 | Highest and lowest cell voltage | mV | fits |
| 15 | Battery current plus 30000; above 30000 is discharge, below is charge | 0.1 A | fits |
| 13 | 200 whenever the battery may charge; 0 while charging is held off (at a charge limit below 100 %, and when full). Likely the permitted charge current. | 0.1 A | guess |
| 12 | Zero except during the last few minutes of a charge to 100 %: 4 as the highest cell passed about 3.52 V, 84 as it reached about 3.57 V and the charger cut the current back, then 68 and 64, then 0 about a minute after charging ended. Probably a bitmask of cells being balanced, one bit per cell: only bits 2, 4 and 6 were ever set, the first appeared when the cells were about 55 mV apart, and they cleared one at a time as the spread closed. | bitmask | guess (one charge) |
| 6 | 0 until the battery reached 100 %, then 4 | flags | fits (one charge) |
| 8 | 5 until the battery reached 100 %, then 1 | — | unknown |
| 7, 9, 11 | Zero in every capture | — | unknown |
| 10, 14 | Constant 1026 and 10 | — | unknown |

Counters:

| Field | Meaning | Unit | Confidence |
|---|---|---|---|
| 14.3 | Cumulative battery charge | 0.1 Ah | fits |
| 14.4 | Cumulative battery discharge | 0.1 Ah | fits |
| 14.6 | Possibly the cycle count (215 on the test unit) | — | guess |
| 6.8 | Count of grid-loss events: went up by one at the moment the AC cord was pulled (seen twice), and did not change when time-of-use mode moved the unit onto the battery with the cord in | — | fits (two events) |
| 6.7 | Total time without grid: advanced once per full 10-minute interval with the cord out, and at no other time | 10 min | fits (two ticks) |
| 22 | Total running time; advances by one every 10 minutes in every state. On the test unit it equals the time since the unit was first put into service, to within a day. | 10 min | matched (owner's commissioning date) |
| 18.x / 19.x | Two copies of one eight-entry counter set; what selects the active one is unresolved — see below | | |
| x.1 | Time for which that set was the active one | 10 min | fits |
| x.2 | A time counter whose condition is only partly pinned down. It **ran** while charging from the grid (either set), and in time-of-use mode while discharging or idle with the cord plugged in and the charge limit at 100 %. It **paused** with the cord pulled (and resumed on reconnecting, keeping its part-interval), and with the cord in but the charge limit set below the current state of charge, so that the battery sat idle while the grid fed the load (it resumed when the limit was raised above the state of charge and charging restarted). "Grid-connected time" and "charging time" are each contradicted by one of these. The one reading that fits all of them is "grid present and battery below its charge limit", which was then borne out by a nine-hour capture: the counter stood still for all 26 ticks while the battery sat at 100 % (first passing grid power to a load, then for an hour of a peak period before the state of charge dropped), and advanced on every one of the following 28 ticks once the battery was below 100 %, discharging with the cord in. | 10 min | fits |
| x.3 | AC input energy | Wh | fits |
| x.4 | AC output energy (pass-through and battery-fed alike) | Wh | fits |
| x.5 | A time counter that advanced on every tick observed: charging, discharging, idle, any load, grid present or absent, above a charge limit, and full at 100 %. Its lifetime total is about half of x.1. | 10 min | unknown |
| x.7 | DC/solar input energy: never moved until a DC source was connected, then advanced at the rate the input power predicts (one count per 100 s at 37 W, per 25 s at about 140 W) | Wh | fits |
| x.6 | Never moved; no DC output load was connected during the captures. Possibly DC output energy. | Wh? | guess |
| x.8 | USB output energy | Wh | guess (a handful of ticks) |

**What selects the active set is not settled.** Only one set's energy
counters advance at a time, and entry 1 of the two sets adds up to field 22 to
within about half a day, so they are two parts of one total. On the test
unit, which has spent nearly all its life in time-of-use mode running from
the battery about 8 hours a day, field 18 holds about 333 days and field 19
under 6. What was observed:

| Situation | Set whose energy counters advanced |
|---|---|
| Time-of-use mode, schedule covering all 24 hours, charging from the wall (the unit's clock may have been wrong at the time, so which period it believed it was in is uncertain) | 18 |
| Standard mode, charging from the wall, with and without AC load | 19 |
| Time-of-use mode, inside a scheduled period (peak), running from the battery | 18 |
| Time-of-use mode, at an hour the edited schedule no longer covers, charging from the wall with AC load | 19 |
| Same load and wall power, after adding an off-peak slot covering the current hour | 18 |
| Same again, with that slot changed from off-peak to the mid tier | 18 |
| Switched back to standard mode, same load and wall power | 19 |

This rules out a split by usage mode (19 advanced in both modes) and a split
by power source (18 has advanced while charging from the wall, and holds a
lifetime AC input total far too large for battery-only operation). What fits
every row is: **set 18 counts while a time-of-use schedule period of any tier
(peak, mid or off-peak) is in effect; set 19 counts when none is** — in standard mode, or in
time-of-use mode at an hour the schedule leaves uncovered. The owner's usual
schedule covered all 24 hours, which explains why set 18 holds nearly the
whole life of the unit. A prediction made from this rule was then checked: with the unit in
time-of-use mode at an uncovered hour, the next 10-minute tick advanced 19.1
and left 18.1 unchanged. Adding an off-peak slot that covers the current hour, with
the load and wall power unchanged, then moved the energy counting from set 19
back to set 18 within seconds. This still rests on one evening of captures on
one unit. Fields 20 and 21 have a similar shape but stayed all zero in every
tier and mode tried, so they are not per-tier sets; what they are is not
known.

The time counters accumulate in finer steps than they report. On the
10-minute tick after a change of set, the results seen were: counters in both
sets advancing, one counter skipping, and (after an interval split about 4
and 6 minutes between the sets) nothing advancing in either. A single tick
just after a change is therefore not evidence about what a counter measures.
Counters within one set are also out of step with each other: x.1, x.2 and
x.5 of the unscheduled set each advanced three times over the same evening,
but not always on the same tick.

Not decoded:

| Field | Seen |
|---|---|
| 2 | Empty |
| 15.1 | Constant 1039 |
| 20, 21 | Nine zeros each in every capture, including with USB-C and AC loads; not per-port power |
| 23.9, 23.10 | Constant 1141, 296 |
| 24 | Eighteen entries, all constant (mostly 0 and 1) |

Cautions:

- **No AC voltage or frequency.** Nothing in this message tracks the mains
  voltage; none of the undecoded values moved when the charge rate was
  switched between about 200 W and 600 W. According to the owner's
  decoding of the other telemetry (the `0x421` push and the `0x900` reply to
  a `0x100` query), those carry instantaneous power per port and port
  on/off states but no voltages or currents either. The only voltages the
  MCU reports are the battery's and the DC input's, both in this message;
  DC input current has to be derived from power and voltage.
- **DC input voltage appears before DC input power.** With a source
  connected and the battery at 100 %, 23.6 showed the voltage for about three
  minutes while 23.5 stayed at zero, even though the battery was supplying a
  50 W load. Power was only drawn once the state of charge dropped below
  100 %. A non-zero voltage is therefore the way to tell that a source is
  connected.
- **No per-port power.** A USB-C load changes only the total in 23.2. Per-port
  figures have to come from the MCU's other telemetry (`0x421`, or the reply
  to a `0x100` query).
- **Small AC loads read as zero.** A load of about 12 W raised AC input power
  but left AC output power at 0; a 50 W load was reported correctly.
- **The first frame after a state change is unreliable** for remaining time
  (values such as 1490 or 10923 for one frame before it settles).
- **AC output energy is not battery throughput.** x.4 counts everything
  delivered at the AC outlet, including pass-through from the wall, so it is
  several times larger than the battery discharge counter 14.4 on a unit that
  spends most of its day in pass-through.

## 7. Debug UART (UART0)

**[static] [log]** UART0 on the default pins (GPIO21 TX, GPIO20 RX), 115200
8N1, carries the ROM boot banner, the ESP-IDF log and an interactive console
with an `esp32>` prompt, gated by a password. It is independent of the MCU
link. The console emits a cursor-position query at start-up, which makes some
terminal programs appear to hang.

While the module is in light sleep (MCU asleep, GPIO4 low) the console output
is visibly corrupted — a useful tell-tale that the chip is sleeping.

## 8. Factory flash layout

What the factory firmware keeps where, for anyone taking a backup or restoring
one. Contents of the factory data areas are deliberately not described here.

Flash is 4 MB (0x400000). **[static]** from the dumped image unless noted.

### 8.1 Partition table (at 0x8000)

| Name | Type | Offset | Size | Contents |
|---|---|---|---|---|
| (bootloader) | — | 0x000000 | 32 KB reserved, ~12 KB used | Factory bootloader |
| (partition table) | — | 0x008000 | 4 KB | |
| `nvs` | data / nvs | 0x009000 | 24 KB | Factory data, unique to the unit |
| `phy_init` | data / phy | 0x00F000 | 4 KB | Factory data, unique to the unit |
| `ota_0` | app | 0x010000 | 1536 KB | Application slot; holds factory v0.2.4.6 |
| `ota_1` | app | 0x190000 | 1536 KB | Application slot; holds factory v0.2.9.6, the one booted on the test unit |
| `otadata` | data / ota | 0x310000 | 8 KB | Boot-slot selector |

There is no `factory` app partition and no spare data partition. The table
ends at 0x312000; the remaining 952 KB of flash is used by the factory
firmware **outside** the partition table, at fixed addresses (§8.2).

### 8.2 Regions outside the partition table

The factory firmware reads and writes these directly by address. They are
invisible to ESP-IDF partition APIs and to tools that only look at the table,
so a backup of the partitions alone misses them.

| Range | Size | Use by factory firmware |
|---|---|---|
| 0x312000 – 0x3A8000 | 600 KB | Staging area for a downloaded MCU firmware image before it is sent over the UART. Held a staged image on the test unit. Not secret, and the factory firmware can download it again. |
| 0x3A8000 – 0x3B0000 | 32 KB | Start of the factory firmware's private storage area; erased (all `0xFF`) on the dumped unit. Purpose not determined. |
| 0x3B0000 – 0x3F0000 | 256 KB | Device log history |
| 0x3F0000 – 0x3F8000 | 32 KB | **Factory-provisioned, per-device credentials. Not recoverable if lost.** |
| 0x3F8000 – 0x400000 | 32 KB | **Device configuration and identity store** |

The last two regions, together with `nvs` and `phy_init`, hold material that
is unique to the unit and that the factory firmware needs in order to work:
provisioning data, credentials, device configuration and radio calibration.
Some of it was written at manufacture and cannot be regenerated.

### 8.3 Replacing the firmware

The replacement firmware in this repository is installed by erasing the whole
flash and writing a complete image: its own bootloader, partition table and
application. Nothing of the factory layout is kept, and the replacement needs
none of the factory data. What matters is therefore the backup:

1. **Take a full 4 MB flash dump before the first write**, covering
   0x000000 – 0x400000 rather than only the partitions, and keep it. Written
   back in full, it restores the unit exactly. It is the only way to return to
   the factory firmware, because the per-device data in §8.2 cannot be
   obtained anywhere else.
2. **Keep the dump private.** It contains the unit's credentials and its
   stored Wi-Fi settings.
3. **Do not enable flash encryption or secure boot.** Both burn eFuses and are
   irreversible; either would make the factory images unbootable and the dump
   useless. The dumped application images are readable in plaintext, so flash
   encryption is not enabled on the test unit, and neither the bootloader nor
   the boot log shows signs of secure boot. The eFuses themselves were not
   read, so confirm with `espefuse.py summary` before relying on this.

## 9. Not yet known

These need a logic analyser on the board or an experiment with a test
firmware:

1. **What the MCU does with GPIO5.** Whether a missing heartbeat makes it
   reset or power-cycle the module, and how long it tolerates silence.
2. **The electrical detail of the GPIO10 wake** — the two firmware versions
   together imply one edge of either polarity is enough, but the MCU's actual
   detection (edge interrupt vs. sampling) and minimum timing are unmeasured.
   The factory pattern (invert, wait 1 ms, check GPIO4) is known to work.
3. **How the module is powered and reset.** The ESP32 has no say in it; the
   boot log shows a plain power-on reset. Whether the MCU switches the
   module's supply or drives its EN pin is unknown.
4. **What the MCU does if the module never answers** the boot exchange or the
   30 s poll.
5. **The MCU's value for frame byte 5**, and the meaning of that byte in
   general. It is ignored on receive, so `0x01` is a safe value to send.
6. **Board-level access**: where UART0, the strapping pins and USB (GPIO18/19)
   are physically reachable, and the connector pinout between the module and
   the main board.
7. **Whether the MCU still listens to GPIO2**, the legacy baud-select line.
8. **Other MCU firmware versions.** The older ESP32 image in the other flash
   slot (v0.2.4.6) was checked and uses the same pins: UART on GPIO7/6 at
   115200, GPIO5 and GPIO10 as outputs, GPIO4 as the pulled-down wake input.
   Its differences are the single-edge wake and the GPIO2 baud-select line
   noted above. MCU firmware other than v1.1.4.1 was not observed at all.
