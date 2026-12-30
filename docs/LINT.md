# mlint: lint rules, configuration and waivers

`mlint` checks RTL on the same front end as `msim`, so a design that
simulates needs no extra setup to be linted. As in msim, the files of one
command line are one compilation unit (a `` `define `` in one file reaches the
files after it, 3.12.1) and a name may be used before its declaration;
`--single-unit=false` and `--allow-use-before-declare=false` turn these off.

```sh
mlint rtl/*.sv -top soc_top                    # the default rules
mlint -f files.f -top soc_top -Werror          # exit 1 on any warning (CI)
mlint rtl/*.sv -config mlint.cfg -waivers waivers.cfg -json lint.json
mlint -list                                    # every rule: severity, on/off, group
mlint -explain RST003                          # what a rule means, what to do
```

VHDL files (`.vhd`, `.vhdl`, `.vho`, `.vht`) can be given too, alone or mixed
with SystemVerilog (see [VHDL](#vhdl) below):

```sh
mlint rtl/*.vhd -top soc_top                   # VHDL only
mlint core.vhd wrapper.sv -top wrapper         # mixed
```

A finding is one line, `file:line:col: severity: [RULE] text`, sorted by file
and line. The last line counts them per rule. Findings can be filed as issues
with `mbug lint`.

## Goals

A goal is a named set of rules for one purpose.
`-goal NAME` (or `goal NAME` in a config file) runs that set and nothing
else; `-enable`, `-disable` and `-severity` after it adjust it.
`mlint -list-goals` prints them.

| Goal | Rules | For |
|---|---|---|
| `rtl` | latch, comb, case, assign, driver, width, unused, connect, clock, reset, fsm, synth | RTL correctness before simulation and synthesis |
| `lint_synth` | latch, comb, case, driver, synth, SEQ001, SEQ002, W001, RST006, RST007 | what synthesis rejects or builds differently from simulation |
| `lint_style` | naming, style, format, suspicious | naming, layout and coding style |
| `starc` | `rtl` + naming, style | the STARC RTL design style guide (table below) |
| `openmore` | `rtl` without fsm + naming, style, format | the OpenMORE / Reuse Methodology Manual checklist |
| `verible` | the rules after Verible's (FMT, STY004..STY015, SUS, NAME014..NAME019, W009, TIDY009) | a Verible-like style check |
| `cdc` | cdc, rdc | clock- and reset-domain crossings |
| `formal` | formal | dead branches, out-of-range indexes, stuck registers |
| `signoff` | `rtl` + formal, cdc, rdc, soc | everything that can break hardware, before handing a block off |

A goal turns on the rules of its groups that are off by default, too.

The STARC guide's topics, and the mlint rules that cover them (the guide's
own wording and numbering are not reproduced here). Every topic of the guide
is either covered by rules or marked as not a lint check, with the reason:
32 topics: 28 covered, 4 not lint checks.

| STARC topic | mlint rules |
|---|---|
| Naming: modules, signals, parameters, clocks, resets, active-low, instances, ports, length, case clashes, keywords of other languages | `NAME001`..`NAME013`, `NAME018`, `NAME019` |
| Files: one module per file, the file named after it, include guards | `STY001`, `STY002`, `STY004`, `STY005` |
| Hierarchy: structure and logic on separate levels, no glue logic in a hierarchical module | `STY016` |
| Hierarchy: no hierarchical references, no `defparam`, connections by name, no implicit nets | `SYN017`, `SYN015`, `CON003`, `CON004`, `VHD006` |
| Ports: unused, undriven and unconnected ports, port widths | `UNU004`, `UNU005`, `CON001`, `CON002`, `W003` |
| Parameters and macros: typed parameters inside `#()`, macro names | `STY007`, `STY014`, `NAME003`, `NAME014`, `NAME017` |
| Combinational logic: complete sensitivity lists, no latches, no loops | `COMB001`, `COMB002`, `L001`, `LAT001`, `LAT002` |
| Latches by intent only | `LAT002`, `L001`, `LAT001` |
| Flip-flops: blocking in combinational, non-blocking in sequential logic | `L002`, `L003`, `SEQ001`..`SEQ003` |
| if statements: conditions of one bit, no constant conditions, no dead branches | `W006`, `EXP006`, `FML001` |
| Case statements: default or full coverage, no `casex`, no X/Z items, no duplicates, constant items, no `full_case`/`parallel_case` | `CASE001`..`CASE007`, `FSM003` |
| Loops: bounded, no timing inside, no while loops, indexes in range | `SYN008`, `SYN018`, `FML002` |
| Functions and tasks: no side effects, automatic, no tasks in synthesized code | `FUNC001`, `STY006`, `SYN019` |
| Operators: no division or power by a variable, logical operators on one bit, reductions, shifts | `SYN014`, `W007`, `EXP003`, `W010` |
| Widths and signs of assignments, comparisons and conditions | `W001`..`W009`, `EXP005`, `TIDY004`, `TIDY006` |
| One driver per signal | `L004`, `L005`, `TIDY005` |
| Tri-state buffers only on bidirectional ports | `SYN016`, `L005` |
| Synthesizable constructs: no initial, delays, real, force, fork, dynamic types, integer signals | `SYN001`..`SYN006`, `SYN012`, `SYN013`, `SYN020`, `VHD005`, `VHD008` |
| Simulation and synthesis agree: no X compares, no `===`, no X assignments, no pragmas, no initial values | `SYN009`..`SYN011`, `CASE006`, `VHD004`, `VHD001`, `VHD002` |
| Clocks: no clock as data, one edge, no mixed edges and levels, no derived or gated clocks | `CLK001`..`CLK004`, `SYN007`, `CDC007`, `CDC008` |
| Resets: polarity, sync/async consistency, every flop reset, constant reset values, reset style | `RST001`..`RST007`, `TIDY001`..`TIDY003`, `FML003` |
| Reset synchronizers and reset-domain crossings | `RDC001`..`RDC006` |
| State machines: reachable states, a way out, a safe default, a reset state | `FSM001`..`FSM004` |
| Clock-domain crossings: synchronizers, Gray codes, reconvergence, pulses | `CDC001`..`CDC010` (docs/CDC.md) |
| Unused and undriven signals | `UNU001`..`UNU003`, `TIDY007` |
| Design for test: no gated or derived clocks, no logic-driven resets, no latches, no loops, one clock edge | `CLK001`, `CLK002`, `CDC008`, `RDC006`, `LAT001`, `COMB002`; the scan checks of `mdft` |
| Timing constraints match the design | `SDC001`..`SDC005`, `CDC006` (with `-sdc`) |
| Low power: isolation, level shifters, retention, always-on controls | `UPF001`..`UPF012` (with `-upf`, docs/LOWPOWER.md) |
| Layout of the source: line length, tabs, `begin`/`end`, one statement per line | `FMT001`..`FMT004`, `STY013` |

Not lint checks, and why:

| STARC topic | Why mlint does not check it |
|---|---|
| Comments and file headers (author, history, the meaning of each port) | A review item: what a comment must say cannot be judged from the text |
| Testbenches and verification style | mlint leaves testbench code out on purpose (programs, modules with no ports, `tb.modules`); verification is msim's, mcov's and the UVM library's |
| Design flow and documentation (specification, review, hand-off deliverables) | Process, not RTL |
| Gate-level and library cells instantiated in RTL | Depends on the target library, which RTL lint does not read; synthesis and `mequiv` see it |

## What is checked

Rules are grouped; a group name works wherever a rule name does
(`-disable naming`, `waive width ...`). Each distinct module body (a module
with one set of parameter values) is checked once, however often it is
instantiated. Testbench code is not held to the synthesis rules: a program,
a module with no ports, or a module named in `tb.modules`.

### Latches (`latch`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `L001` | warning | on | A value is not assigned on every path of an always_comb (a latch) |
| `LAT001` | warning | on | A value is not assigned on every path of a combinational always @* (a latch) |
| `LAT002` | info | off | An always_latch: a latch by intent |

### Combinational logic (`comb`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `COMB001` | warning | on | A signal read by a combinational always is missing from its sensitivity list |
| `COMB002` | warning | on | A combinational loop |

### Case statements (`case`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `CASE001` | warning | on | A case in combinational logic has no default and does not cover every value |
| `CASE002` | warning | on | Casex |
| `CASE003` | warning | on | An X or Z in an item of a plain case |
| `CASE004` | warning | on | The same value appears in two items of one case |
| `CASE005` | warning | off | A case item that is not a constant (priority logic; two items can match) |
| `CASE006` | warning | off | A `full_case` or `parallel_case` pragma (synthesis and simulation can differ) |
| `CASE007` | info | off | A case on a constant selector (`case (1'b1)`) |

### Assignments (`assign`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `L002` | warning | on | A blocking assignment in an always_ff |
| `L003` | warning | on | A non-blocking assignment in an always_comb |
| `SEQ001` | warning | on | A variable has both blocking and non-blocking assignments |
| `SEQ002` | warning | on | A blocking assignment in an edge-triggered always, to a variable read elsewhere |
| `SEQ003` | warning | on | A non-blocking assignment in a combinational always @* |
| `EXP001` | warning | on | A variable is assigned to itself |

### Drivers (`driver`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `L004` | warning | on | One value is assigned by more than one process |
| `L005` | warning | on | A resolved (VHDL std_logic) signal driven by several processes, not all of them tri-state |
| `VHD001`..`VHD009` | | | VHDL-only rules, see [VHDL](#vhdl) |

### Widths and signs (`width`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `W001` | warning | on | An assignment truncates its right-hand side |
| `W002` | info | off | An assignment extends a narrower right-hand side |
| `W003` | warning | on | A port is connected to an expression of another width |
| `W004` | warning | on | A comparison of operands of different widths |
| `W005` | warning | on | A signed value is compared with an unsigned one |
| `W006` | info | off | A multi-bit value is used as a condition |
| `W007` | info | off | A logical operator (!, &&, ||) is applied to a multi-bit value |
| `W008` | warning | on | The two branches of ?: have different widths |
| `W010` | warning | off | A shift by a constant at least as wide as the value |
| `EXP003` | info | off | A reduction operator on a 1-bit value |
| `EXP005` | warning | off | A comparison of an unsigned value that is always true or false (`x < 0`, `x4 > 15`) |
| `EXP006` | info | off | An `if` on a literal constant in procedural code |

### Synthesizability (`synth`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `SYN001` | warning | on | An initial block assigns design signals |
| `SYN002` | warning | on | A delay in design code |
| `SYN003` | warning | on | A system task or function that cannot be synthesized |
| `SYN004` | warning | on | Force, release, or a procedural assign / deassign |
| `SYN005` | warning | on | Fork, wait, or an event trigger in design code |
| `SYN006` | warning | on | A real-typed signal in design code |
| `SYN007` | warning | on | A sensitivity list mixes edges and levels |
| `SYN008` | warning | on | A forever loop, or a loop with a timing control, in an always block |
| `SYN009` | warning | on | == or != against a value with X or Z bits |
| `SYN010` | warning | on | === or !== in design code |
| `SYN011` | info | off | An X is assigned |
| `SYN012` | warning | on | An event control inside the body of an always block |
| `SYN013` | warning | on | A dynamic type (string, queue, dynamic or associative array, class, event) in design code |
| `SYN014` | info | on | Division, modulo or power by a value that is not a constant power of two |
| `SYN015` | warning | on | Defparam |
| `SYN016` | info | on | A tri-state driver on a signal that is not an inout port |
| `SYN017` | warning | on | A hierarchical reference in design code |
| `SYN018` | warning | off | A `while` or `do ... while` loop in design code |
| `SYN019` | info | off | A task called in design code |
| `SYN020` | info | off | An `integer` or `int` signal that is not only a loop index |

### Unused and undriven signals (`unused`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `UNU001` | warning | on | A signal is declared but never used |
| `UNU002` | warning | on | A signal is driven but never read |
| `UNU003` | warning | on | A signal is read but never driven |
| `UNU004` | info | on | An input port is never read |
| `UNU005` | warning | on | An output port is never driven |

### Connections (`connect`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `CON001` | warning | on | An input port of an instance is left unconnected |
| `CON002` | info | off | An output port of an instance is left unconnected |
| `CON003` | warning | on | Ports connected by position |
| `CON004` | warning | on | An implicit net |

### Clocks (`clock`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `CLK001` | warning | on | A clock is used as data |
| `CLK002` | info | off | A flop on the falling edge of its clock |
| `CLK003` | warning | on | One signal is used both as a clock and as a reset |
| `CLK004` | warning | off | A flop clocked by the output of another flop (a divided or ripple clock) |

### Resets (`reset`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `RST001` | warning | on | One reset is used with both polarities |
| `RST002` | warning | on | One reset is used both asynchronously and synchronously |
| `RST003` | warning | on | A flop in an asynchronous-reset block is not reset |
| `RST004` | info | off | A flop with no reset |
| `RST005` | warning | on | The reset's edge does not match the level its block tests |
| `RST006` | warning | on | An asynchronous reset to a value that is not constant |
| `RST007` | warning | on | An asynchronous block that does not start with if (reset) |

### Naming (`naming`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `NAME001` | warning | off | A module name does not match name.module |
| `NAME002` | warning | off | A signal name does not match name.signal |
| `NAME003` | warning | off | A parameter name does not match name.param |
| `NAME004` | warning | off | A clock's name does not match name.clock |
| `NAME005` | warning | off | A reset's name does not match name.reset |
| `NAME006` | warning | off | An active-low reset's name does not match name.active_low |
| `NAME007` | warning | off | An instance name does not match name.instance |
| `NAME008` | warning | off | A port name does not match name.port_in / name.port_out |
| `NAME009` | warning | on | Two names in one scope differ only in case |
| `NAME010` | warning | off | A name is longer than name.max_length |
| `NAME011` | info | on | A generate block has no label |
| `NAME012` | warning | off | A name is a VHDL keyword |
| `NAME013` | warning | off | A typedef name does not match name.typedef |

### Style (`style`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `STY001` | info | on | More than one module in a file |
| `STY002` | info | off | A file's name is not its module's name |
| `STY016` | info | off | A module with both submodule instances and logic of its own (glue logic); wiring is not logic |
| `STY003` | info | off | A plain always where always_ff / always_comb / always_latch says more |
| `FUNC001` | info | on | A function reads or writes a signal that is not one of its arguments |

### slang-tidy checks (`tidy`)

[slang-tidy](https://github.com/MikePopoloski/slang/tree/master/tools/tidy)
is the lint tool that ships with slang, mlint's front end (MIT license). Its
checks are built into mlint and report as mlint rules, so severities,
waivers, `-json` and `-threads` apply to them. Only the checks mlint has no
rule of its own for are here (its `NoCaseX` is `CASE003`, `AlwaysFFBlocking`
is `L002`, and so on). The name in brackets is the slang-tidy check.

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `TIDY001` | warning | on | A register is assigned in the reset branch only (`OnlyAssignedOnReset`) |
| `TIDY002` | warning | on | An always_ff with a reset assigns a register outside the if / else of the reset (`AlwaysFFAssignmentOutsideConditional`) |
| `TIDY003` | warning | on | A for loop in front of the reset test of an always_ff (`LoopBeforeResetCheck`) |
| `TIDY004` | warning | on | Some bits of a signal are never driven (`UndrivenRange`) |
| `TIDY005` | warning | on | Fields of one struct are assigned in different processes (`StructFieldsInSameProcess`) |
| `TIDY006` | warning | on | A signed cast used as an index (`CastSignedIndex`) |
| `TIDY007` | warning | off | A signal in a sensitivity list is not used in the block (`UnusedSensitiveSignal`) |
| `TIDY008` | warning | off | 'd or '? literals (not accepted by some FPGA tools) (`XilinxDoNotCareValues`) |
| `TIDY009` | warning | off | A .* port connection (`NoDotStarInPortConnection`) |
| `TIDY010` | warning | off | A .name port connection with no expression (`NoDotVarInPortConnection`) |
| `TIDY011` | warning | off | A non-ANSI port declaration (`OnlyANSIPortDecl`) |
| `TIDY012` | warning | off | Generate / endgenerate keywords or a genvar declared outside its loop (`NoLegacyGenerate`) |
| `TIDY013` | warning | off | An always_comb whose begin has no label (`AlwaysCombBlockNamed`) |
| `TIDY014` | warning | off | An enum declared without a typedef (`TypedefEnums`) |
| `TIDY015` | warning | off | A struct or union declared without a typedef (`TypedefStructUnion`) |
| `TIDY016` | warning | off | An enum type name does not match tidy.enum (`EnumName`) |
| `TIDY017` | warning | off | A struct type name does not match tidy.struct (`StructName`) |
| `TIDY018` | warning | off | A union type name does not match tidy.union (`UnionName`) |
| `TIDY019` | warning | off | A covergroup name does not match tidy.covergroup (`CovergroupName`) |
| `TIDY020` | warning | off | A coverpoint name does not match tidy.coverpoint (`CoverpointName`) |
| `TIDY021` | warning | off | A cross name does not match tidy.cross (`CrossName`) |

Settings (`-set`, or `set` in a configuration file): `tidy.clock` (default
`clk_i`) and `tidy.reset` (`rst_ni`) name the clock and the reset the
reset checks look for, `tidy.reset_active_high` (`false`); `tidy.enum`,
`tidy.struct`, `tidy.union`, `tidy.covergroup`, `tidy.coverpoint` and
`tidy.cross` are the name patterns. Build without them with
`-DMINISIM_WITH_SLANG_TIDY=OFF`.

### Source text and syntax (`format`, `suspicious`, and more of `style`)

These read the source files and the syntax tree, so they also see code that
is never instantiated. The set follows Verible's lint rules, which is where
most teams know them from; they are written on slang's syntax tree (no
Verible code is used) and `mlint -explain RULE` names the Verible rule each
one answers to. All are off by default: turn on a group (`-enable format`)
or single rules.

| Rule | Severity | Default | What it finds | Verible rule |
|---|---|---|---|---|
| `FMT001` | info | off | A line longer than `fmt.line_length` (100). A line that is one long word is let through | line-length |
| `FMT002` | info | off | A tab character | no-tabs |
| `FMT003` | info | off | Trailing whitespace | no-trailing-spaces |
| `FMT004` | info | off | The file does not end with a newline | posix-eof |
| `SUS001` | info | off | A stray semicolon: `x = 1;;`, `endfunction;` | forbid-consecutive-null-statements |
| `STY004` | info | off | `` `endif `` with no comment | endif-comment |
| `STY005` | info | off | A package in a file not named after it (`foo_pkg` may live in `foo.sv`) | package-filename |
| `STY006` | info | off | A function or task with no lifetime, outside classes and `automatic` modules | explicit-function-lifetime, explicit-task-lifetime |
| `STY007` | info | off | A parameter with no type | explicit-parameter-storage-type |
| `STY008` | info | off | A packed dimension that counts up (`[0:7]`) | packed-dimensions-range-ordering |
| `STY009` | info | off | An unpacked dimension that counts down (`[3:0]`) | unpacked-dimensions-range-ordering |
| `STY010` | info | off | A string literal carried over the line with a backslash | forbid-line-continuations |
| `STY011` | info | off | A semicolon after a UVM macro (`` `uvm_info(...); ``) | uvm-macro-semicolon |
| `STY012` | info | off | `disable name` where the name is not a `begin` block around the statement | disable-statement |
| `STY013` | info | off | An `if`, `else`, loop, `always` or `initial` body with no `begin ... end` (`else if` is fine) | explicit-begin |
| `STY014` | info | off | `parameter` outside a `#(...)` list (module body, package, class body) | proper-parameter-declaration |
| `STY015` | info | off | `"%h"` or `"%b"` with no `0x`/`0b` prefix, or `"0x%d"` | numeric-format-string-style |
| `SUS002` | warning | off | `void'()` around `randomize()` or `uvm_hdl_read()` | void-cast |
| `SUS003` | info | off | `$psprintf`, `$random`, `$srandom` or a `$dist_` function | invalid-system-task-function |
| `SUS004` | info | off | `$test$plusargs`: `+NAME=0` still reads as given | plusarg-assignment |
| `NAME014` | warning | off | A macro name does not match `name.macro` | macro-name-style |
| `NAME015` | warning | off | An interface name does not match `name.interface` | interface-name-style |
| `NAME016` | warning | off | A constraint name does not match `name.constraint` | constraint-name-style |
| `NAME017` | info | off | A parameter named for what it disables (`DisableFoo`) | positive-meaning-parameter-name |
| `NAME018` | info | off | A register written in `always_ff` does not match `name.dff` | dff-name-style |
| `NAME019` | info | off | A declaration hides one of the same name in an enclosing scope | instance-shadowing |
| `W009` | info | off | A sized binary literal with fewer digits than its width (`8'b101`) | undersized-binary-literal |

Verible's suspicious-semicolon (`if (c);`) is slang's own `-Wempty-body`
warning, which mlint already prints, and its always-comb, case-missing-default,
generate-label and name-style rules are `SYN`, `CASE`, `STY` and `NAME`
rules above.

### Formal-assisted checks (`formal`)

These rules answer questions about the values the logic can take, and only
report what they prove. Each question is a few conditions over a few
signals: the signals are enumerated over every value they can hold and each
combination is evaluated by slang's own expression evaluator, so the
results follow the language exactly.

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `FML001` | warning | on | An `if` condition or `case` item that can never be true where it stands: the enclosing conditions or the earlier branches rule it out (dead code) |
| `FML002` | warning | on | An index or indexed part select (`a[i]`, `a[i +: 4]`) that can fall outside the array or vector on a path that reaches it; the message gives one such value and the signal values that produce it |
| `FML003` | warning | on | A register that never leaves its reset value: no assignment after reset can change it |

What makes the answers precise:

- A net with a single continuous assignment is replaced by its driver, so
  the free signals are the inputs and registers of the cone
  (`assign idx = sel; ... mem[idx]` is checked against `sel`).
- A register of up to `formal.reg_bits` bits (default 8) with a reset gets
  the set of values it can reach from reset, by a fixed point over its
  next-state assignments. A counter that wraps at 5 is known to stay below
  6, so `mem[cnt]` on a 6-entry memory is not reported. The fixed point runs
  on all threads.
- A signal assigned again in the same block (a blocking assignment, a loop
  body) drops the conditions that read it, so a stale condition never
  proves anything.

How the search is kept short, with the same answers as enumerating every
combination: the items of a case are checked together in one pass over the
selector's values; path conditions that share no signal with the question
are only checked once for a value that satisfies them, not multiplied in;
and the item a selector value lands on is remembered for the block. The
reachable values are found incrementally: a register is looked at again only
when a register its assignments read gained a value, and then only the
combinations with at least one new value are tried (the others gave their
answers last time). When a register drops out, the fixed point goes on from
the values reached so far instead of from reset; a dropped register can then
take any value, which only adds values to the others, so the result is the
same. Net values made only of signals the question does not depend on are
computed once per question, not per combination. On Ibex the checks take
0.07 s; on OpenTitan's top_earlgrey (49,500 processes) 2.3 s on four threads
(8.9 s before the incremental search) and 3.9 s on one (22.7 s).
`formal.fast=0` turns the shortcuts off; the tests compare the two.

What they leave alone, by design:

- A question that needs more than `formal.max_bits` free bits (default 16)
  is not answered.
- Code whose outcome a parameter decides (a condition, driver or register
  that reads a parameter, or a driver inside a generate block) is not
  reported: it is written for one configuration and is dead in another.
- `else` and `default` branches that can never be taken are defensive code
  and are not reported.
- Values are two-state: X and Z are not enumerated. Register values are
  those reachable after reset. Initial and final blocks, and blocks that
  wait inside their body, are not checked.

### SoC flow: block abstracts and black boxes (`soc`)

Large designs are signed off a block at a time. Each block is checked on
its own and writes an abstract; the top is then checked with the blocks as
black boxes, without their RTL:

```sh
mlint blk.sv -top blk -abstract-out blk.abs.json        # block sign-off
mlint top.sv -top top -abstract blk.abs.json            # top, no blk RTL
```

An abstract (`mlint-abstract-1`, JSON) holds the block's parameters, its
ports (direction, packed width, unpacked dimensions) with what the block
does with each one (an input it never reads, an output it never drives, an
input it uses only as a clock, also through its children), and the findings
left after waivers, counted by rule. At the top mlint writes an empty
module for each abstract so the top elaborates, reports nothing inside it,
and checks every instance's connections against what the block said:

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `ABS001` | warning | on | A block output the block never drives is connected at the top: it floats |
| `ABS002` | info | on | The top drives a block input the block never reads (a constant tie-off is fine) |
| `ABS003` | warning | on | A block clock input is left open or tied to a constant |
| `ABS004` | warning | on | The block was signed off with errors or warnings not waived (once per block) |

`-bbox PATTERN` (repeatable, glob on module names) makes modules black
boxes without an abstract: their RTL is read so the top elaborates, but no
finding inside them is reported.

Port widths in an abstract are those of the block's default parameters; an
instance that overrides a width parameter needs an abstract made with the
same values (`-G` style overrides on the block run, or a wrapper).

### State machines (`fsm`)

Found by the extractor FSM coverage uses (`msim -cov`), so lint and coverage
agree on what a state machine is: a register that one clocked block loads
with constants, itself or a next-state variable, with logic that branches on
it. One-hot registers tested bit by bit are followed too.

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `FSM001` | warning | on | A state that no transition and no reset leads to |
| `FSM002` | warning | on | A state with no way out (left only by reset) |
| `FSM003` | warning | on | The case on a state register has no default and does not use every encoding (not for `unique`, `priority` or `full_case`) |
| `FSM004` | warning | on | A state register with no reset state |

### Clock-domain crossings (`cdc`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `CDC001` | warning | on | A clock-domain crossing with no synchronizer, or only one flop |
| `CDC002` | warning | on | A multi-bit bus crossing through a synchronizer, not Gray coded |
| `CDC003` | warning | on | Combinational logic in front of a synchronizer (a glitch can be captured) |
| `CDC004` | warning | on | Separately synchronized signals of one domain meet again (reconvergence) |
| `CDC005` | warning | on | One signal synchronized more than once into the same domain |
| `CDC006` | warning | on | With `-sdc`: a flop's clock is not a clock in the SDC file |
| `CDC007` | warning | on | A clock read as data by logic |
| `CDC008` | warning | on | A clock made by combinational logic of a clock and other signals (glitch) |
| `CDC009` | warning | on | A one-cycle pulse from a faster clock into a slower one through a plain synchronizer (SDC periods) |
| `CDC010` | warning | on | A Gray-coded bus that a formal search finds changing more than one bit in one clock (`-cdc-formal`) |

### Reset-domain crossings (`rdc`)

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `RDC001` | warning | on | An asynchronous reset generated in another clock domain |
| `RDC002` | warning | on | One asynchronous reset used directly in several clock domains |
| `RDC003` | warning | on | A flop feeds a flop with a different asynchronous reset, in one clock domain |
| `RDC004` | warning | off | A reset flop feeds a flop with no asynchronous reset |
| `RDC005` | warning | on | A reset synchronizer of one flop |
| `RDC006` | warning | on | An asynchronous reset made by combinational logic of several flops |

How domains and synchronizers are recognized, and the options `-cdc-report`,
`-clock-group` and `-static`, are in [CDC.md](CDC.md).

### Timing constraints (`sdc`)

With `-sdc FILE`, the constraints are checked against the design
(`src/lintsdc.hpp`; the file is read with the same reader as the crossing
checks). Names are the ones a timing tool shows: top ports, instance paths
with `/`, pins as `instance/port`, nets, and a flop as its signal with `_reg`.

| Rule | Severity | Default | What it finds |
|---|---|---|---|
| `SDC001` | warning | on | A top input with no `set_input_delay` (clocks, resets, `set_case_analysis` constants and `set_false_path -from` inputs are left out) |
| `SDC002` | warning | on | A top output with no `set_output_delay` (or `set_false_path -to`) |
| `SDC003` | warning | on | A clock defined on a port that clocks no flop and feeds no logic |
| `SDC004` | warning | on | A clock defined on a port the design uses as a reset |
| `SDC005` | warning | on | An SDC command names an object the design does not have, or is not SDC (reported at the SDC line) |

The UPF rules (`UPF001`..`UPF007`, with `-upf`) are in `docs/LOWPOWER.md`.
Design-for-test rules (gated clocks, logic-driven resets, divided clocks,
both clock edges) are `mdft`'s.

Notes on a few rules:

- **L001** uses the front end's data-flow analysis, so it follows single
  bits: `z[i]` assigned for every `i` in a loop is assigned, and
  `w[3:2]` assigned under an `if` is reported as `w[3:2]`.
- **COMB002** follows whole-word dependencies through continuous
  assignments, combinational blocks and port connections, across module
  boundaries. A value assigned earlier in the same block stands for what it
  was made from (`y = a; y = y + 1;` is not a loop), bit-select chains such
  as a carry chain are not reported, and logic that a parameter switches off
  (`x & ~(FALL_THROUGH & push)` with `FALL_THROUGH = 0`) is not followed.
- **W001** counts the bits a value needs: `cnt <= cnt + 1` and `y = 4'd9`
  are fine, `y4 = 300` and `y4 = a8` are not.
- **UNU001..UNU005** add up all the bodies of a module, so a signal used in
  one parameterization is used. A signal whose only use is in a generate
  branch that no instance selects is reported. Names matching
  `unused.ignore` (by default `unused_*`, `*_unused`, `nc_*`, `*_nc`) are
  not reported.
- **CLK001** does not report a plain buffer (`assign clk_o = clk_i;`).
  Clock gates and muxes are reported: waive them in the cell that holds them.
- **RST003** leaves memories (unpacked arrays) alone.
- **CASE001** accepts a case that lists every value of its selector or every
  member of its enum, `unique` / `priority`, and `(* full_case *)`.

## VHDL

mlint reads VHDL through the front end msim simulates it with (`src/vhdl/`,
[VHDL.md](VHDL.md)): each design unit is translated into SystemVerilog in
memory, with `` `line `` directives, and the same rules run on the result.
Findings name the VHDL file and line (the column is the translation's).
What carries over:

- unused, undriven and unread signals and ports (`UNU001`..`UNU005`);
- clock- and reset-domain crossings (`CDC`, `RDC`), and `-cdc-sva`;
- latches: a combinational process that does not assign a signal on every
  path (`LAT001`), and signals missing from a sensitivity list (`COMB001`);
- multiple drivers of an unresolved signal (`L004`), reset style (`RST`),
  state machines, formal-assisted checks, naming;
- `-json`, `-html`, waivers and the SoC flow work as for SystemVerilog.

What is left out, because it would describe the translation and not the VHDL:

- the source-text and syntax rules (`FMT`, `STY004`..`STY015`, `SUS`,
  `NAME014`..`NAME019`) run on SystemVerilog text only;
- `STY003` (use `always_ff`), `SEQ003` (non-blocking assignment in
  combinational logic: VHDL signal assignment), `SYN003` and `SYN010`
  (system functions and `===` the translation uses for `report` and
  std_logic `=`), `TIDY006` (the integer cast of `to_integer`), and
  `FSM003` (a VHDL `case` must list every value);
- a resolved signal (std_logic, a tri-state bus) with several drivers is
  legal VHDL and is not an `L004` (several drivers that are not all
  tri-state are `L005`).

What the translation erases is checked on the VHDL text itself
(`src/lintvhdl.hpp`, group `vhdl`, in the `rtl`, `starc` and
`openmore` goals):

| Rule | Severity | Default | What |
|---|---|---|---|
| `VHD001` | warning | on | `ieee.std_logic_arith`, `std_logic_unsigned` or `std_logic_signed`: vendor packages; use `ieee.numeric_std` |
| `VHD002` | info | on | `clk'event and clk = '1'`: also true for X to 1; use `rising_edge(clk)` |
| `VHD003` | warning | on | a `buffer` port |
| `VHD004` | info | off | a signal with an initial value (loaded by FPGA tools, ignored by ASIC synthesis) |
| `VHD005` | warning | on | a `shared variable` |
| `VHD006` | warning | on | a `port map` or `generic map` by position (the VHDL `CON003`) |
| `VHD007` | info | off | a process with no label |
| `VHD008` | warning | on | an `integer`, `natural` or `positive` signal or port with no range (32 bits in synthesis) |
| `VHD009` | info | off | a port of type `bit` or `bit_vector` |

VHDL forms the rules above understand: a process with a sensitivity list is
combinational logic (`COMB001` says to list the signal or use
`process (all)`), and a process that starts with `wait until
rising_edge(clk);` is a flop, not an implicit state machine (`SYN012`).

Checked on NEORV32 (50 files, its default configuration): no finding about
the translation is left; what remains are inputs and signals that
configuration does not use.

## Configuration

A configuration file has one directive per line; `#` starts a comment.

```
enable  naming                  # a rule, a group, or all
disable W002 STY001
only    width,latch             # everything else off
severity W001 error             # error | warning | info
severity naming info
set name.module  ^[a-z][a-z0-9_]*$
set tb.modules   "tb_* *_bfm"
waive W001 -file "rtl/legacy/*" -reason "frozen IP"
```

Pass it with `-config FILE` (repeatable; later lines win). The same things
can be said on the command line: `-enable X`, `-disable X`, `-only X,Y`,
`-severity RULE=LEVEL`, `-set NAME=VALUE`. A rule that is off is not
computed. A mistake in a configuration (an unknown rule, a bad pattern) is
an error, exit status 2.

Severities: an `error` finding makes mlint exit 1; a `warning` does with
`-Werror`; an `info` finding never does.

| Setting | Default | Used by |
|---|---|---|
| `name.module` | `^[a-z][a-z0-9_]*$` | `NAME001` |
| `name.signal` | `^[a-z][a-z0-9_]*$` | `NAME002` |
| `name.param` | `^[A-Z][A-Za-z0-9_]*$` | `NAME003` |
| `name.clock` | `clk\|clock\|ck` (any case) | `NAME004` |
| `name.reset` | `rst\|reset\|clr\|clear` (any case) | `NAME005`, and which signal a synchronous `if` treats as a reset (`RST001`, `RST002`, `RST004`) |
| `name.active_low` | `(_n\|_ni\|_n_i\|_b\|_an\|n)$` | `NAME006` |
| `name.instance` | `^(u\|i\|g)_` | `NAME007` |
| `name.port_in`, `name.port_out` | `_i$`, `_o$` | `NAME008` |
| `name.typedef` | `_(t\|e\|s\|u)$` | `NAME013` |
| `name.max_length` | `40` | `NAME010` |
| `unused.ignore` | `^_?unused\|_unused$\|^_?nc_\|_nc$` (any case) | `UNU001`..`UNU005` |
| `name.macro` | `^[A-Z_][A-Z0-9_]*$` | `NAME014` |
| `name.interface` | `_if$` | `NAME015` |
| `name.dff` | `(_q\|_ff\|_reg\|_r)[0-9]*$` | `NAME018` |
| `name.constraint` | `_c$` | `NAME016` |
| `fmt.line_length` | `100` | `FMT001` |
| `formal.max_bits` | `16` | `FML001`..`FML003`: free bits one question may enumerate |
| `formal.reg_bits` | `8` | widest register that gets a reachable-value set |
| `formal.fast` | `1` | `0`: search without the shortcuts (the same findings, slower; for tests) |
| `tb.modules` | empty | module names (globs) to treat as testbench code |

Patterns are regular expressions (ECMAScript), matched anywhere in the name
unless anchored.

## Waivers

A waived finding is not printed and does not fail the run; it is counted
(`3 findings (...), 2 waived`), shown with `-show-waived`, and always in the
JSON report with its reason.

In the source, next to the code:

```systemverilog
assign y = a;            // mlint: waive W001 only the low nibble is used
// mlint: waive W001,W004      (alone on its line: applies to the next line)
assign z = b;
// mlint: off SYN002
...                      // a region; "mlint: off" with no rule covers all rules
// mlint: on SYN002
// synthesis translate_off     (also "pragma" and "synopsys"): synth rules off
...
// synthesis translate_on
```

In a waiver file (`-waivers FILE`, the same format as a configuration file):

```
waive RULE[,RULE...] [-file GLOB] [-line N[-M]] [-msg GLOB] [-reason TEXT]
waive CLK001 -file "*/prim_clock_gating.sv" -reason "the clock gate cell"
waive unused -msg "*'dbg_*" -reason "debug taps"
```

`-file` matches the path as printed, or its tail (`-file dut.sv` matches
`rtl/dut.sv`); `-msg` matches the finding's text; `*` and `?` are wildcards.
A waiver that matches nothing is reported, so stale waivers do not pile up.

## Reports

`-json FILE` writes every finding, waived ones included:

```json
{"tool": "mlint", "version": "0.2.0",
 "findings": [{"file": "rtl/a.sv", "line": 12, "col": 5, "rule": "W001", "group": "width",
               "severity": "warning", "text": "...", "waived": false}],
 "summary": {"error": 0, "warning": 1, "info": 0, "waived": 0}}
```

Where mlint knows the signal a finding is about, the finding also has
`"signal"`, its hierarchical path. `mdebug -lint FILE` reads this file and
shows the findings in its viewer, cross-probing to the source line and the
signal's drivers, loads and schematic (docs/DEBUG.md, "Lint findings").

`-html FILE` writes one self-contained page (no server, no network) to
read or pass on: counts by severity and by rule, each finding with the
source lines around it, a filter box, and clicks on a severity or a rule
that show only those. Waived findings are hidden until "show waived" is
ticked, and then carry their reason.

A finding about one signal (unused, undriven, multiple drivers, latches,
divided clocks, formal findings, ...) has a **schematic** button: the
processes and assigns that drive the signal, with what they read (a flop
shows its clock), the signal, then what reads it and what that drives.
Input and output ports are marked. A blue name has a schematic of its own:
click it to walk one step back or forward through the logic. The page holds
the signals the findings name and their neighbours; `mdebug -lint` gives the
full design.

## Speed

mlint uses every logical CPU by default; `-threads N` sets the count
(`-threads 1` for one). The output is the same for any count: every module
body is a task with its own report, and the reports are merged in a fixed
order and sorted. `-stats` prints where the time went.

Measured on a 4-CPU cloud machine (2026-11-10): Ibex (30 module bodies)
lints in 0.1 s, almost all of it parsing and elaboration; a generated design
of 4000 distinct modules (120,000 lines, 12,000 processes) takes 1.3 s on
one thread and 1.0 s on four, of which the rules themselves are 0.16 s and
0.08 s. The same design took 13 s before the signal-joining structure got
path compression, which `mdft` shares.

OpenTitan's top_earlgrey (3,881 module bodies, 49,513 processes, every
default rule, 2026-12-30): 15 s on four threads and 24.5 s on one, down from
25.7 s and 46.8 s. Parsing and elaboration take 2 s, the design model 1.6 s,
clock and reset crossings 3.9 s, formal-assisted checks 2.3 s and the
slang-tidy checks 4.1 s (each check walks the whole design on one thread, so
the longest, about 3.7 s, bounds that stage).

## Adding a rule

1. A row in the table in `src/lintcfg.hpp` (name, group, severity, on or
   off, one line, and the `-explain` text).
2. The check: in `BodyRules` (`src/lintrules.hpp`) if it looks at one module
   body, in `Global` if it needs signals joined across the hierarchy.
3. A marked line in a file under `tests/lint/rules/` (`//~ RULE`); the test
   fails for a rule that has none, and for any finding that is not marked.
