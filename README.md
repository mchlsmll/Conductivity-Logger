# CondLogger: EX2000RS + TCS3020 → ESP32-S3 → Wi-Fi dashboard + CSV

The TCS3020 probe stays wired to the EX2000RS, which keeps its own display, calibration, relays and 4–20 mA output. The ESP32-S3 sits on the EX2000RS's **isolated RS-485 port** as a Modbus RTU master. It does three things:

* polls the main value, temperature, status and alarm bits at **1 Hz**
* appends every sample to a **CSV on its own flash**, ready to load straight into pandas, Excel or MATLAB
* serves a **live dashboard** over Wi-Fi with a chart, stats, file downloads and an unlimited-length browser recording

```
 TCS3020 ──9 leads──▶ EX2000RS ──RS-485 (Modbus RTU)──▶ MAX3485 ──UART──▶ ESP32-S3 ──Wi-Fi──▶ browser
 (in-line in pipe)    (100–240 VAC, display,               3.3 V          (LittleFS CSV,       live chart,
                       cal, relays, 4–20 mA)              transceiver      web server)         CSV download
```

> **Power:** the EX2000RS is powered from **100–240 VAC** (manual §3.3, terminals L/N). No part of this design needs 24 V. The ESP32 side runs from an ordinary 5 V USB supply (see §2). Have someone qualified do the mains wiring, and run the low-voltage RS-485 cable separately from the mains and relay wiring.

---

## 1. Facts taken from the EX2000RS manual

| Item | Value | Manual § |
|---|---|---|
| Modbus defaults | **RTU, 19200 baud, Even parity, 1 stop bit, ID 1** | 4 (factory settings) |
| Read function | FC03 for registers, FC01 for alarm bits | 9.2 |
| `0x0031` | Status, USHORT (0 = Hold, 1 = Measuring) | 9.2 |
| `0x0032–0x0034` | Unit string, 6 ASCII characters | 9.2 |
| `0x0035–0x0036` | **Main value**, FLOAT (conductivity, concentration, TDS or salinity, following the transmitter's mode) | 9.2 |
| `0x0037–0x0038` | **Temperature °C**, FLOAT | 9.2 |
| `0x0040–0x0041` | Cell constant, FLOAT | 9.2 |
| Coils `0x0070–0x0078` | Lo alarm, Hi alarm, mA high, mA low, temperature out of range, measurement out of range, RLY1, RLY2, wash | 9.2 |
| FLOAT word order | **Low word first** (CDAB). 25.1 °C arrives as `CC CD 41 C8` | 9.2 note 2 |
| Address offset | None. The manual's frame `01 03 00 37 00 02 75 C5` reads temperature at 0x0037 | 9.3 |
| Response time | Can be longer than 0.5 s | 9.1 note 6 |

The CRC and float decoding in the firmware were checked against the example frame in §9.3: the CRCs `75 C5` and `65 5A` both match, and the payload decodes to 25.1 °C.

The spec table notes Modbus as "Conductivity and Concentration only". If you switch the transmitter to TDS or salinity mode, check that 0x0035 still updates.

---

## 2. Circuit

```
                 5 V USB charger, ≥ 1 A
                            │ USB-C cable
                            ▼
 ┌──────────────────────── ESP32-S3-DevKitC-1 (N8R8) ─────────────────────┐
 │  USB-C ◀── 5 V                  GND ──┬──────────────────────────────┐ │
 │  3V3 ──┬──────────────┐               │                              │ │
 │        │              │               │                              │ │
 │  GPIO17 (TX) ──────────────▶ DI       │                              │ │
 │  GPIO18 (RX) ◀───────────── RO        │                              │ │
 │  GPIO8 (DE) ───────────┬──▶ DE        │                              │ │
 │                        └──▶ /RE       │                              │ │
 └────────────────────────────────────────────────────────────────────────┘
                          │    U2 MAX3485 / SP3485 / THVD1450 (3.3 V part!)
                          │    VCC ◀── 3V3      GND ── GND
                          │
                R1 680 Ω  │ 3V3                       to EX2000RS rear terminals
                  ┌───────┘                           (shielded twisted pair)
   A (non-inv) ───┼──────────┬──── R3 120 Ω ──┐
                  │          │                │   A ───────────────▶ D+(B)
                  │      D2 SM712             │   B ───────────────▶ D-(A)
                  │      (TVS, A/B→GND)       │   GND ─────────────▶ G
   B (inv) ───────┼──────────┴────────────────┘   shield ── G (EX2000RS end only)
                  │
                R2 680 Ω to GND (on B)
```

**Watch the polarity:** the EX2000RS labels its non-inverting line **D+(B)**, but most transceiver chips call the non-inverting pin **A**. Connect by polarity, not by letter: transceiver **A → D+(B)** and **B → D-(A)**. If the dashboard shows "No response" and everything else checks out, swap these two wires first. Swapping them won't damage anything.

**Why the parts are there:**
* **R1/R2** are 680 Ω bias resistors. They hold the bus in a known idle state so the receiver doesn't pick up noise as data. Many breakout boards already include them, typically 20 kΩ, which is fine for a short single-drop link.
* **R3** is a 120 Ω terminator, needed only above about 10 m of cable. With a long run, fit one at each end.
* **D2** is a TVS diode. It clamps surges on the bus, which matters near pumps and VFDs.
* **G → transceiver GND** gives the bus a common reference. The EX2000RS port is galvanically isolated, so this does not form a mains ground loop.
* **Use a 3.3 V transceiver.** A classic 5 V MAX485 module drives RO at 5 V into GPIO18, which is above the ESP32-S3's pin rating.

### Power

| Part | Power source |
|---|---|
| EX2000RS | 100–240 VAC on terminals 8 (N) and 10 (L) |
| TCS3020 probe | None of its own. The EX2000RS drives it through terminals 11–19. |
| ESP32-S3 DevKit | 5 V into its USB-C port. The board's regulator makes 3.3 V. |
| RS-485 transceiver | 3.3 V from the DevKit's 3V3 pin |

* **Use one power source at a time.** Use USB-C alone, or a regulated 5 V into the 5V pin alone, never both.
* **Plugging into a laptop is fine.** USB from a PC can power the board while you watch the serial output. The EX2000RS's RS-485 port is isolated, so this doesn't create a ground loop with the mains-powered transmitter.
* **A panel with only 24 VDC:** use a 24 V→5 V buck converter (≥ 1 A, e.g. Pololu D24V10F5) into the 5V pin, with a 1 A fuse and a reverse-polarity diode on the input.

### Bill of materials

| Ref | Part | Notes |
|---|---|---|
| — | ESP32-S3-DevKitC-1-**N8R8** | 8 MB flash. The partition table gives about 4.9 MB of log space. |
| U2 | MAX3485 / SP3485 / TI THVD1450 breakout | 3.3 V supply. DE and /RE are tied together. |
| — | 5 V USB charger, ≥ 1 A, and a USB-C cable | Powers the ESP32. Wi-Fi transmit peaks reach about 350–500 mA, and a weak supply causes resets. |
| D2 | SM712 TVS | RS-485 surge protection |
| R1, R2 | 680 Ω | Bus bias. Leave out if the breakout already has bias resistors. |
| R3 | 120 Ω | Only if the cable is longer than about 10 m |
| — | Shielded twisted pair, e.g. Belden 3105A | Shield goes to G at the EX2000RS end only |
| — | Small IP65 enclosure, cable glands | Keep separate from the mains compartment |

### Choosing the RS-485 transceiver (U2)

The ESP32-S3 has no RS-485 hardware. Its UART pins output single-ended 3.3 V logic, while RS-485 is a differential pair. A **UART-to-RS-485 transceiver breakout** wired to the ESP32's GPIO pins converts between them. The firmware builds and checks the Modbus RTU messages itself; the transceiver only converts the electrical signal.

| Option | Examples | Use it? |
|---|---|---|
| **3.3 V, DE/RE direction pin** | SparkFun RS-485 breakout (SP3485), MAX3485 or THVD1450 boards | **Recommended. The firmware is written for this:** GPIO8 drives DE and /RE. |
| 3.3 V, automatic direction | "Auto flow control" TTL-to-RS-485 boards | Works. Usually fine at 19200 baud. Leave GPIO8 unconnected. |
| Isolated | ADM2587E or ISO3082 boards | Not needed, because the EX2000RS port is already isolated. Consider it for long runs near VFDs. |
| 5 V "MAX485" blue modules | — | **Avoid.** RO drives 5 V into the ESP32's 3.3 V RX pin. |
| USB-to-RS-485 adapter | e.g. Adafruit #5995 | **Not for this design.** It plugs into a PC, not the ESP32. It is the right part only for a PC-based logger with no ESP32. |

### EX2000RS terminal connections

The manual confirms only terminals 11–19. The numbers for 1–10 and 20–24 are **inferred** from the order the manual lists the terminals in (§3.3), which fills exactly those ranges. **Check them against the label on the back of the unit before wiring.**

| # | Terminal | Wire for this setup? |
|---|---|---|
| 1–2 | REL1, alarm relay dry contact | Optional |
| 3–4 | REL2, alarm relay dry contact | Optional |
| 5–6 | WASH relay dry contact | Optional (cleaning valve) |
| 7 | NC (not connected) | Leave empty |
| 8 | **Power N**, 100–240 VAC | **Yes** |
| 9 | NC (not connected) | Leave empty |
| 10 | **Power L**, 100–240 VAC | **Yes** |
| 11–19 | TCS3020 sensor: Drv Hi, Drv Lo, Drv Sh, Rev Hi, Rev Lo, Rev Sh, RTD A, RTD B, RTD Sh | **Yes**, plus the **jumper from 18 to 19** |
| 20 | 4–20 mA + | Optional (PLC or recorder) |
| 21 | 4–20 mA − | Optional |
| 22 | **D+(B)**, RS-485 | **Yes**, to transceiver **A** |
| 23 | **G**, RS-485 ground | **Yes**, to transceiver GND and the cable shield |
| 24 | **D−(A)**, RS-485 | **Yes**, to transceiver **B** |

* The relay contacts are rated 240 VAC, 0.5 A maximum. The manual recommends driving an external power relay from them rather than switching a load directly.
* The manual shows no separate earth terminal. If your unit has an earth or ground lug, connect it to protective earth.
* It isn't confirmed whether the EX2000RS reports an error with nothing connected to the 4–20 mA output. If it does, fit a 250 Ω resistor across 20–21.

For the sensor leads (11–19), use the wire and heat-shrink colour table in **manual §3.4**. The drive toroid is the red pair and the receive toroid is the white pair.

### In-line installation

* Mount the probe in a tee or flow cell so the toroid bore is **fully submerged, with no trapped air**. Bubbles in the bore read low and noisy.
* Keep the clearance from the pipe walls that the TCS3020 sheet specifies. Walls close to the toroid change the effective cell constant. If you can't meet the clearance, do an in-situ calibration on the EX2000RS.

---

## 3. Firmware

Files in [CondLogger/](CondLogger/), which is the Arduino sketch folder:

| File | Purpose |
|---|---|
| [CondLogger.ino](CondLogger/CondLogger.ino) | Modbus master, CSV logger, web server |
| [dashboard.h](CondLogger/dashboard.h) | Self-contained dashboard page. It loads nothing from the internet, so it works on the device's own access point. |
| [config.h](CondLogger/config.h) | Pins, Modbus settings, sample rate, access-point name |
| [secrets.example.h](CondLogger/secrets.example.h) | Template for `secrets.h` (git-ignored), which holds your Wi-Fi credentials |
| [partitions.csv](CondLogger/partitions.csv) | 3 MB app plus 4.9 MB LittleFS for logs |

### Build and flash (Arduino IDE 2.x, ESP32 core 3.x)

1. Open `CondLogger/CondLogger.ino`.
2. **Tools** menu settings:
   * Board: **ESP32S3 Dev Module**
   * Flash Size: **8MB**
   * Partition Scheme: **Custom**
   * USB CDC On Boot: **Enabled**
3. To join your network, which also gives NTP time, copy `CondLogger/secrets.example.h` to `CondLogger/secrets.h` and fill in your Wi-Fi name and password. `secrets.h` is git-ignored, so the credentials stay off GitHub. Skip this step to run as a standalone access point. Pins, Modbus settings and the sample rate are in `config.h`.
4. Upload, and open the Serial Monitor at 115200 baud to see the URL.

The same build from the command line (verified to compile with core 3.3.12):

```powershell
arduino-cli compile --upload -p COM5 --fqbn "esp32:esp32:esp32s3:FlashSize=8M,PartitionScheme=custom,CDCOnBoot=cdc" CondLogger
```

### On the EX2000RS

Confirm the Modbus settings under **Setup → RS-485 Communication** (manual §7.12). They should be RTU, 19200, Even, 1 stop bit, ID 1. If you change any of them, change `config.h` to match.

### Using it

* **Network mode:** browse to `http://condlogger.local` or the IP address printed on serial.
* **Access-point mode:** join Wi-Fi network `CondLogger` (password `conductivity`) and open `http://192.168.4.1`. Opening the page sets the device clock from your browser, because there is no NTP in this mode.
* **Status LED:** blue while booting, green when a poll succeeds, red when there's no Modbus reply.

The dashboard shows:
* live main value with its unit, temperature, Hold/Measuring status and active alarms
* a dual-axis chart (1, 5 or 15 min window) with min, max, mean and σ
* **Download current CSV**, **Start new file**, and a list of stored session files to download or delete
* **Browser recording**, which records every sample to the open tab and saves a CSV when you stop. Use it for runs longer than the device's flash holds.

### CSV format

A new file `/sN.csv` starts on every boot, or when you press "Start new file":

```
timestamp_utc,epoch_ms,uptime_ms,value,unit,temperature_C,status,alarms_hex,modbus_ok
2026-12-08T19:04:11.002Z,1796763851002,41002,12.8430,mS/cm,23.41,1,000,1
2026-12-08T19:04:12.001Z,1796763852001,42001,,,,,,0
```

* `uptime_ms` always increases, so use it for precise intervals. `epoch_ms` and `timestamp_utc` are wall-clock time and stay empty or 0 until the clock is set.
* `modbus_ok = 0` rows mark communication gaps. They are kept, not dropped, so the gaps stay visible.
* `status` is 1 when measuring and 0 when the transmitter is in Hold, for example during calibration. Filter out Hold rows for analysis.
* Capacity: about 75 bytes per row and about 4.9 MB of flash, which is roughly **18 hours at 1 Hz** on the device. When flash passes 90 % full, the oldest session file is deleted. Download files regularly, or use browser recording for long runs.

### Load the CSV for analysis

```python
import pandas as pd
df = pd.read_csv("condlog_s3.csv", parse_dates=["timestamp_utc"])
df = df[(df.modbus_ok == 1) & (df.status == 1)].set_index("timestamp_utc")
df["value"].resample("1min").agg(["mean", "std", "min", "max"])
```

---

## 4. Not verified yet (needs the hardware)

* Whether your unit's firmware matches the manual's register map. Every row with `modbus_ok=1` and a sensible value confirms it.
* The unit string at 0x0032. The manual gives its type but not how it is padded. The firmware trims non-printable characters.
* Whether 0x0035 reports TDS or salinity in those modes. The spec says Modbus covers conductivity and concentration only.
* Wi-Fi range through your enclosure. A metal box needs a DevKit variant with an external antenna.
