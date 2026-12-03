# Solar carrier PCB for the XIAO nRF52840 + Wio-SX1262 Meshtastic kit

![Top of the board](docs/render_top.png)

A small carrier board that turns the **Seeed Studio XIAO nRF52840 + Wio-SX1262 kit**
(SKU 102010710) into an off-grid Meshtastic node: a solar panel charges four parallel
Li-ion cells through a **TI BQ25798** MPPT charger, and the kit plugs straight onto the board.

Use it with the **`solar-v…` firmware releases** from this repository (branch
[`solar-carrier`](../../../tree/solar-carrier)). The firmware talks to the charger over I2C, so you
get battery %, solar/battery telemetry and automatic recovery after a flat night.

> [!WARNING]
> **Status: first batch being assembled (December 2026).** The design passes KiCad's
> electrical and layout checks, but it has not been run in the field yet. The open
> points are listed under [Not tested yet](#not-tested-yet).

---

## What it does

- **Solar charging with MPPT.** The BQ25798 is a buck-boost charger, so a 5 V panel and a "12 V"
  panel both work. It tracks the panel's best operating point.
- **Big battery.** Four 1-cell Li-ion batteries in parallel (1S4P, e.g. 4 × 2000 mAh), each on
  its own JST-PH socket with its own replaceable **2 A fuse**.
- **Powers the kit.** The charger's system output feeds the XIAO's 5V pin through an ideal diode
  (LM66100). That diode stops the XIAO's USB port from back-feeding the charger.
- **Input protection.** Reverse-polarity P-FET, 24 V TVS diode, 10 V gate zener.
- **Temperature limit.** A 10 kΩ NTC on the board controls charging by temperature (the
  charger's standard JEITA profile). It measures the board, not the cells:

  | Board temperature | Charging |
  |---|---|
  | below −10 °C | stopped |
  | −10 to 0 °C | **solar firmware only:** slow "cold charging", 0.1 A total, only to 4.0 V. Without it (or with `bq cold off`): stopped, restarts at ~3 °C |
  | 0–10 °C | 20 % of the set current |
  | 10–45 °C | normal, to 4.2 V |
  | 45–60 °C | full current, but only to 3.8 V |
  | above 60 °C | stopped |

  The node keeps running from the battery at any temperature; only charging stops. Charging
  below 0 °C is outside most 18650 specs: the small current and the 4.0 V limit keep the risk of
  lithium plating low, not zero, so cold charging can be switched off. The bands from 0 °C up,
  and cold charging, can be changed remotely, see
  [Remote settings over the mesh](../README.md#remote-settings-over-the-mesh). With this board's
  NTC network the chip's own thresholds sit about 1–2 °C above the nominal values shown.
- **Extras.** An I2C header for sensors, a GPS header, a WAKE button, and an optional charge LED.

## Specifications

| | |
|---|---|
| Board | 54 × 56 mm, 2 layers, 1.6 mm, 4 × M3 mounting holes |
| Solar input | **3.6–24 V** operating (charger starts at ~3.4 V, stops above ~25.7 V, absolute max 30 V) |
| Recommended panels | 5–6 V up to "12 V" panels (open-circuit voltage ≤ ~21–22 V) |
| Input current limit | ~1.45 A (set by resistors on ILIM_HIZ) |
| Battery | 1 cell (1S) Li-ion, up to 4 in parallel, 4.2 V charge voltage |
| Charge current | 1.5 A total with the solar firmware (1 A from the PROG resistor alone) |
| Idle current | ~12 mA at 4 V (measured), short ~130 mA bursts when transmitting |
| Runtime without sun | ~11 days on 4 × 1500 mAh cells at a pessimistic 20 mA average |
| Charger I2C address | 0x6B (fixed) |
| Kit connection | 2 × 1×7 female headers, 2.54 mm pitch, rows 15.24 mm apart |

### Choosing a solar panel

- Any panel whose **open-circuit voltage (Voc) stays below 24 V** works. A Voc around 6–22 V is ideal.
- Panels get ~10 % higher voltage on cold mornings. A "12 V" panel with Voc 21.6 V is fine.
  A "24 V" panel (Voc 36–44 V) will damage the board.
- The board draws at most ~1.45 A from the panel. A 5–20 W panel is a sensible size.

### Batteries

- Use **protected** 1-cell Li-ion/LiPo batteries of the **same type and charge level**. They're
  connected in parallel.
- Use 2-pin **JST-PH 2.0 mm** plugs. JST-PH polarity is **not standardised** between sellers: check
  every plug against the **+ / −** marks next to BAT1–BAT4 before plugging it in.
- Each socket has its own 2 A fuse (2410 size, in a clip-in holder), so a shorted cell only blows
  its own fuse. Keep a few spare fuses.
- You can run with 1 to 4 cells.

---

## Connections

| Silkscreen | What | Notes |
|---|---|---|
| **SOLAR + / −** | Solar panel | Two large wire pads on the bottom edge. Solder the panel wires directly. |
| **BAT1–BAT4 + / −** | Battery sockets | JST-PH 2-pin, each behind a **FUSE 2A** |
| **XIAO nRF52840 + Wio-SX1262** | Kit sockets | Plug the kit in with its **USB** end where the silkscreen says USB (the 5V and D0 marks show the orientation) |
| **I2C**: GND, 3V3, SDA, SCL | Sensor header | 2.54 mm pads. SDA = XIAO D6, SCL = XIAO D7, 4.7 kΩ pull-ups on board. Shared with the charger (0x6B). |
| **GPS**: 3V3, TX, RX, GND | GPS header | 2.54 mm pads. **TX/RX are from the XIAO's side**: GPS module RX → **TX**, GPS module TX → **RX**. Power comes through the **GPS PWR** jumper. |
| **NFC1 / NFC2** | GPS wire pads | Two pads next to the kit; see [The two NFC wires](#the-two-nfc-wires) |
| **WAKE** | Button | Wakes the charger (BQ25798 QON pin) |
| **LED EN** | Solder jumper | Bridge it to enable the **CHG** charge LED (costs 1–2 mA, so off by default) |
| **GPS PWR** | Solder jumper | Bridge it to power a GPS module from 3V3 (a GPS draws 20–40 mA, so off by default) |

### The two NFC wires

The firmware puts the GPS serial port on the XIAO's **NFC1/NFC2** pads, because D6/D7 are used for
I2C. Those pads are on the underside of the XIAO and the kit's sockets don't carry them, so you
solder two thin wires (~30 AWG):

| XIAO pad (underside) | Board pad | Signal |
|---|---|---|
| **NFC1** (P0.09) | **NFC1** | XIAO TX → GPS RX |
| **NFC2** (P0.10) | **NFC2** | GPS TX → XIAO RX |

Only needed if you use a GPS.

---

## Ordering the board

The `production/` folder has everything JLCPCB needs:

| File | Upload as |
|---|---|
| `GERBER-solar_meshtastic_carrier.zip` | Gerber files |
| `BOM-solar_meshtastic_carrier.csv` | Bill of materials (assembly) |
| `CPL-solar_meshtastic_carrier.csv` | Pick-and-place / CPL (assembly) |

Settings that work with **Economic** PCB assembly:
- 2 layers, 1.6 mm, FR-4, **1 oz** copper (2 oz forces Standard assembly)
- **Lead-free HASL** (OSP isn't allowed with Economic)
- No castellation, edge plating or panelising. Check the board size reads **56 × 54 mm**.
- Top-side assembly. You can assemble only some of the boards (e.g. 2 of 5).

At the BOM step, **un-tick** the parts you'll solder yourself (they're cheaper loose, and some are
hard for the assembler): **L1, F1–F4, J2–J5, J6, J7**. Order them separately, e.g. from LCSC:

| Part | LCSC | Per board |
|---|---|---|
| Inductor 2.2 µH 3.7 A, SMNR5040-2R2MT (5 × 5 mm) | C9941 | 1 |
| Fuse holder XF-155 (SMD, 2410 fuses) | C41371860 | 4 |
| Fuse 2 A, 2410, MF2410F2.000TM | C83797 | 4 (+ spares) |
| JST-PH 2-pin vertical socket, B2B-PH-K-S | C131337 | 4 |
| 1×7 female header, 2.54 mm, 8.5 mm tall | C2832270 | 2 |

You also need: the XIAO nRF52840 + Wio-SX1262 kit with antenna, 1–4 protected Li-ion cells with
JST-PH plugs, a solar panel and wire, 4 × M3 screws/standoffs, and some thin wire for the NFC pads.

## Assembly

1. **Inductor L1** first. Its pads are underneath it, so use flux and heat the pads from the side
   (or use hot air).
2. **Fuse holders F1–F4**, then clip in the 2 A fuses.
3. **JST-PH sockets J2–J5.** Check polarity with one of your battery plugs **before** plugging in a cell.
4. **Kit sockets J6/J7.** Plug the kit into them while soldering so they stay straight and aligned.
5. **NFC wires** (only with GPS), see above. Check where NFC1/NFC2 are on your XIAO first.
6. Bridge **GPS PWR** if you fit a GPS, and **LED EN** if you want the charge LED.

## Firmware

1. Open the [solar builds](https://github.com/aljaz77/Meshtastic-XIAO-nRF52840-Wio-SX1262-Kit-I2C-firmware-2.8.0.2/releases?q=solar-v&expanded=true) on this repository's Releases page and take the
   release titled **"Solar carrier (newest)"**. Use the file
   `solar-firmware-seeed_xiao_nrf52840_kit_i2c-<version>-<build>.uf2`. (The plain `v…` releases
   are for kits without this board; they have no charger driver.)
2. Plug the XIAO into USB (on or off the board), double-tap its reset button and copy
   the `.uf2` file onto the USB drive that appears.
3. In the Meshtastic app, turn on **power metrics** in the Telemetry settings to see solar input
   (ch1), battery (ch2) and system (ch3) voltage and current.

What the solar firmware does on this board:
- Reads battery voltage, %, charging and "external power" from the charger.
- Turns MPPT back on every morning. The charger switches it off every night.
- After a **low-battery shutdown**, sleeps and checks the charger every 10 minutes, then reboots by
  itself once the battery is back above 3.6 V. No reset button needed after a flat night.

See the [firmware README](../README.md) for settings, such as charge current or LiFePO4.
You can also change the charger settings remotely from another node with direct messages such as
`bq status` or `bq ichg 1200`: see
[Remote settings over the mesh](../README.md#remote-settings-over-the-mesh).

## First power-up

Do these in order and stop at the first surprise:

1. **No kit, no cells.** With a multimeter, check that SOLAR+, the battery + pads and the XIAO 5V
   socket pin aren't shorted to GND.
2. **Bench supply on SOLAR** (e.g. 12 V, 200 mA current limit), no cells, no kit. The XIAO 5V socket
   pin should read about 3.5–3.7 V. Briefly reverse the supply leads: nothing should happen
   (reverse protection).
3. **One cell.** Check that it starts charging (the supply current goes up).
4. **Plug in the kit** with the solar firmware, connect USB and open a serial log (e.g. `meshtastic
   --noproto`). Look for
   `BQ25798 solar charger found at 0x6b (part info 0x19, 1-cell)` and a status line once a minute,
   such as `BQ25798: bat 3912mV 250mA | in 18230mV 90mA | ...`. Compare the battery voltage with
   your multimeter.
5. Add the other cells, connect a real panel outdoors, and leave it running over a night. In the
   morning the log should show `BQ25798: panel back, MPPT re-enabled`.

---

## Not tested yet

- The input current limit (~1.45 A) and the input protection haven't been measured.
- The XIAO's 3.3 V supply headroom when the battery is low (it is fed through the ideal diode)
  hasn't been measured.
- Current draw while the firmware waits for sun after a low-battery shutdown hasn't been measured.
- The NTC sits on the board, not on the cells, so it measures board temperature.
- Charging at the full 1.5 A hasn't been measured yet (only ~0.6 A into a nearly full cell).
- The XIAO sees its 5V pin as "USB connected" all the time. The solar firmware uses the charger's
  power-good signal instead; other firmware will think it is always on USB power.
- Stock KiCad footprints and the imported LCSC footprints were checked for pin order, not
  re-measured against every datasheet drawing.

## Files

| Path | What |
|---|---|
| `kicad/` | KiCad 10 project: `solar_meshtastic_carrier.kicad_pro` / `.kicad_sch` / `.kicad_pcb` |
| `kicad/libs/` | Project-local symbols, footprints and 3D models (imported from LCSC/EasyEDA) |
| `production/` | Gerbers, BOM and CPL for JLCPCB |
| `docs/schematic.pdf` | Schematic |
| `docs/render_top.png` | Top render |

Open `kicad/solar_meshtastic_carrier.kicad_pro` in **KiCad 10** or newer. The libraries are
referenced relative to the project, so nothing needs installing.
