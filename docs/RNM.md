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
Verilog-2001 form.

## Next

Nets that carry voltage, current and impedance together (for loads, dividers
and supplies), RNM nets bound to `mspice` circuit nodes so one block can be
swapped between its real-number model and its transistors, and an analog
pad model so converters reach the chip's pins.
