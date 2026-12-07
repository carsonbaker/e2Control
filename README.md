e2Control
=========

A Zigbee controller for a pair of [Lunos e2](https://www.lunos.de/) heat-recovery fans, built
around a Seeed XIAO ESP32C6. The fans reverse direction every 55 seconds to recover heat,
and you can control them from Home Assistant or any other Zigbee coordinator.

![3D rendering of the populated PCB](board-3d.jpg)

Features
--------

- **Fan on/off, fast/slow, and ventilation mode** over Zigbee.
- **Heat-recovery mode** (the default): the fans reverse every 55 s, the standard interval
  for the e2 Short. **Ventilation mode** stops the reversing so the fans keep moving air in
  one direction.
- **Works without a network.** The fans start as soon as the board is powered, and Zigbee
  joins in the background.
- **Settings are kept** through power cuts: on/off, speed and mode are saved to flash.
- **Local button** to switch speed and to factory-reset Zigbee.
- **Status LED and buzzer**: the LED blinks until the board joins a network, and the buzzer
  chirps at power-up and on button presses.

Repository layout
-----------------

| Path | What it is |
| --- | --- |
| `e2Control/e2Control.ino` | Firmware (Arduino sketch) |
| `e2Control.kicad_pro`, `.kicad_sch`, `.kicad_pcb` | KiCad schematic and PCB |
| `board-3d.jpg` | Render of the assembled board |

Hardware
--------

### How it works

12 V comes in on the screw terminal. It passes through a Schottky diode (reverse-polarity
protection) to an MPM3610 buck module, which powers the XIAO at 3.3 V.

The XIAO drives a 5 kHz PWM signal on `D10`. Two BC548 stages turn it into 12 V-level
control signals on terminal pins 1 and 2. Pin 2 is the inverse of `D10` and pin 1 is the
inverse of pin 2, so the two outputs are always opposite. That is what makes the two fans
of a pair blow in opposite directions.

A duty of 50 % means stopped. Above 50 % one fan blows in and the other out; below 50 %
they swap.

### Screw terminal (J5)

| Pin | Signal |
| --- | --- |
| 1 | Fan control output A |
| 2 | Fan control output B (inverse of A) |
| 3, 4, 5 | GND |
| 6, 7, 8 | +12 V |

Connect the 12 V supply to one +12 V and one GND pin. Then connect each fan's power to the
remaining +12 V and GND pins, and its control wire to output A or B. Check your fans'
wiring before powering up.

### Bill of materials

| Ref | Qty | Part | Link |
| --- | --- | --- | --- |
| U (J1/J2 sockets) | 1 | Seeed XIAO ESP32C6 | [Amazon](https://www.amazon.com/ESP32C6-Supports-Bluetooth-802-15-4-Microsoft/dp/B0DRNW9LJM/) |
| — | 2 | 1×7 female header, 2.54 mm (for the XIAO) | |
| MPM3610 | 1 | Adafruit MPM3610 buck converter (3.3 V) | [Adafruit 4739](https://www.adafruit.com/product/4739) |
| — | 1 | 1×4 female header, 2.54 mm (for the MPM3610) | |
| J5 | 1 | 8-pin screw or Wago terminal, 5 mm pitch | [Digi-Key](https://www.digikey.com/en/products/detail/amphenol-anytek/VI0801550000G/2261365), [alt](https://www.digikey.com/en/products/detail/amphenol-anytek/QT08ASB83H0000G/25618859) |
| Q1, Q2 | 2 | BC548 NPN transistor, TO-92 | [Digi-Key](https://www.digikey.com/en/products/detail/diotec-semiconductor/BC548B/22191318) |
| D2 | 1 | 1N5819 Schottky diode | [Digi-Key](https://www.digikey.com/en/products/detail/stmicroelectronics/1N5819/1037326) |
| BZ1 | 1 | TDK PS1240P02BT passive piezo buzzer | [Digi-Key](https://www.digikey.com/en/products/detail/tdk-corporation/PS1240P02BT/935924) |
| R1, R6 | 2 | 150 Ω resistor, axial | |
| R2, R3, R5 | 3 | 10 kΩ resistor, axial | |
| R4 | 1 | 220 kΩ resistor, axial | |
| — | 1 | Momentary push button, optional (see below) | |

### Button

The firmware reads a button on `D3`, wired to GND (the internal pull-up is used). The PCB
has no footprint for it, so solder a button between the XIAO's `D3` pin and GND if you want
local control and factory reset.

Firmware
--------

### Building and flashing

1. Install the [Arduino IDE](https://www.arduino.cc/en/software) and add the **esp32 by
   Espressif** board package, version 3.x (Boards Manager).
2. Open `e2Control/e2Control.ino`.
3. Set the Tools menu:
   - **Board:** XIAO_ESP32C6
   - **Zigbee mode:** Zigbee ED (end device)
   - **Partition Scheme:** Zigbee 4MB with spiffs
4. Connect the XIAO over USB and upload. Serial output is at 115200 baud.

### Pairing

1. Put your coordinator into pairing mode (in Home Assistant: *Add device*).
2. Power the board. A new board starts looking for a network straight away. The LED blinks
   until it joins, then stays on.
3. It appears as **Bollweevil Inc e2Control** with three on/off endpoints:

| Endpoint | Name | On | Off |
| --- | --- | --- | --- |
| 1 | Fan | Fans running | Fans stopped |
| 2 | Speed | Fast (80 %) | Slow (10 %) |
| 3 | Ventilation | Ventilation mode (no reversing) | Heat recovery (reverse every 55 s) |

Changing the speed also turns the fan on.

To pair with a different coordinator, hold the button for 3 seconds. The board beeps,
forgets its network and reboots, ready to pair again.

### Button and LED

| Action | Result |
| --- | --- |
| Short press | Toggle fast/slow (turns the fan on if it was off) |
| Hold 3 s | Zigbee factory reset and reboot |

| LED | Meaning |
| --- | --- |
| Blinking | Not connected to a Zigbee network (the fans still run) |
| Steady | Connected |

### Defaults

On first power-up the fans run on slow in heat-recovery mode. After that, the board starts
with whatever was last set. Speeds, the reversing interval and pins are constants at the top
of the sketch.
