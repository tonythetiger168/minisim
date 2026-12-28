# Real-number modelling (`rnm/`)

Real-number models (RNM) describe analog blocks as SystemVerilog `real`
values that change at events, so a mixed-signal chip runs at digital-simulator
speed. `rnm/` holds a package of real-valued net types and models of the
usual converters, all plain IEEE 1800-2023 SystemVerilog that any simulator
with user-defined nettypes runs.

```sh
msim <prefix>/share/minisim/rnm/rnm_pkg.sv -y <prefix>/share/minisim/rnm +libext+.sv tb.sv -top tb
```

## Net types (`rnm_pkg`)

Each is a `nettype real` with a resolution function (6.6.7): a net takes any
number of continuous drivers and the function combines them.

| Net type | Value |
|----------|-------|
| `rnm_real` | the one driver that is on; two or more on at once is an `$error` |
| `rnm_sum` | the sum of the drivers (currents into a node) |
| `rnm_avg` | their average |
| `rnm_max`, `rnm_min` | the largest, the smallest |

`rnm_pkg::RNM_Z` is high impedance: a driver that drives it is off and the
functions leave it out, and a net with no driver on reads `RNM_Z`.
`rnm_pkg::is_z(v)` tells it (it is a NaN, so compare with `is_z`, not `==`).
Ports of these types connect nets of one type into one net whose function
sees the drivers on both sides (23.3.3.7.2); `interconnect` takes the type of
the ports it joins (6.6.8).

## Electrical nodes (`rnm_elec`)

`rnm_elec` carries a node's voltage together with what loads it, so
dividers, loads and supplies behave. Its value is a struct
`rnm_elec_t {v, i, g}`; each driver is a Norton source that pushes current
`i + g (v - V)` into the node, and the net resolves to the node voltage
`V = (sum g v + sum i) / sum g`, with `i` the drivers' current and `g` the
node's conductance. A node with no conductance floats (`v` is `RNM_Z`).

| Driver | Value |
|--------|-------|
| `rnm_vsrc(v, r)` | a voltage source of resistance r (0: ideal, `RNM_GIDEAL` siemens) |
| `rnm_isrc(i)` | a current source into the node |
| `rnm_rload(r, vref)` | a resistor to `vref` (default ground) |
| `RNM_OFF` | nothing |

| Module | What it does |
|--------|--------------|
| `rnm_res #(R)` | a resistor between two nodes: each end sees the other's Thevenin source through R; ends move only by more than `RELTOL`, so resistor networks settle in a few zero-delay steps |
| `rnm_apad #(RON, VD, GCLAMP)` | an analog I/O pad: core node to pin through `RON`, ESD diodes clamping the pin to `VD` beyond `vdd` / `vss` |
| `rnm_r2e #(R)` | a real voltage onto a node as a source of resistance R (`RNM_Z` switches it off) |
| `rnm_e2r` | a node's voltage as a real |
| `rnm_lpf #(TAU, TSTEP)` | first-order low-pass on a real, stepped every `TSTEP` with the exact discrete response |

## Converters

| Module | What it does |
|--------|--------------|
| `rnm_adc #(BITS, VREFP, VREFN, TWOS, TCONV)` | samples `vin` on each rising `clk`; `code = floor((vin - VREFN) / LSB)` clamped to the range, `LSB = (VREFP - VREFN) / 2**BITS`; `TWOS` gives two's complement about mid-scale; the code appears `TCONV` seconds later; a high-impedance input gives x |
| `rnm_dac #(BITS, VREFP, VREFN, TWOS, TSETTLE, STEPS)` | drives `vout = VREFN + code * LSB`; a code with x or z bits drives `RNM_Z`; with `TSETTLE` the output ramps to each new value in `STEPS` steps (a code that changes during a ramp is taken up when it ends) |

Times are in seconds, as in SPICE.

Plain Verilog models, where a real cannot be a port, pass it through 64-bit
wires with `$realtobits` and `$bitstoreal` (20.5); msim runs those too
(`tests/rnm/verilog_bits.sv`).

## Tests

`tests/rnm/*.sv`, self-checking (`ctest -L rnm`), each run both
interpreted and with `msim -compile` (`rnm-compile/*`): every resolution
function with drivers switching off; an 8-bit ADC sampling a 1 MHz sine at
50 MHz, each code checked against `floor`, and the DAC rebuilding it within
one LSB; a 6-bit two's-complement pair; clamping; the DAC ramp; the
Verilog-2001 form; a divider, a current source, a floating node and a DAC
through a pad into a load and into the ESD clamp, each against the
hand-solved node equation; the low-pass against 1 - e^-t/tau.

## Next

RNM nets bound to `mspice` circuit nodes so one block can be
swapped between its real-number model and its transistors.
