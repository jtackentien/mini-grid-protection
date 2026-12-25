# Grid Protection Unit

**A scaled model of utility substation protection, built from diodes, BJTs and a MOSFET.**

It watches a 12 V DC "grid" feeding a motor load. When the bus rises above **14.27 V**, it waits a short intentional delay, disconnects the load, and **stays locked out until a person resets it**, just like a substation's protective relay, lockout relay and breaker. An Arduino Mega adds a control-room layer: an LCD readout, an over-temperature trip, and a block that refuses a reset while the fault is still present.

The over-voltage protection is **pure analog hardware**. It still trips with the Arduino unplugged.

![Top view of the finished build, tripped: red LED lit, LCD reading OV TRIP](images/build_top_view_tripped.jpg)

Electronics I final project, Alfred State College, Fall 2026
**Josh Tackentien** (analog protection circuit, testing, presentation) and **James John** (embedded / Arduino layer)
Supervisor: Dr. Najib Al-Fadhali

---

## How it maps to a real substation

| Job | Substation device (ANSI number) | On this board |
| --- | --- | --- |
| Sense | Voltage transformer | Divider R6 + RV1 + R7 scales the bus down |
| Decide | Over-voltage relay (59) | 1N4733A Zener + 2N2222A (Q1) |
| Wait | Timing element (62) | 100 µF CB: about 0.7 s definite-time delay |
| Hold | Lockout relay (86) | Q1 + Q2 (2N3906) latch; reset only with S1 |
| Act | Breaker (52 / 72) | IRF520N low-side MOSFET |
| Tell | SCADA / control room | Arduino Mega, LCD1602, LEDs, buzzer |

The motor stands in for the town's load that the substation feeds.

## How the circuit works

![Rev B wiring diagram](images/wiring_diagram_revB.png)

1. **Sense.** D1 (1N4007) blocks reverse polarity. R6 (15.1 kΩ), trimmer RV1 and R7 (10 kΩ) hand the trip circuit about one third of the bus voltage. **RV1 is the pickup setting.**
2. **Decide.** Below the threshold the Zener blocks and Q1 stays off. At the ~100 µA it runs at, the 1N4733A's soft knee conducts near **3.6 V** (not its rated 5.1 V). Q1 turns on when SENSE ≈ V<sub>Z</sub> + I·R8 + V<sub>BE</sub> ≈ 3.6 + 0.4 + 0.6 ≈ 4.6 V, which is a 14.27 V supply.
3. **Wait.** CB (100 µF, Q1 base to emitter) has to charge first, so a motor start doesn't false-trip. A real fault still clears in under a second.
4. **Hold.** Q1 pulls Q2's base low, Q2 feeds current back into Q1's base, and each holds the other on, like an SCR. LED1 lights. Only S1 (shorting Q1's base to its emitter) resets it.
5. **Act.** R13 pulls the MOSFET gate up to ~11.3 V, clamped by DZ3 (12 V). When the latch fires, Q1 pulls the gate to ~0.8 V through D3 and the motor stops. D2 absorbs the motor's inductive kick.
6. **Tell.** R1–R4 divide the bus by 4 into A0 (R5 + Zener protect the pin). A 3 × 100 kΩ divider reports breaker status to D9. Q3 on D8 lets the Arduino hold the gate low for:
   - **Over-temperature trip:** DHT11 above **40 °C**, reset allowed below 33 °C.
   - **Switch-onto-fault block:** if S1 is pressed while the LCD bus reading is ≥ 12.8 V, the breaker stays open (LCD: `RESET BLOCKED`) until the bus drops below 12.3 V.

## Results

Every test passed. Full data, the issue log and the calibration log are in [`test-data/`](test-data/Grid_Protection_Test_Data.xlsx); the write-up is in [`docs/Final_Report.pdf`](docs/Final_Report.pdf).

| Test | What it checks | Result |
| --- | --- | --- |
| T1 Operating points | 11 nodes, running and tripped | 22 of 22 within tolerance (bus 12.08 V, gate 11.33 V → 0.78 V tripped) |
| T2 Trip repeatability | 10 slow ramps to trip | Mean **14.271 V**, σ **1.3 mV**, 10/10 latched |
| T3 Transfer sweep | 11 → 14.8 → 11 V in 0.2 V steps | Tripped between 14.2 and 14.4 V; stayed off all the way back down |
| T5 Over-temperature | DHT11 heated with a hair dryer | Opened at 40 °C, reclosed after cooling to 33 °C |
| T6 Trip delay | 12.7 → 15 V step, scope on the gate | Mean **682 ms**, σ 8 ms (5 runs) |

![T3 sweep: motor current vs supply voltage, showing the trip and the latched falling sweep](images/t3_transfer_sweep.png)

**Retest, Dec 17, 2026 (Keysight DSOX2022A):** 644 ms at 15 V and **346 ms at 16 V**. The larger the over-voltage, the faster CB charges, so the relay trips sooner. That's a natural version of the inverse-time curves real protective relays use.

| Original T6 capture (690 ms) | Retest at 15 V (644 ms) |
| --- | --- |
| ![Agilent scope capture of the trip delay](images/scope_trip_delay_690ms_MSO6032A.jpg) | ![Keysight scope capture of the bus step and gate drop](images/scope_trip_delay_15V_DSOX2022A.jpg) |

## Simulation

[`simulation/Grid_Protection_Analog_RevA.asc`](simulation/Grid_Protection_Analog_RevA.asc) (LTspice) ramps the supply 12.7 → 14.5 V and back. The gate drops at about 13.4 V, stays latched, and recovers when S1 is pressed at 5.5 s.

![LTspice Rev A: input, SENSE and gate voltages](images/ltspice_revA_trip_and_reset.png)

The bench build first tripped at the *normal* 12.7 V, because the real Zener's knee is much softer than the model's. Rev B raises R6 to 15.1 kΩ, drops R9 to 5.1 kΩ and adds CB. `Grid_Protection_Analog_RevB.asc` has those values, but with its soft-knee Zener model it needs RV1 near 0–0.7 kΩ to trip at 15 V. Treat the bench data as the reference.

## What went wrong along the way

13 problems were logged from symptom to root cause to fix (see the Issue Log sheet). The most useful lessons:

- **Datasheet vs. reality:** a "5.1 V" Zener conducted at 3.6 V at microamp currents. Measure at the current you actually run.
- **Pinouts:** four transistors were installed with the wrong pin order. A reversed Q3 even broke down like an 8 V Zener and clamped the gate. Every transistor now gets a diode-test check first.
- **Nuisance trips:** the motor's starting surge tripped the relay at normal voltage. A star ground at the MOSFET source and the CB delay fixed it.
- **Resetting into a fault:** a reset at 14.3 V emptied CB, so the motor ran ~2 s into the fault. The firmware's switch-onto-fault block fixed it.

| First breadboard | Protection circuit, debugged | Working |
| --- | --- | --- |
| ![First breadboard](images/first_breadboard.jpg) | ![Close-up of the protection circuit](images/protection_circuit_closeup.jpg) | ![LCD reading GRID OK](images/lcd_grid_ok.jpg) |

## Firmware

[`firmware/Grid_Protection_Unit/Grid_Protection_Unit.ino`](firmware/Grid_Protection_Unit/Grid_Protection_Unit.ino), Arduino Mega 2560.

- **Libraries:** `LiquidCrystal` (built in) and the Adafruit **DHT sensor library** (install it with the Library Manager).
- **States:** `GRID_OK`, `HW_TRIP` (hardware latched), `TEMP_TRIP`, `SOTF_BLOCK`.
- **Telemetry:** Serial Monitor / Serial Plotter at **115200 baud**.
- **Calibrate:** set `VREF` to your Mega's measured 5 V pin. `OV_TRIP_V` isn't used by the logic; the real trip point is set in hardware by RV1.

## Repository layout

```
Grid-Protection-Unit/
├── README.md
├── docs/Final_Report.pdf              course report
├── firmware/Grid_Protection_Unit/     Arduino sketch
├── hardware/Wiring_Diagram_RevB.pdf   full wiring diagram
├── simulation/                        LTspice Rev A and Rev B
├── test-data/                         test workbook: T1–T6, calibration log, issue log
└── images/                            build photos, scope captures, plots
```

## Next steps

- Move the circuit to a soldered perfboard.
- Rev C: a custom through-hole PCB in KiCad, with each stage labeled with its substation device number and test points at every node, as a hands-on teaching kit for substation protection.
- Replace the Zener threshold with a comparator and voltage reference for a sharper pickup, and add under-voltage protection.
