# mvplat: virtual platforms

`mvplat` runs the software of a system before its hardware exists. A
platform is a set of RISC-V harts (or Arm AArch64 or x86-64 processors) and a memory map of peripheral models; the
software is the same ELF file the real board will boot. It is the
counterpart of Synopsys Virtualizer, Cadence Helium and Siemens Vista.

```sh
mvplat prog.elf                                  # the built-in board
mvplat -platform soc.json prog.elf               # a board described in JSON
mvplat -platform soc.json prog.elf -harts 8      # eight harts, on every core
mvplat prog.elf -trace commits.log               # what ran, in spike's format
mvplat -kernel Image -initrd root.cpio -append "console=ttyS0"   # boot Linux under OpenSBI
```

The exit code is the program's own (the test finisher or HTIF `tohost`), so a
software test is a CI job like any other.

**Free and licensed parts.** The engine described here, which includes the
harts, time, several harts on several threads, the bundled devices, the
platform file and the commit log, is part of the free edition
(Apache-2.0). A licensed extension library adds the
following:

- the gdb server (`-gdb`)
- checkpoints (`-save`, `-restore`)
- the profile (`-profile`)
- `mvp` model libraries on the bus (C, C++ and SystemC/TLM-2.0 models, the
  same files `msim -mvp` takes)
- RTL windows simulated by `msim` in lock step, with DMA from the RTL into
  the platform

mvplat loads the extension the first time a run asks for one of these, from
`$MVPLAT_EXT` or from `<prefix>/lib/minisim/libmvplat_ext.so`. The extension
runs on the same engine, not a copy of it: it builds against the
headers installed in `<prefix>/include/minisim/vp` (`vp/ext.hpp` is the
interface). Without the extension, such a run stops with a message that
names what is missing. Sections marked *(extension)* describe these parts.

## What it simulates

**Harts.** RV32GCBV or RV64GCBV (IMAFDC with Zicsr and Zifencei, the B
extension's Zba, Zbb and Zbs, Zbc, Zicond, the scalar-crypto bit
manipulation Zbkb and Zbkx, the byte and halfword atomics Zabha, load-acquire
and store-release Zalasr (LB..LD.AQ, SB..SD.RL and their .AQRL forms;
misaligned addresses raise address-misaligned exceptions), compare and
swap Zacas (AMOCAS.W/D, AMOCAS.Q on RV64 and AMOCAS.D on RV32 with register
pairs, AMOCAS.B/H), half-precision floating point Zfh (every operation,
rounding mode and flag, NaN-boxed in the F registers), BFloat16 Zfbfmin
(FCVT.BF16.S and FCVT.S.BF16, with FLH, FSH, FMV.H.X and FMV.X.H from Zfh),
and the cache-block operations CBO.ZERO, CBO.CLEAN,
CBO.FLUSH and CBO.INVAL with 64-byte blocks; there are no caches, so the
last three only check privilege), in machine,
supervisor and user mode. The program's ELF class picks the width: a 64-bit
ELF file runs on RV64 harts (`misa.MXL` 2, `UXL` and `SXL` fixed at 64), with
the W instructions, LD/SD/LWU, 64-bit atomics (`.D`) and RV64C. Single and
double floating point (F, D) follow IEEE 754 with every rounding mode, the
exception flags in `fflags`, NaN boxing and canonical NaNs, and `mstatus.FS`
(off until software turns it on; dirty after a write, with `SD`). The CSRs:
`mstatus`, `mtvec` (direct and vectored), `mepc`, `mcause`, `mtval`, `mie`,
`mip`, `mscratch`, `mcounteren`, `mcountinhibit`, the cycle, time and
instret counters, `mhartid`, physical memory protection (16 entries, 4-byte grain: OFF, TOR,
NA4 and NAPOT, locked entries, MPRV), and Sdtrig (four address triggers,
see [Debugging](#debugging)). One instruction per cycle; WFI sleeps
until an interrupt is pending. Misaligned loads and stores are done, not
trapped.

**Vectors.** The V extension 1.0: VLEN 128 bits unless `-vlen` (or the
platform's `"vlen"`) says 256, 512 or 1024, ELEN 64. `vsetvl`, `vsetvli`
and `vsetivli` with every SEW from 8 to 64 and LMUL from 1/8 to 8 (a
reserved combination sets `vill`); unit-stride, strided, indexed (ordered
and unordered), segment (2 to 8 fields), whole-register, mask and
fault-only-first loads and stores; the integer, fixed-point (`vxrm`'s four
rounding modes, `vxsat`), mask, reduction and permutation instructions; and
vector floating point at SEW 32 and 64 with the scalar FPU's rounding,
flags and NaNs, the widening and narrowing forms (round-to-odd included),
and `vfrec7`/`vfrsqrt7` from the specification's tables. Tails and inactive
elements are left undisturbed, which the agnostic policies allow. A load or
store that faults leaves `vstart` at the element and `mtval` at its address;
a fault-only-first load past element 0 trims `vl` instead. `mstatus.VS`
works as `FS` does (off until software turns it on, dirty after a write,
with `SD`); `vstart`, `vxsat`, `vxrm`, `vcsr`, `vl`, `vtype` and `vlenb`
are there. Linux turns the vector unit on for the processes that use it.
Zvbb (with Zvkb, its subset) adds `vandn`, `vror`/`vrol` (6-bit `vror.vi`),
`vbrev8`, `vrev8`, `vbrev`, `vclz`, `vctz`, `vcpop.v` and the widening
`vwsll`, checked at every SEW by `tests/vplat/zvbb.c`. Zvfh (with
Zvfhmin) makes SEW 16 half precision for every vector floating-point
instruction, widening to single and narrowing from it, and the conversions
to and from 8, 16 and 32-bit integers; `tests/vplat/zvfh.c` checks each one
against the scalar Zfh instruction in all five rounding modes, flags
included. BFloat16 vectors at SEW 16: Zvfbfmin (`vfncvtbf16.f.f.w`,
`vfwcvtbf16.f.f.v`) and Zvfbfwma (`vfwmaccbf16.vv/.vf`, BFloat16 sources
widened exactly and fused into a single-precision accumulator);
`tests/vplat/bf16.c` checks FCVT.BF16.S against a rounding model written
from the specification and each vector form against the scalar ones.
(QEMU 8.2 reads an F register that is not NaN-boxed as half precision's
canonical NaN, 0x7e00, in FCVT.S.BF16; mvplat uses BFloat16's, 0x7fc0.)
Vector cryptography: Zvkned (AES rounds, `vaesz`, the AES-128 and
AES-256 key schedules), Zvknha and Zvknhb (SHA-256 and SHA-512 message
schedule and rounds), Zvkg (GHASH), Zvksed (SM4 rounds and key
schedule), Zvksh (SM3 message expansion and compression), Zvbc (`vclmul`,
`vclmulh`) and Zvkt; `tests/vplat/zvk.c` checks them on FIPS-197, FIPS
180-4, GCM, GB/T 32907 and GB/T 32905 published answers.

**Supervisor mode and the MMU.** `medeleg` and `mideleg` hand exceptions
and interrupts to supervisor mode; `sstatus`, `sie` and `sip` are the
supervisor's views of the machine registers, with `stvec`, `sscratch`,
`sepc`, `scause`, `stval`, `scounteren` and `satp`. SRET, SFENCE.VMA and the
`mstatus` bits SUM, MXR, TVM, TW and TSR work as the privileged
specification says. `satp` selects Sv32 paging on RV32 (two levels, 4 MiB
megapages) and Sv39, Sv48 or Sv57 on RV64 (three, four or five levels, with
superpages at every level; a virtual address not sign-extended from bit 38,
47 or 56 faults), with a 256-entry TLB per hart
and page faults (causes 12, 13 and 15). No ASIDs (`satp.ASID` reads 0). Svnapot
64 KiB pages on RV64 (`N` on a level-0 leaf whose PPN ends in `1000`);
Svpbmt on RV64: with `menvcfg.PBMTE` set a leaf may say PMA, NC or IO
(the same here, as there are no caches); PBMT 3, any PBMT with PBMTE clear,
or a PBMT on a pointer PTE faults. `menvcfg.CBZE` and `senvcfg.CBZE` read 1,
so CBO.ZERO works in every mode; CBCFE and CBIE are 0, so the others are
machine-mode only. Accessed and dirty bits follow Svade: a page whose A bit is clear,
or a store to a page whose D bit is clear, faults and the supervisor sets
them, as spike and QEMU do by default. The page walk is checked by PMP.

**Hypervisor (H).** RV64 harts have the H extension 1.0 (`misa.H`), as
XiangShan's default configuration does: HS, VS and VU modes; `hstatus`
(SPV, SPVP, GVA, HU, VTVM, VTW, VTSR; VSXL 64), `hedeleg`, `hideleg`,
`hie`, `hip`, `hvip`, `hcounteren`, `htimedelta`, `htval`, `htinst`,
`henvcfg` (PBMTE), `hgatp`, the VS CSRs (`vsstatus`, `vsie`, `vstvec`,
`vsscratch`, `vsepc`, `vscause`, `vstval`, `vsip`, `vsatp`), `mtval2`,
`mtinst`, and `mstatus.MPV` and `GVA`. Two-stage translation: the VS stage
under `vsatp` (Sv39, Sv48, Sv57) and the G stage under `hgatp` (Sv39x4,
Sv48x4, Sv57x4; every G-stage access is a user one); each VS-stage
page-table read goes through the G stage too. A G-stage refusal is a
guest-page fault (causes 20, 21, 23) with the guest physical address >> 2
in `htval` or `mtval2`, and `htinst` / `mtinst` 0x3000 when the access was
the implicit page-table read (0 otherwise). In V=1 the supervisor CSRs are
the VS ones; H and VS CSRs, SRET with VTSR, WFI with VTW, SFENCE.VMA with
VTVM, HFENCE and HLV/HSV are virtual-instruction faults (cause 22); ECALL
from VS is cause 10; VS interrupts (from `hvip`) delegated with `hideleg`
reach the guest as supervisor ones. HLV, HLVX and HSV from M or HS (and U
with `hstatus.HU`) translate as `hstatus.SPVP` says, and so do M-mode
loads and stores with `mstatus.MPRV` and `MPV`. No VMIDs (`hgatp.VMID`
reads 0) and no guest external interrupts (GEILEN 0). Code in V=1 runs in
the interpreter, not the translator; SFENCE.VMA in VS and HFENCE empty the
whole translation cache. RV32 harts and `libmvplat_ref.so`'s profiles
(NutShell, Rocket Chip) have no H.
The PLIC has two contexts per hart, as QEMU's `virt` does: context 2*h*
interrupts hart *h* in machine mode (MEIP) and 2*h*+1 in supervisor mode
(SEIP).

Give a Linux platform a PLIC source count that is not a multiple of 32
above 32 (QEMU's `virt` has 95). Linux's `sifive-plic` driver sizes each
hart's saved enable bits as `riscv,ndev / 32` words but writes word
`ndev / 32` when it masks source `ndev`, 4 bytes past the end; with 64
sources that lands in the next 8-byte heap object and, on a multi-hart
boot, shows up seconds later as a slab freelist crash in `kmalloc`.

The RISC-V architecture tests all pass, 837 programs: ui, um, ua, uc, uf,
ud, uzba, uzbb, uzbc, uzbs, uzicond, uzbkb, uzbkx, uzabha, uzacas,
uzabha_zacas and uzfh for RV32 and RV64, both bare (`p`) and under the riscv-tests supervisor with
paging on (`v`, Sv32 and Sv39, and RV64's ui, um, ua and uc under Sv48
too), mi and si for both, and RV64's mzicbo and ssvnapot; and the vector
benchmarks vec-daxpy, vec-memcpy, vec-sgemm and vec-strcmp at VLEN 128 and
512, 845 runs. `tests/mvplat_isa.sh` runs them. riscv-tests has no
instruction-level vector suite, so `tests/mvplat.sh` adds two: loops that
clang vectorizes, each compared with the same loop compiled scalar (at VLEN
128 and 1024, with LMUL 1 to 8 groups), and the
instructions a vectorizer seldom emits (slides, gathers, compress, fixed
point in every rounding mode, segments, strides, fault-only-first, `vstart`
after a trap, `vsetvl` corners, the estimates) against scalar models; both
on RV32 and RV64; together they use 226 distinct vector instruction forms.
The vector loops run under Linux too, in three processes at once.

**Time.** Each hart runs a quantum of cycles (`-quantum`, default 1000 in parallel rounds, 10000 when the harts take turns) on
its own and then the platform synchronises: devices see time move and
interrupts are re-evaluated. This is SystemC TLM-2.0's temporal decoupling.
A quantum ends early at the next timer compare and at the next callback an
mvp model has armed, so timer interrupts and model delays arrive on time
whatever the quantum.

**Several harts, several threads.** With `-parallel` (or `-threads N`, or
`"serial": false` in the platform file) harts run in parallel rounds, one
per thread (`-threads N`, default every CPU). Each hart's stores go to its own write
buffer during a round and are written back in hart order at its end;
accesses with side effects (peripheral registers, atomics, LR/SC, HTIF) wait
for the ordered phase of the round and happen in hart order there. The run
therefore does not depend on the thread count or on the operating system's
scheduler: the console, the commit log and the profile are the same, byte
for byte, on 1 thread and on 64. The test suite checks exactly that.

**Taking turns** is the default with several harts (`-serial`, or
`"serial": true` in the platform file, says so explicitly): the harts take
turns on one thread, each running to the end of the
quantum, and store to memory directly, with no write buffers and no
ordered phase. That is another interleaving than the parallel rounds give
(each hart sees the others' stores of earlier turns at once), still the
same on every run. Every hart then runs on the fast loop and the
translator, where a write buffer would hold them to the general path, so
an SMP operating system runs about as fast as on one hart. The harts also
share one translation of their paged (supervisor and user) code, each with
its own table of indirect jumps, so the kernel is translated once rather
than once per hart, and the quantum is 10000 cycles unless `-quantum` or
the platform file says otherwise (a turn costs a switch; with no thread
waiting on another, longer turns are cheaper). Linux on 2 harts boots to
the BusyBox shell and powers off in about 1.4 s with `-serial`, level with
QEMU 8.2's virt board, against 20 s in parallel rounds, which is why turns
are the default. A hart's LR reservation
ends with its turn (an SC after the other harts ran fails, and the loop
around it tries again).

**At once on several threads** (`-mt`): each hart runs on a host thread of
its own, the way QEMU's MTTCG does, storing to memory directly and running
translated code, with no write buffers. AMOs are host atomics (`lock xadd`,
`xchg`, or a `lock cmpxchg` loop), and SC succeeds when the word still holds
the value LR read (a `lock cmpxchg`), so LR/SC loops work between harts that
really run at once. The harts share one translation of their paged code as
when taking turns: a lock guards its tables, a hart remembers the blocks it
has looked up so that only a block new to it takes the lock, jumps between
blocks are patched with one aligned store, and the buffer is emptied only
with every other hart stopped between slices. A round is 1000000 cycles
unless `-quantum` says otherwise (it paces the devices and ends at the next
timer compare), and within it each hart runs slices of 10000 cycles, so an
interrupt another hart raises (an IPI) is taken within a slice. A hart in
WFI sleeps on its thread until an interrupt comes or every other hart has
reached the end of the round. A run is not the same twice: the
interleaving is the host's. On a 4-CPU host four harts each running their
own loop finish in half the time they take in turns; Linux's boot, which
mostly waits on hart 0, gains nothing from it there (about 1.3 s on 2 harts
and 1.7 s on 4, against 1.2 s and 1.4 s in turns). A program that waits for
the other harts to arrive must count them (`tests/vplat/smp.c` built with
`-DNHARTS=4`): with `-mt` one may start long after another.

## The platform file

JSON, with `//` and `/* */` comments. Numbers may be written as strings, in
hex, with `K`, `M`, `G` suffixes for sizes. Paths are relative to the file.

```json
{
  "name": "my-soc",
  "harts": 2,
  "mhz": 100,                // hart clock (default 100)
  "mtime_hz": 10000000,      // CLINT mtime rate (default 10 MHz)
  "quantum": 1000,           // cycles between synchronisations
  "reset": "0x80000000",     // the pc before an ELF entry point overrides it
  "vlen": 128,               // vector register bits: 128 (default), 256, 512, 1024
  "devices": [
    {"type": "finisher",  "base": "0x00100000"},
    {"type": "clint",     "base": "0x02000000"},
    {"type": "plic",      "base": "0x0c000000", "sources": 32},
    {"type": "uart16550", "name": "uart0", "base": "0x10000000", "irq": 10, "input": "hi\n"},
    {"type": "rom",       "name": "boot", "base": "0x00001000", "size": "4K", "file": "boot.bin"},
    {"type": "ram",       "name": "dram", "base": "0x80000000", "size": "128M"},
    {"type": "mvp", "name": "models", "irq": 20,
     "sources": ["dma.c", "codec.cpp"], "cflags": "-DFAST",
     "env": {"DMA_BASE": "0x40000000"}},
    {"type": "rtl", "name": "acc", "base": "0x40100000", "size": "0x1000", "irq": 30,
     "msim": ["acc.sv", "acc_tb.sv", "-top", "acc_tb"]}
  ]
}
```

Without `-platform`, the built-in `virt32` board is used: the finisher,
CLINT, PLIC and UART above, and 128 MiB of RAM at `0x80000000` (`-map` prints
it). It is the address map most RISC-V bare-metal software already targets.

| Device | Registers | Notes |
| --- | --- | --- |
| `ram`, `rom` | plain memory | `file` (and `offset`) preloads it; a ROM refuses writes with an access fault |
| `uart16550` | 16550 at `base + (index << shift)` | transmit goes to stdout; `input` (or `-input` for the first UART) is what it receives; interrupt on receive data and on THR empty |
| `clint` | `msip` at `4*h`, `mtimecmp` at `0x4000 + 8*h`, `mtime` at `0xbff8` | `mtime` follows the asking hart's cycle count |
| `plic` | priorities, pending, per-hart enables, threshold, claim/complete | one M-mode context per hart; level-triggered sources |
| `finisher` | `0x5555` passes, `0x3333 \| code << 16` fails with `code` | the SiFive test device |
| `virtio-blk` | virtio over MMIO, version 2 (VIRTIO 1.2, 4.2), one queue | a disk: `file` is a raw image, `irq` its PLIC source; writes stay in the run unless `"write": true`, `"readonly": true` refuses them. See "Disks" |
| `virtio-net` | virtio over MMIO, version 2, a receive and a transmit queue | an Ethernet interface: `mac`, `irq`, `backend` (`user` or `dgram` with `local` and `remote` socket paths), `pcap`. See "Networks" |
| `virtio-console` | virtio over MMIO, version 2, one port | a console (Linux's `hvc0`): output to stdout, `input` typed once the guest has printed and been quiet for 100 ms of simulated time. `output`: a file for the output instead, or `none`. `socket`: a Unix stream socket a host program already listens on (relative to the platform file); the output is sent to it and what it sends is the guest's input, read between quanta, so such a run is not repeatable. Android's emulated HALs reach their host this way (`tests/vplat/android/cfhost.py`) |
| `virtio-rng` | virtio over MMIO, version 2, one queue (5.4) | random bytes (Linux's `hw_random`, Android's entropy): the same every run for a `seed` |
| `goldfish-rtc` | `TIME_LOW` / `TIME_HIGH` at 0x00 / 0x04, alarm at 0x08 / 0x0c, `IRQ_ENABLED` 0x10, `CLEAR_ALARM` 0x14, `ALARM_STATUS` 0x18, `CLEAR_INTERRUPT` 0x1c | the real-time clock of Android's emulator boards (Linux's `rtc-goldfish`, device tree `google,goldfish-rtc`): nanoseconds since 1970, `epoch` (seconds, default 2026-01-01) plus simulated time; `irq` for the alarm |
| `virtio-gpu` | virtio over MMIO or PCI, version 2, a control and a cursor queue (5.7; 2D by default, 3D with `renderer`; no EDID) | a display of `width` x `height` (default 720 x 1280), one scanout: GET_DISPLAY_INFO, RESOURCE_CREATE_2D / UNREF, ATTACH / DETACH_BACKING, TRANSFER_TO_HOST_2D, SET_SCANOUT, RESOURCE_FLUSH, fences; cursor commands are taken and not drawn. `screen`: a PPM file the scanout is written to when the run ends. `frames`: a file prefix the scanout is also written to every `frame_ms` (default 1000) of simulated time while it changes, as `PREFIX-<simulated ms>.ppm` (for watching a boot). Linux's `virtio_gpu` (DRM, dumb buffers), so Android's minigbm allocator and composer. `"renderer": "gfxstream"` (behind a `pcie` host with an `mmio64` window): 3D, see [virtio-gpu 3D](#virtio-gpu-3d) |
| `pcie` | PCI Express host, ECAM (PCIe 6.0, 7.2.2), `buses` × 1 MiB at `base`; a memory window `mmio` / `mmio_size` (default 0x40000000, 1 GiB), and a 64-bit prefetchable one `mmio64` / `mmio64_size` (none by default) for a 3D virtio-gpu's host-visible memory BAR | `devices`: virtio-blk, virtio-net, virtio-console, virtio-rng or virtio-gpu entries (no `base`), on bus 0 at 01.0 up, each with a 64-bit 16 KiB BAR0 holding the virtio PCI structures (VIRTIO 1.2, 4.1, modern only: common configuration, ISR, device configuration, notifications); INTx level interrupts, INTA of device *d* on PLIC source `irq` + *d* % 4, given to the kernel as an `interrupt-map`. What Android's kernels (no virtio-mmio) need |
| `mvp` | the library's own map (`mvp_add_device`) | see below |
| `rtl` | whatever the RTL decodes | see below |

A program with a `tohost` symbol (the RISC-V tests, proxy kernels) can also
end the run through HTIF: `(code << 1) | 1` written to `tohost`.

## mvp models on the platform *(extension)*

An `mvp` device is a library of models written against `mvp.h`: exactly the
files `msim -mvp` takes. `sources` builds it (with `mvp/mvp.c`, the shared
runtime); `lib` names one already built. The models register their own
devices and addresses; `env` sets the environment variables they read
before they do. Line *n* of the library's interrupts (`mvp_set_irq`) is PLIC
source `irq + n`. A model's `mvp_after_ps` callbacks run at their time, on
the platform's clock, so a UART model's character time is the same here as
in RTL simulation.

So one model serves twice: under `msim -mvp` the RTL CPU drives it over
AXI4-Lite; under `mvplat` the instruction-set simulator does. The SystemC
adapter in `mvp_tlm.h` comes along, which puts any TLM-2.0 target on the
platform's bus (`cflags` / `env` carry the SystemC paths, as in VPROTO.md).

## RTL in the platform *(extension)*

An `rtl` device gives a window of the map to a block simulated by `msim`.
`mvplat` starts `msim` with the arguments in `msim` (paths beside the platform
file are found), adding `mvp/sv/mvp_vp.sv` and `mvp/mvp_vp.c`; the testbench
instances `mvp_vp_master`, an AXI4-Lite master, wires it to the block and
drives a clock and a reset:

```systemverilog
mvp_vp_master #(.ADDR_W(32), .DATA_W(32), .IRQ_N(1)) vp (
    .aclk(clk), .aresetn(rst_n),
    .awaddr, .awprot, .awvalid, .awready, .wdata, .wstrb, .wvalid, .wready,
    .bresp, .bvalid, .bready, .araddr, .arprot, .arvalid, .arready,
    .rdata, .rresp, .rvalid, .rready, .irq(irq));
```

The two simulators run in lock step over a socket pair, with no wall clock in
between:

- At every quantum the platform tells the RTL to run up to the platform's
  time; the RTL answers with its interrupt lines (PLIC sources `irq` to
  `irq + irq_lines - 1`).
- When a hart reaches the window, the RTL is first brought to the hart's
  time, then performs the access as an AXI4-Lite transaction on the bus
  width, with byte strobes for narrow writes. The hart waits for the RTL's
  answer, and its own clock moves on by the time the transaction took.
  `SLVERR` and `DECERR` arrive as access faults.
- When the program ends, the platform ends the simulation with `$finish`, so
  `final` blocks run, and `msim`'s exit code is checked: if it is not 0, the
  run fails.

**DMA from RTL.** A bus master in the RTL (a DMA engine, a second CPU)
reaches the platform's memory map through `mvp_vp_slave`, an AXI4-Lite slave
in the same file:

```systemverilog
mvp_vp_slave #(.ADDR_W(32), .DATA_W(32)) mem (
    .aclk(clk), .aresetn(rst_n),
    .awaddr, .awprot, .awvalid, .awready, .wdata, .wstrb, .wvalid, .wready,
    .bresp, .bvalid, .bready, .araddr, .arprot, .arvalid, .arready,
    .rdata, .rresp, .rvalid, .rready);
```

Each transfer is one bus word with its byte strobes. The platform serves it
at once, from RAM, ROM or a peripheral, at the RTL's time. An address that
nothing maps, a write to ROM, or a device that refuses the access answers
SLVERR. The platform address is the AXI address plus the device's
`dma_offset` (default 0). As with any other store, a hart executes code that
DMA wrote only after `FENCE.I`.

`rtl_base` is the address the RTL sees for the window's first byte (default
0). One `rtl` device per platform. `MVPLAT_MSIM` (or `msim_path` in the
device) names the simulator when it is not on `PATH`.

## A cycle-accurate core model: xj-e2

`-cpumodel xj-e2` times every instruction with a model of the Xianji-E2
cores (the BMC core of the Xuanji SoC): the interpreter still does what each
instruction does, and the model (`src/vp/xj_e2.hpp`) decides the cycle it
issues in. `mcycle`, `cycle` and, through the CLINT, `mtime` follow that
cycle, so the software sees the core's real time. The rules are the E2
timing specification; the core's RTL is compared with them instruction by
instruction.

| Part | Timing |
| --- | --- |
| Pipeline | IF1 IF2 ID EX MEM WB, in order; an instruction issues when it enters EX |
| Dual issue | two a cycle unless the second reads or writes the first's destination, both transfer control, both multiply/divide, both are floating point, or either is serialising (CSR, FENCE, AMO, LR/SC, system); two memory ports; a fetch queue lets an instruction issue with a correctly predicted taken branch before it |
| Results | ALU 1 cycle (forwarding), load 2 (one bubble), MUL 3, DIV 20 (W 12, not pipelined), FADD/FMUL/FMA 4, other FP 2, FDIV.S 12, FDIV.D 19, FSQRT.S 14, FSQRT.D 26 (not pipelined) |
| Branches | gshare 4096 x 2 bits and a 256-entry BTB in IF1, 8-entry return stack; a wrong prediction costs 3 bubbles, a JAL the BTB missed 2 |
| Refetch | traps 4 bubbles; xRET, FENCE.I, SFENCE.VMA and CSR writes (not to the FP CSRs or the scratch registers) 3 |
| TLBs | ITLB 8, DTLB 16 entries, fully associative, LRU; a miss walks the page table through the L2 |
| L1 | I and D 32 KiB, 4 ways, 64-byte lines, true LRU; D write-back with MESI states; one outstanding miss, hits go on under it |
| L2 | shared, inclusive, 512 KiB, 8 ways, 4 banks busy 2 cycles an access, 12 cycles to data; a directory of the L1 copies; another core giving up a line adds 4 cycles (8 if dirty) |
| Memory | one AXI4 port busy 8 cycles a line, 120 cycles to data; devices 20 cycles, uncached |

Every number is a setting: `-cpumodel xj-e2,l2kib=1024,memlat=150`. The
keys are `l1kib l1ways l2kib l2ways l2banks l2lat l2busy memlat membusy
snooplat dirtylat mmiolat mispredict bht btb ras itlb dtlb mullat divlat
divwlat fplat fmisclat fdivs fdivd fsqrts fsqrtd`, and five for sizing the
core: `issue` (2, instructions a cycle), `memports` (2, memory accesses a
cycle), `loaduse` (2,
cycles from a load hit to its use), `latealu` (0; 1: an ALU instruction may
run in MEM, taking a load's or a same-cycle ALU result with no bubble, its
own result a cycle later) and `pairtaken` (1: issue past a correctly
predicted taken branch in the same cycle, as the fetch queue allows; 0
without one).

More settings for sizing it: `bp` (the conditional-branch direction
predictor: 0 bimodal, 1 gshare, the default, 2 tournament of the two with a
chooser, 3 TAGE with a bimodal base and four tagged tables of `tage`
entries, histories 5, 11, 22 and 44), `loop` (1: a 16-entry loop predictor
that overrides on a confident trip count), `itc` (an indirect-jump target
cache of that many entries by pc and global history; 0 none), `ras` (0
turns the return stack off), and an L1 D prefetcher: `prefetch` (0 none, 1
next line on a miss and on the first use of a prefetched line, 2 stride by
pc), `pfdegree` lines ahead and `pfqueue` prefetches in flight, never across
a 4 KiB page. The statistics then add the conditional, return and indirect
mispredictions and the prefetches issued, used and late.

With several harts, the one furthest behind always runs next, so the cores
meet in the L2 in the order of their cycles, and a run is the same every
time. A hart in WFI keeps its cycle; another hart's interrupt wakes it at
that hart's cycle. Every hart is interpreted (no translation): about 14
MIPS, so a 4-core Ubuntu kernel boots to `/init` and powers off in about 40
s. `-cpumodel-from N` runs the first N instructions (all harts together) as
usual and times the rest: boot fast, then time the workload.
`-cpumodel-stats FILE` writes each core's cycles, instructions, pairs,
branch mispredictions, cache and TLB misses and snoops, then the cycles in
which nothing issued by what the next instruction waited for (fetch, load
use, another dependence, a busy unit, serialising, memory) and the
instructions that could not join a cycle with room, by the rule that kept
them out.

`tests/vplat/xje2.c` checks the model against cycle counts worked out by
hand from the table (dual issue, forwarding, load use, MUL, FADD, L2 and
memory latency).

## Arm core models: a53, a35, a7

For AArch64 platforms mvplat has two levels of model for in-order Armv8.0-A
cores of the a53 and a35 class: an instruction-level model (`-cpu a53`,
`-cpu a35`) and a cycle-level model on the engine of xj-e2 (`-cpumodel a53`,
`-cpumodel a35`; it implies `-cpu` of the same name unless `-cpu` says
otherwise, e.g. `-cpu default`).

These are models of cores of that class written from public material. They
are not Arm's, not endorsed by Arm and not cycle-exact against any particular
silicon; MIDR_EL1 has implementer 0 (software use), never Arm's code (a53:
`0x000fa530`, a35: `0x000fa350`; a platform file's `"midr"` overrides it).
"Cortex" is a trademark of Arm Limited.

**Instruction level (`-cpu`, or `"cpu"` in the platform file).** The processor
is Armv8.0-A as these cores are built without the optional Cryptographic
Extension: the ID registers show FP, AdvSIMD and CRC32 and nothing later (no
SVE, SME, MTE, PAuth, BTI, LSE), and the instructions of later versions are
UNDEFINED: LSE atomics and CAS/CASP, LDAPR, LDLAR/STLLR, the non-hint PAuth
instructions (PACIA, AUTIA, PACGA, RETAA, BRAA, LDRAA ...), half-precision
scalar arithmetic, SQRDMLAH/SQRDMLSH, SDOT/UDOT, CFINV/XAFLAG/AXFLAG and SVE
/ SME. The hint-space PAuth and BTI instructions (PACIASP, AUTIASP, BTI) stay
NOPs, as on any Armv8.0 processor, so a kernel or a program built for later
versions with those hints still runs. CTR_EL0 says the L1 I is VIPT and
cache maintenance is needed (no DIC / IDC); CLIDR_EL1 and CCSIDR_EL1 describe
L1 I, L1 D and the L2 (with `-cpumodel`, the model's sizes). An Ubuntu arm64
kernel shows `Features: fp asimd evtstrm crc32 cpuid` and `CPU part: 0xa53`.

**Cycle level (`-cpumodel a53[,KEY=VALUE...]`).** The same in-order engine as
xj-e2 (caches, the shared inclusive L2 with a directory, branch predictors,
TLBs, issue rules, the run order of the cores, the statistics) with an A64
front end (`src/vp/a64timing.hpp`) that tells it what each instruction reads
and writes (integer, SIMD/FP, SP and NZCV registers, the base write-back of
pre/post-indexed and pair forms), its latency and its data address, and a
walker for the VMSAv8-64 tables, whose descriptors are read through the L2.
The numbers come from the cores' Technical Reference Manuals (sizes and
shape) and LLVM's scheduling model `AArch64SchedA53.td` (latencies, issue
width, the mispredict penalty; LLVM uses it for both cores):

| | a53 | a35 |
| --- | --- | --- |
| Issue | 2 a cycle, one load/store pipe, past a predicted taken branch | 2 a cycle, one load/store pipe, not past a taken branch |
| Results | ALU 1 (a shifted or extended operand 2), load to use 3, MUL/MADD 3, SDIV/UDIV 12 (W 8), FP 4, FMA 8, FP moves 2, FDIV S 13 / D 22, FSQRT S 12 / D 22 | the same; FDIV S 14 / D 29, FSQRT 14 / 29; 128-bit vector operations a cycle more (64-bit datapath) |
| Branches | gshare 4096, BTB 256, return stack 8, indirect 256; a misprediction 9 cycles | gshare 1024, BTB 128, return stack 8, no indirect predictor; 8 cycles |
| TLBs | micro ITLB and DTLB 10, main TLB 512 4-way (2 cycles) | the same, main TLB 2-way |
| L1 | I 32 KiB 2-way, D 32 KiB 4-way, next-line D prefetch 2 deep | the same, 1 deep |
| L2 | 512 KiB 16-way, 13 cycles | 256 KiB 8-way, 12 cycles |
| Memory | 150 cycles to data | 150 cycles |

Every number is a setting, with the xj-e2 keys plus `l1ikib l1iways` (an L1
I unlike the D), `stlb stlbways stlblat` (the main TLB), `fmalat` and
`qtwice`: calibrate with `-cpumodel a53,l2kib=1024,l2lat=15,memlat=180` to a
given SoC. `-cpumodel-from` and `-cpumodel-stats` work as for xj-e2.

`tests/vplat/a64/a53t.c` (on `tests/vplat/a64/timed.json`, whose counter
runs at the core clock) checks the issue width and every latency above to
the hundredth of a cycle; `cores.c` checks the ID registers and the
UNDEFINED instructions. CoreMark (clang -O2 -mcpu=cortex-a53) gives 3.40
CoreMark/MHz under a53 and 3.03 under a35, in the range published for these
cores. A 2-core Ubuntu 6.8 kernel boots to a shell under `-cpumodel a53` in
about 47 s (about 13 MIPS).

**AArch32 at EL0.** With `-cpu a53` or `a35` an AArch64 kernel can run
32-bit programs: ID_AA64PFR0_EL1 says EL0 has AArch32, and an ERET to an
SPSR with M = 0x10 enters it. mvplat then runs A32 and T32
(`src/vp/a32.inc`): the whole base instruction set of EL0 (data processing,
multiply and divide, saturating, packing and parallel instructions, loads
and stores of every form, exclusives and load-acquire / store-release,
LDM/STM, branches and interworking, IT blocks, TBB/TBH, CBZ, CRC32), the
EL0 CP15 registers (TPIDRURO, TPIDRURW, CNTFRQ, CNTVCT, CNTPCT, the CP15
barriers when SCTLR_EL1.CP15BEN allows them), VFPv4 with 32 D registers and
Advanced SIMD with the Armv8 additions (VSEL, VMAXNM, VRINT, VCVTA ...;
`src/vp/a32simd.inc`, on the same FpCore as A64, with the standard FPSCR
value for Advanced SIMD). The registers are the AArch64 ones (R0-R14 in
X0-X14, D<2n>/D<2n+1> in V<n>, FPSCR in FPSR and FPCR); an exception from
AArch32 goes to VBAR_EL1 + 0x600 with the AArch32 CPSR in SPSR_EL1 and the
syndrome's IL bit clear for a 16-bit T32 instruction. The AArch32 ID
registers (ID_PFR0 ... MVFR2) describe that, so the kernel's compat hwcaps
are `half thumb fastmult vfp edsp neon vfpv3 tls vfpv4 idiva idivt lpae
evtstrm crc32`. Ubuntu's armhf BusyBox runs under the Ubuntu arm64 kernel
(signals included), and `tests/vplat/a32/difftest32.sh` checks random A32
and T32 blocks (integer, VFP, Advanced SIMD, loads and stores) register by
register against qemu-arm, run as a separate program. With `-cpumodel`,
32-bit code is timed by the AArch32 front end described under the a7. The default processor (no `-cpu`) stays
AArch64-only at EL0. Big-endian data (SETEND) is UNDEFINED, as
SCTLR_EL1.SED makes it.

**The a7 (`-cpu a7`, `-cpumodel a7`).** A model of in-order Armv7-A cores
of the a7 class (the class of the BMC SoCs' application cores): AArch32
only, at PL0 and PL1, with the Multiprocessing, Large Physical Address,
Virtualization (its divide; no Hyp mode) and Generic Timer extensions,
VFPv4-D32 and Advanced SIMD v2. The board is the same built-in arm board
(GICv3, PL011, virtio, PSCI); a 32-bit Arm ELF (machine 40) or a Linux ARM
zImage chooses the a7 by itself (or `"arch": "arm"` in a platform file).
A zImage is loaded at the RAM's base + 0x8000 and entered in Supervisor
mode with r0 0, r1 0xffffffff and r2 the device tree (`arm,armv7`,
`arm,armv7-timer`, PSCI over HVC); the device tree and initrd go in the
first 256 MiB. MIDR is `0x000fa070` (implementer 0, as for the others).

`src/vp/a32sys.inc` adds the privileged state: the seven modes with their
banked R8-R14 and SPSRs, exception entry (to VBAR or the high vectors, with
SCTLR.TE choosing T32) and return (SUBS PC, LR, MOVS PC, LR, LDM with ^ and
the PC, RFE, ERET), CPS, SRS, MRS / MSR of CPSR and SPSR, STM / LDM of the
User registers; CP15 at PL1 (ID, SCTLR, ACTLR, CPACR, TTBR0/1 32 and 64
bit, TTBCR, DACR, DFSR / IFSR / DFAR / IFAR, PAR and ATS1C*, the cache and
branch predictor maintenance as no-ops, TLB maintenance by all, MVA, ASID,
local or Inner Shareable, PRRR / NMRR (MAIR0/1), VBAR, CONTEXTIDR, the
thread ID registers, the generic timer, the GICv3 CPU interface by CP15);
CP14 debug registers read as zero (DBGDIDR 0: no debug architecture);
FPEXC.EN and CPACR gate VFP and Advanced SIMD (UNDEFINED while off, so a
kernel's lazy VFP switching works); FPSID, MVFR0/1. Translation is VMSAv7:
the short-descriptor format (sections, supersections, large and small
pages, the 16 domains with client / manager / no access, AP[2:0] and the
SCTLR.AFE access flag model, XN, PXN, WXN / UWXN, nG with the CONTEXTIDR
ASID) and the long-descriptor format (TTBCR.EAE: T0SZ / T1SZ, 1 GiB and
2 MiB blocks and 4 KiB pages, 40-bit output addresses), with the fault
status in each format (DFSR.LPAE, the domain, WnR). The instructions Armv8
added to AArch32 are UNDEFINED on the a7: CRC32, LDA / STL and their
exclusive forms, VSEL, VMAXNM / VMINNM, VRINT, VCVTA/N/P/M, f16 <-> f64
conversions.

Ubuntu 24.04's armhf generic kernel (6.8, LPAE) boots to a BusyBox shell on
2 processors in about 23 s, and on 4 with `-mt`; the kernel reports
`ARMv7 Processor [000fa070]`, hwcaps `half thumb fastmult vfp edsp neon
vfpv3 tls vfpv4 idiva idivt vfpd32 lpae evtstrm` (no Armv8 ones) and
`CPU part: 0xa07`. `tests/vplat/a32/a7sys.S` checks the modes, the
exceptions from User mode, both translation formats with their fault codes,
ATS1CPR and FPEXC on the bare board; `difftest32.sh ... a7` runs random
Armv7-A blocks under the 32-bit kernel against `qemu-arm -cpu cortex-a7`.

**Cycle level for AArch32 (`-cpumodel a7`, and 32-bit code on a53 /
a35).** `src/vp/a32timing.hpp` is the A32 and T32 front end of the same
engine: the kind of each instruction, its registers (R0-R14, the D
registers, the flags), its data address (every addressing form, LDM / STM /
PUSH / POP by their first address), what its control transfer is (B / BL
and their conditional forms, BX LR, POP or LDM with the PC from the stack
as returns, BLX as calls, LDR PC and data processing to the PC as
indirect), exception returns and CP15 writes that change the translation
regime as serialising. An instruction that fails its condition (or its IT
condition) takes an ALU slot and reads only the flags. The a7's settings:

| | a7 |
| --- | --- |
| Issue | 2 a cycle (partial dual issue), one load/store pipe, not past a taken branch |
| Results | ALU 1, load to use 3, MUL 3 (long 4), SDIV/UDIV 12, VFP 4, VMLA/VFMA 8, VFP moves 2, VDIV S 18 / D 32, VSQRT S 17 / D 32; Q-form Advanced SIMD a cycle more (64-bit datapath) |
| Branches | gshare 512, BTB 64, return stack 8; a misprediction 8 cycles |
| TLBs | micro ITLB and DTLB 10, main TLB 256 2-way |
| L1 / L2 | I 32 KiB 2-way, D 32 KiB 4-way; L2 512 KiB 8-way, 15 cycles; memory 150 |

The sizes are the TRM's; the TRM gives no instruction timings, so the
latencies are estimates of the a35's class, to be calibrated to a given SoC
with the same keys. `tests/vplat/a32/a7t.S` (on `tests/vplat/a32/timed7.json`)
checks each to the hundredth of a cycle. CoreMark (clang -O2
-mcpu=cortex-a7, 400 iterations) gives about 2.97 CoreMark/MHz in A32 and
2.71 in T32 under the model.

Not yet: EL2 / Hyp mode and EL3 / Monitor mode (HVC and SMC go to the
built-in firmware), the PMU (PMCCNTR), big-endian data, the AArch32 EL1 of
the a53 / a35 (their EL1 stays AArch64), and the optional Cryptographic
Extension.

## Booting an operating system

mvplat boots firmware and a kernel the way QEMU's `virt` board does, with the
same options:

```sh
mvplat -platform board.json -bios fw_dynamic.elf -kernel Image \
       -initrd root.cpio -append "console=ttyS0 rdinit=/init" -harts 4
```

- `-bios FILE` is the firmware, run first in machine mode on every hart:
  OpenSBI's `fw_dynamic` (an ELF or a raw binary; position-independent
  firmware linked at 0 runs from the start of RAM). With `-kernel` and no
  `-bios`, mvplat takes `$MVPLAT_BIOS` or the `fw_dynamic.elf` that the
  distribution's `opensbi` package installs.
- `-kernel FILE` is the kernel: a raw `Image` goes at RAM + 2 MiB (4 MiB on
  RV32), an ELF where it is linked. The firmware starts it in supervisor mode.
- `-initrd FILE` goes just below the device tree; `-append TEXT` becomes
  `/chosen/bootargs`.
- Every hart starts at the firmware with `a0` = hart id, `a1` = the device
  tree and `a2` = OpenSBI's `struct fw_dynamic_info` (next address, next mode
  = supervisor, any boot hart).

The device tree is made from the platform: a `cpu` node per hart (with
`riscv,isa`, `mmu-type` and its interrupt controller), a `memory` node per
RAM, and the CLINT (`riscv,clint0`), PLIC (`riscv,plic0`), each 16550 UART
(`ns16550a`; the first is `stdout-path`), each virtio device (`virtio,mmio`)
and the finisher (`sifive,test1` with
`syscon-poweroff` and `syscon-reboot`), with the compatible strings that
OpenSBI, Linux, U-Boot and Zephyr already have drivers for. It sits at the top
of the first RAM on a 2 MiB boundary. `-dump-dtb FILE` writes it out
(`dtc -I dtb -O dts FILE` shows it), and `-dtb FILE` passes another one
instead.

Checked: OpenSBI 1.7 (Ubuntu 24.04's `opensbi` package) starts on 1 to 8
harts, finds the UART, the ACLINT timer and IPIs, the PLIC and the syscon
reset from the tree, and starts the other harts through SBI HSM. Ubuntu
24.04's stock riscv64 kernel (6.8, `tests/vplat/get-linux.sh` fetches it)
boots to `/init` in an initramfs on 1 to 4 harts, with its console on the
16550 through the 8250 driver and interrupts from the PLIC, and powers the
board off (exit code 0). One hart takes about 870 million instructions, 20 s
on the machine this was measured on. `tests/vplat/linux_init.c` is the
`/init` the test uses (`tests/vplat/build.sh` builds it and the initramfs).
Ubuntu's static BusyBox, built for `rv64gc` (floating point included), runs
as the user space: its shell reads what `-input` types and runs it.
`-input` with `-kernel` or `-bios` holds the characters back until the
kernel's driver turns the receive interrupt on (a driver empties the FIFO
when it sets the port up, so earlier characters would be lost), as if they
were typed once the system is up.

Android: an unmodified AOSP Cuttlefish riscv64 build boots on mvplat to its
boot animation, drawn on the `virtio-gpu` screen. [ANDROID.md](ANDROID.md)
has the recipe (`tests/vplat/android/run.sh`) and how far it gets.

## Debugging

`-trace FILE` writes a commit log, one line per instruction with the
register written and the memory touched, in spike's format, so a run can be
compared line by line with another simulator.

Each RISC-V hart has four Sdtrig triggers for the software on it
(`tselect`, `tdata1`, `tdata2`, `tinfo`, `tcontrol`): address match
triggers, mcontrol (type 2) or mcontrol6 (type 6), on an instruction fetch,
a load, a store or an AMO, equal to, at or above, or below `tdata2`, in M, S
or U mode; a hit raises a breakpoint exception (cause 3, tval the address).
In M mode they fire only with `tcontrol.MTE` set, which a trap into M
clears and `mret` restores. Not implemented: debug mode actions, chaining,
data value match, count, icount, itrigger and etrigger.

*(extension)* `-gdb PORT` waits for gdb before the first instruction (`-gdb 0` takes any
free port and `-gdb-portfile FILE` writes it down). gdb sees one thread per
hart and needs no setup: the server sends the `riscv:rv32` or `riscv:rv64` target
description, with the machine CSRs and the vector unit (`v0`-`v31` at
VLEN bits and the vector CSRs). Supported: breakpoints (`Z0`, `Z1`),
watchpoints on write, read and access (`Z2`, `Z3`, `Z4`), single step,
continue, Ctrl-C, register and memory reads and writes, detach and kill. An `ebreak` in the program stops in gdb rather
than trapping when gdb is attached. The platform is all-stop. Checkpoints
keep the vector registers, `vl`, `vtype`, `vstart`, `vxrm` and `vxsat`; a
checkpoint restores only at the VLEN it was saved with.

*(extension)* `-profile FILE` (or `-` for stdout) writes the instruction mix of every hart,
the hot functions (from the ELF symbols), and the accesses each peripheral
received. On AArch64 it counts every instruction by encoding class (loads,
stores, pairs, exclusives, LSE atomics, branches, ALU, SIMD and FP, system),
at EL0 and EL1 apart, the exceptions taken by class (system calls, page
faults, interrupts), and samples one instruction address in 97 for the hot
functions: from the ELF, or for a kernel from `-profile-syms FILE` (a
`/proc/kallsyms` or `System.map`).

## DiffTest reference model

`libmvplat_ref.so` (installed in `lib/minisim`) is mvplat's engine as the
reference model of [DiffTest](https://github.com/OpenXiangShan/difftest),
the co-simulation framework that checks a RISC-V design instruction by
instruction against a reference: each time the design commits an
instruction, DiffTest runs one on the reference and compares the
registers. The library exports the C functions DiffTest loads from NEMU or
Spike (`difftest_init_v2`, `difftest_memcpy`, `difftest_regcpy`,
`difftest_exec`, `difftest_raise_intr`, `difftest_skip_one`,
`difftest_guided_exec`, `difftest_load_flash`, ...), so a design wired to
DiffTest uses it in their place:

```sh
emu --diff <prefix>/lib/minisim/libmvplat_ref.so -i prog.bin
```

The reference is one RV64 hart with RAM at 0x8000_0000 (2 GiB unless
DiffTest sets the size) and flash at 0x1000_0000 (64 KiB) and 0x4000_0000
(4 KiB), where Rocket Chip and NutShell start; each holds a jump to
0x8000_0000 until DiffTest loads its own. The design's device accesses are
not run here (DiffTest copies the design's registers over instead), and an
interrupt is taken only when DiffTest says the design took one.

DiffTest's register block depends on how the design was configured; its
size, which DiffTest passes to `difftest_init_v2`, picks one of two:

| Block | Size | Design | misa | Also |
|---|---|---|---|---|
| integer registers, CSRs, pc | 408 bytes | NutShell | RV64IMAC, S, U | |
| the same with f0-f31 and fcsr | 672 bytes | Rocket Chip | RV64IMAFDC, S, U | as Rocket Chip: software can clear and set M, A, F, D and C in misa; access faults cannot be delegated (medeleg bits 1, 5, 7); mtval is 0 for a misaligned jump target; mstatus.FS reads Dirty whenever it is not Off; marchid 1, mimpid 0x20181004 |

In both, as in DiffTest's own NEMU and Spike configurations for them,
there is no PMP and there are no triggers (their CSRs are illegal; user mode
reaches all memory), and misaligned loads and stores trap.

`tests/mvplat_difftest.sh` drives the library the way DiffTest does
(`tests/vplat/difftest_check.cpp`) on `tests/vplat/difftest.c`, both block
layouts; where the design would take an interrupt the driver stands in for
it with `difftest_raise_intr`. With `MVPLAT_DIFFTEST_OTHER` set to another
reference library it also runs both in lockstep and compares them after
every instruction. Against Spike built as DiffTest's reference for Rocket
Chip (`make CPU=ROCKET_CHIP` in its `difftest` directory), the test program
and all 134 RV64 riscv-tests (ui, um, ua, uc, uf, ud, mi, si, built for
RV64IMAFDC) agree on every instruction.

Not yet: H, V and the other extensions of XiangShan's block (its own
layout), store comparison (`difftest_store_commit` returns 0) and more than
one hart.

## Checkpoints *(extension)*

`-save FILE` saves the platform when the run stops: every hart, every
device, all of memory (only the pages that hold something). Use it with
`-max-cycles` to stop after a boot, and `-restore FILE` to start any number of
later runs from there; a restored run continues exactly as the original
would have. `-restore` checks that the platform file describes the same
board. A platform with an `mvp` library or an `rtl` window cannot be saved:
their state lives outside the platform, and the save says so.

### Disks

`-disk FILE` puts a raw disk image on a `virtio-blk` device (Linux's
`/dev/vda`; repeat it for `vdb`, `vdc`, ...), in the virtio-mmio slots of
QEMU's virt board: `0x10001000` up, `0x1000` apart, PLIC sources 1 up. The
device tree gets a `virtio,mmio` node for each. The guest's writes stay in
the run (the image is mapped copy-on-write) unless `-disk-write` lets them
reach the file, or the platform file says `"write": true`. A request is
served when the driver notifies the queue, before the notifying store
retires: an instant disk, so a run stays deterministic.

```
mkfs.ext4 -d rootdir root.img 64M
mvplat -platform linux.json -bios fw_dynamic.elf -kernel Image -disk root.img \
       -append "console=ttyS0 root=/dev/vda rw"
```

Checked: Ubuntu 24.04's kernel mounts an ext4 image on `/dev/vda`, reads and
writes it (`debugfs` sees the written file with `-disk-write`), and boots
with its root file system on the disk and no initramfs.
`tests/vplat/virtio.c` is a bare-metal driver that tests the device itself:
reads, a two-sector read, a write read back, flush, `GET_ID`, a read past the
end (`IOERR`), an unknown request (`UNSUPP`) and the interrupt.

### Networks

`-net user` puts a `virtio-net` interface (Linux's `eth0`; repeat for
`eth1`, ...) in the next virtio-mmio slot, with MAC `52:54:00:12:34:56` (the
last byte counts up). Its back end is a built-in gateway at `10.0.2.2`
(`52:54:00:12:35:02`) that answers ARP and ICMP echo: enough to bring an
interface up and ping, with nothing on the host and the same result every
run. It forwards nothing beyond that (no TCP/UDP to the host or the internet
yet).

`-net dgram:LOCAL,REMOTE` connects the interface to Unix datagram sockets,
one Ethernet frame per datagram: it binds `LOCAL` and sends to `REMOTE`. Two
platforms given each other's paths share a link; a program on the host can
be the other end (`tests/vplat/echo_peer.py` is the one the test uses).
Frames that arrive are taken every 100 us of simulated time. `-net-pcap FILE`
records the first interface's frames, both ways, for Wireshark or tcpdump.

```
mvplat -platform linux.json -bios fw_dynamic.elf -kernel Image -initrd rootfs.cpio -net user \
       -append "console=ttyS0" -input "ifconfig eth0 10.0.2.15 up; ping -c 2 10.0.2.2"
```

(Ubuntu's kernel has no `ip=` autoconfiguration built in, so the address is
set from user space.)

Checked: Ubuntu 24.04's kernel brings `eth0` up and BusyBox's `ping`
reaches the gateway. `tests/vplat/vnet.c` is a bare-metal driver that
checks the device itself (ARP, ICMP checksums, the interrupt, the dgram
link). A platform with a `dgram` interface cannot be checkpointed.

### A virtio console

`-vcon` adds a `virtio-console` in the next virtio-mmio slot and sends
`-input` to it instead of the first UART. Linux uses it with
`console=hvc0`. Input waits until the guest has printed something and then
been quiet for 100 ms of simulated time, as a person types at a prompt:
characters that arrive while a system is still starting are lost to it, and
virtio has no register that says the driver is ready to read, as the 16550's
receive interrupt enable does. `tests/vplat/vcon.c` is a bare-metal driver
for it.

## Options

| Option | |
| --- | --- |
| `-platform FILE` | the platform (default: the built-in `virt32`) |
| `-elf FILE` | the program (or give it as the first plain argument) |
| `-harts N` | override the platform's hart count |
| `-threads N`, `-j N` | threads for the harts (default: every CPU) |
| `-quantum N` | cycles between synchronisations (default 1000; 10000 when the harts take turns) |
| `-serial` | harts take turns on one thread, no write buffers (the default with several harts; see above) |
| `-parallel` | parallel rounds with write buffers, on `-threads` threads (also implied by `-threads`) |
| `-mt` | each hart on a thread of its own at once, translated, AMOs as host atomics (QEMU's MTTCG; not the same twice; see above) |
| `-mhz F` | hart clock |
| `-max-cycles N` | stop after N cycles, exit code 4 |
| `-input TEXT` | what the first UART receives |
| `-input-at S:TEXT` | `TEXT` reaches the first UART at `S` seconds of simulated time; repeatable. The same run every time: for scripts that type into a system once it is up (an Android shell minutes into its boot) |
| `-stdin` | what arrives on standard input goes to the first UART, read between quanta: an interactive console, or a pipe |
| `-trace FILE` | commit log |
| `-bios FILE`, `-kernel FILE`, `-initrd FILE`, `-append TEXT` | boot firmware and a kernel (see "Booting an operating system") |
| `-dtb FILE`, `-dump-dtb FILE` | pass another device tree; write the platform's and exit |
| `-mmu sv39\|sv48\|sv57` | the largest paging mode the device tree offers an RV64 OS (default `sv39`; the platform file's `"mmu"` too). The harts take Sv39, Sv48 and Sv57 whatever it says |
| `-mte` | AArch64: the Memory Tagging Extension and its tag memory (the platform file's `"mte"` too; see "Arm (AArch64)") |
| `-vlen BITS` | the vector registers' length: 128 (default), 256, 512 or 1024 (the platform file's `"vlen"` too) |
| `-disk FILE`, `-disk-write` | a raw disk image on virtio-blk; let writes reach the file (see "Disks") |
| `-vcon` | a virtio console; `-input` goes to it (see "A virtio console") |
| `-net user`, `-net dgram:LOCAL,REMOTE`, `-net-pcap FILE` | a virtio-net interface and its back end; record its frames (see "Networks") |
| `-profile FILE` | profile (`-`: stdout) *(extension)* |
| `-nic user\|dgram:LOCAL,REMOTE`, `-net-fwd [HOST:]PORT:GUESTPORT` | x86-64: an Intel 82574L Ethernet adapter; TCP ports forwarded to the guest (see "x86-64") |
| `-rng-seed HEX\|random\|none` | RISC-V, AArch64: `/chosen/rng-seed` in the device tree, the entropy the kernel's random number generator starts from. Default: 32 fixed bytes, so runs repeat; without a seed Linux spends much of its boot collecting timer jitter (about half the instructions of an Ubuntu 6.8 boot to a shell) |
| `-vnc [HOST:]PORT` | x86-64: a VNC server for the display, keyboard and mouse (see "x86-64") |
| `-gdb PORT`, `-gdb-portfile FILE` | gdb server *(extension)* |
| `-save FILE`, `-restore FILE` | checkpoints *(extension)* |
| `-map` | print the memory map |
| `-q` | no summary line |

Exit codes: the program's own; 2 for a usage, platform or model error; 3
when every hart waits for an interrupt nothing can send; 4 at `-max-cycles`.

## Performance

Measured on the container this was developed in (4 cores), with
`tests/vplat/bench.c` (a sieve and a CRC per hart, no sharing):

| Run | Speed |
| --- | --- |
| 1 hart | 150 to 170 MIPS |
| 4 harts, 4 threads | 190 to 200 MIPS in all |

Each hart keeps a cache of decoded instructions (262144 entries, by
physical address, so `SFENCE.VMA` and `satp` writes leave it alone),
so an instruction is fetched, expanded from its compressed form and split
into fields once. A hart in machine mode with no trace, profile,
breakpoint, watchpoint, single step, write buffer, PMP lock or MPRV runs a
fast loop: the common integer, branch, load and store instructions (RV32I,
RV64I, MUL and MULW) go straight from the cache, each handler jumping to
the next one's. A run of them up to a jump or branch becomes a basic block
(16384 per hart, up to 32 instructions each) that runs with no pc or budget
check inside; it is built from the cache and dropped with it. The same
loop runs supervisor and user code with paging on: instructions from pages
the hart has already fetched from at that privilege, loads and stores
through the data page caches below; a miss leaves for the general path,
which fills them. On this loop alone (`-nojit`) Linux boots to a BusyBox
shell in about 4.5 s. It leaves, before the instruction, at anything else: a
cache miss, a CSR, a device or `tohost` access, the last 7 bytes of a
memory region, the end of the quantum. A 2.1 G-instruction RV64IMAC
program (integer loops, a CRC, a sieve) runs at about 670 MIPS this way (136 before).
As the ISA allows, a hart sees a store to code only after
it executes `FENCE.I`. The hart keeps a copy of each page it decoded
instructions from (up to 512 pages), and `FENCE.I` drops only what came
from pages that differ from their copy, however they were changed (a store
on any path, DMA, another hart). Those pages are also read-only on the host
(Linux and macOS): the first store to one faults and marks it written, so
`FENCE.I` compares only pages written since it last looked
(`MVPLAT_NO_WTRACK=1` compares them all). Linux runs about 4,600 `FENCE.I`
while it boots, and they drop about 100 pages in all. Loading a program, a
debugger write and `-restore` empty the cache. With paging on, the page that instructions were last
fetched from stays translated and PMP-checked until the next `SFENCE.VMA`,
`satp` or PMP write or change of privilege. Loads and stores with paging on
keep the same for the last 256 pages of plain memory each read and wrote
(a page any part of which is a device, is only partly allowed by PMP, or holds
`tohost` takes the general path). Linux boots at about 180 MIPS. Loads and
stores to plain memory with nothing to check
(no PMP in force, no watchpoint, no write buffer) take an inline path. RAM is
mapped on first touch, so a large memory costs nothing until it is used. A
co-simulated RTL access costs two socket round trips plus the RTL's own
simulation time.

F, D and vector floating point runs on the host's IEEE hardware. Setting
the host's rounding mode and reading its exception flags costs far more
than the operation itself, so the common case skips them: round to nearest
even, operands that are normal or zero, and a result clear of the overflow
and underflow thresholds. Then inexact is the only flag the operation can
raise, and an exact test (the rounding error of a sum, or the remainder of
a product, quotient or square root through a fused multiply-add) tells
whether it did; a fused multiply-add takes this path once the inexact flag
is already set. Everything else goes through the host's rounding mode and
flags, and results and flags are the same either way (`tests/test_fpu.cpp`
compares the two on random and edge-case operands;
`MVPLAT_NO_HARDFLOAT=1` turns the fast path off). A 216 M-instruction RV64
program of double matrix products and single divides and square roots
runs 2.4 times as fast with it (2.5 s against 6.1 s).

On x86-64 hosts (Linux, macOS) an RV64 hart that would run the fast loop
runs translated code instead (`src/vp/jit.hpp`; `-nojit` turns it off). A
block of up to 64 instructions (RV64I, M, Zbb, the compressed forms,
FENCE) becomes x86-64 code: up to seven of its busiest registers live in
host registers, a jump or branch to a known address goes straight to the
next block once that exists, and JALR looks its target up in a table. In
machine mode, loads and stores go straight to host memory after one range
check. In supervisor and user mode with paging on, a block is found by
virtual pc through the fetch page record and translated from the physical
address the pc has then (so another mapping of the same code gets its own
translation); it links straight only to blocks in its own page, and goes
to others through the table, which is emptied with the TLB (SFENCE.VMA
with an address empties only that address's 4 KiB page, unless the
address lies in a superpage something was translated through since the
last full flush; then everything in its 1 GiB, the largest page that can
map it with Sv39). Loads, stores,
the AMOs, LR and SC (one hart, or taking turns; in machine mode too, with
the range check) and CBO.ZERO look their page up in the
hart's data page caches (2048 pages each, emptied in O(1) by an epoch in
the tags) inline. A load or store that misses fills the cache from the
TLB or a page walk and goes back into its block; a device, a fault, an
access across a page or a misaligned AMO leaves for the general path. A
block is translated the second time its pc is looked for, so a pc where
a turn or an interrupt left off once costs no translation. Harts taking
turns share the translations; FENCE.I on one hart drops a page's only if
the page differs from what they were translated from. CSRRCI on sstatus in
supervisor mode (clearing SIE, which lets no interrupt in) and plain reads
of sstatus (CSRRS or CSRRC with x0, CSRRSI with 0) are translated;
other CSR instructions leave. The budget is checked once per block; when
the quantum ends inside a block, a counting copy of that block runs the
rest exactly, so a run retires the same instructions on the same cycles
as with `-nojit`. Translations are dropped when FENCE.I finds a code page
changed, and with the decoded-instruction cache (a new program). With one hart and no device that
keeps time of its own, run() lets up to 64 quanta go by at once and cuts
back to the quantum boundary after the first device access, which is what
the quanta would have done.

With `bench/mvplat/run.sh` (best of 3, wall clock, QEMU 8.2 with TCG on
the same host), the translator brings CoreMark (4000 iterations) from 3.6 s
to 0.40 s (QEMU 0.78 s), Dhrystone from 2.1 s to 0.28 s (QEMU 0.54 s), and
each of the 17 Embench programs ahead of QEMU (0.04 to 0.19 s against 0.10
to 0.28 s). Linux (one hart) boots to the BusyBox shell and powers off in about
1.0 s, best of 5 (QEMU 1.29 s on the same host; 4.4 s with `-nojit`). Floating point and
vector instructions still run on the general path.

## Arm (AArch64)

mvplat also runs AArch64 software. An AArch64 ELF file (machine 183) or a
Linux arm64 `Image` picks the built-in arm board by itself; a platform file
picks it with `"arch": "aarch64"`.

```sh
mvplat prog.elf                         # bare metal, on the arm board
mvplat prog.elf -harts 4                # four processors; PSCI starts 1 to 3
mvplat -kernel Image -initrd root.cpio -append "console=ttyAMA0"
```

The processor model is written from Arm's public architecture reference
(DDI 0487), not from another simulator, and it is not a model of any Arm
core: `MIDR_EL1` has implementer 0. It implements Armv8.0-A at EL0 and EL1:

- **Instructions.** The A64 base set, floating point and Advanced SIMD
  (NEON). Floating point follows the architecture's pseudocode: NaN
  propagation and FPCR.DN, flush to zero (FPCR.FZ) with tininess detected
  before rounding, every FPCR rounding mode, the cumulative flags in FPSR,
  the alternative half-precision format (FPCR.AHP), round-to-odd for FCVTXN,
  and the reciprocal and reciprocal-square-root estimates bit for bit; the
  saturating integer operations set FPSR.QC. In Advanced SIMD, half
  precision is there for conversions only (SVE has FP16 arithmetic). From Armv8.1: the large-system
  extension atomics (LDADD and the rest, SWP, CAS, CASP) and CRC32 /
  CRC32C, as `ID_AA64ISAR0_EL1` says. `ID_AA64PFR0_EL1` reports CSV2 and
  CSV3 (the model does not speculate), so Linux needs no page-table
  isolation. From Armv8.3 and Armv8.5: pointer authentication (FEAT_PAuth:
  PACIA .. XPACD, PACGA, the PAC hints, RETAA / RETAB, BRAA, BLRAA and the
  Z forms, ERETAA / ERETAB, LDRAA / LDRAB, the five keys, SCTLR_EL1.EnIA /
  EnIB / EnDA / EnDB, TBI and TBID) and branch target identification
  (FEAT_BTI: BTYPE from BR, BR x16 / x17 and BLR, guarded pages from the
  descriptors' GP bit, BTI c / j / jc and PACIASP / PACIBSP as landing
  pads with SCTLR_EL1.BT0 / BT1, the Branch Target exception, BTYPE in
  SPSR_EL1). `ID_AA64ISAR1_EL1` reports API and GPI: the code is an
  IMPLEMENTATION DEFINED keyed mix, not QARMA, and a failed check leaves
  an error code in the pointer (no FPAC). Ubuntu's 6.8 kernel reports
  "Address authentication (IMP DEF algorithm)" and "Branch Target
  Identification" and runs with both. From Armv9: the Scalable Vector
  Extension, SVE and SVE2, at a vector length of 128 bits (`ID_AA64PFR0_EL1`
  SVE, `ID_AA64ZFR0_EL1` SVEver 1; ZCR_EL1.LEN is kept and the length stays
  128 bits): the Z, P and FFR registers (V registers are the low halves of
  the Z registers), the CPACR_EL1.ZEN trap; the integer, predicate,
  permute, reduction and element-count instructions; every load and store
  (contiguous, replicating, structure, first-faulting and non-faulting with
  FFR, gathers and scatters with vector + immediate, scalar + 32-bit and
  64-bit offsets, prefetches as no-ops); floating point in half, single and
  double precision (FPCR.FZ16 for half; FADDV as the architecture's pairwise
  tree, FADDA in order; FTMAD, FTSSEL, FEXPA, FCMLA, FCADD); SVE2's widening,
  narrowing, saturating, complex, pairwise, bitwise and histogram
  instructions, MATCH, the two-register TBL / SPLICE / EXT, and SDOT /
  UDOT / CDOT. WHILERW / WHILEWR follow the pseudocode (a difference below
  one element gives all true; QEMU 8.2 gives none). Not there: the optional
  parts (SVE2-AES, -SHA3, -SM4, -BitPerm, the 8-bit and 64-bit matrix
  multiplies, BFloat16), FP16 arithmetic in Advanced SIMD, and SVE
  instructions in the translator (they run one at a time). Linux reports
  `sve` and `sve2` and keeps each process's SVE state across context
  switches. The Scalable Matrix Extension, SME, at a streaming vector
  length of 128 bits (`ID_AA64PFR1_EL1` SME 1; `ID_AA64SMFR0_EL1` FA64,
  I16I64, F64F64, I8I32, F16F32, B16F32, F32F32; SMCR_EL1.LEN is kept and
  the length stays 128 bits): PSTATE.SM and PSTATE.ZA through SMSTART,
  SMSTOP and SVCR (a change of SM zeroes the Z, P and FFR registers and
  sets FPSR to 0x0800009f; enabling ZA zeroes it), TPIDR2_EL0, the
  CPACR_EL1.SMEN trap (EC 0x1d) and its streaming (SMTC 2), ZA (SMTC 3)
  and illegal-instruction (SMTC 1) checks; SVE in streaming mode traps by
  SMEN instead of ZEN, and with SMCR_EL1.FA64 0 the Advanced SIMD vector
  instructions, structure loads and stores, FFR, gathers, scatters and the
  other non-streaming SVE instructions are refused. The ZA array (16 rows
  of 16 bytes) with its byte to quadword tiles: LD1B .. LD1Q and ST1B ..
  ST1Q of horizontal and vertical tile slices, LDR / STR of ZA, MOVA,
  ZERO, ADDHA / ADDVA, the outer products FMOPA / FMOPS (single, double, and
  half into single), BFMOPA / BFMOPS, SMOPA / UMOPA / SUMOPA / USMOPA and
  their subtracting forms (8-bit into 32-bit tiles, 16-bit into 64-bit),
  RDSVL, ADDSVL, ADDSPL, and the streaming-only REVD, SCLAMP, UCLAMP and
  PSEL. The floating-point outer products round by FPCR and flush by FZ /
  FZ16, but make default NaNs and set no FPSR flags; the BFloat16 ones
  round to odd and flush denormals (no FEAT_EBF16). Linux (the GKI 6.12
  kernel; Ubuntu's 6.8 is built without SME) reports `sme` and its
  sub-features and keeps each process's ZA and streaming state. QEMU 8.2,
  the reference of the random tests, is wrong in a few places (it leaves
  inactive elements of vertical slice loads, puts 8-bit outer products in
  the wrong rows, sign-extends large 16-bit unsigned products and sets FPSR
  flags from FMOPA): `tests/vplat/a64/sme.c` checks those cases. SME2
  (`ID_AA64PFR1_EL1` SME 2; `ID_AA64SMFR0_EL1` SMEver 1, I16I32, BI32I32):
  ZT0 with LDR, STR, ZERO, MOVT, LUTI2 and LUTI4 and its traps (PSTATE.ZA 0:
  SMTC 3; SMCR_EL1.EZT0 0: SMTC 4); MOVA of two and four tile slices or ZA
  array vectors; the ZA array operations on single vectors and on vector
  groups (vgx2, vgx4): ADD / SUB and FADD / FSUB accumulating, ADD / SUB
  array results, FMLA / FMLS, the dot products (SDOT, UDOT, USDOT, SUDOT
  four-way and two-way, FDOT, BFDOT, and the vertical SVDOT, UVDOT, SUVDOT,
  USVDOT, FVDOT, BFVDOT), SMLAL .. UMLSL, SMLALL .. USMLALL, FMLAL, FMLSL,
  BFMLAL, BFMLSL; predicate-as-counter registers (PTRUE, WHILE with vlx2 /
  vlx4 and into predicate pairs, PEXT, CNTP) and the multi-vector LD1 / ST1
  / LDNT1 / STNT1, consecutive and strided; the multi-vector SMAX .. FMINNM,
  SRSHL / URSHL, SQDMULH, ADD, SCLAMP / UCLAMP / FCLAMP, FCVT / FCVTN /
  BFCVT / BFCVTN, FCVTZS, FCVTZU, SCVTF, UCVTF, FRINTA / M / N / P, SUNPK /
  UUNPK, the narrowing SQRSHR .. SQRSHRUN and SQCVT .. SQCVTUN, ZIP, UZP,
  SEL; BMOPA / BMOPS and the two-way SMOPA / UMOPA / SMOPS / UMOPS; and the
  SVE-encoded FCLAMP, BFMLSLB / BFMLSLT, two-way FDOT, SDOT, UDOT (streaming
  mode only: no FEAT_SVE2p1). The decode tables (`src/vp/a64sme2dec.inc`,
  `a64sme2par.inc`) are generated by `tools/vp/sme2gen.sh` from the decode
  pseudocode of Arm's Armv9.4-A specification as translated to Sail
  (github.com/rems-project/sail-arm, BSD 3-Clause Clear), in the
  specification's matching order; the execute code in `a64sme2.inc` follows
  that pseudocode. `tests/vplat/a64/sme2.c` checks results computed from the
  pseudocode, `sme2cov.c` runs every one of the about 520 encoding forms
  (only the forms a 128-bit length leaves unallocated, four 64-bit tile
  slices and quadword ZIP / UZP, are left out), and Linux (GKI 6.12)
  reports `sme2 smei16i32 smebi32i32` and keeps each process's ZT0. No
  second implementation is used for SME2: QEMU 8.2 has none.
- **MTE** (`-mte`, or `"mte": true` in the platform file; FEAT_MTE, MTE2,
  MTE3 with asymmetric checks; `ID_AA64PFR1_EL1` MTE 3, `GMID_EL1` BS 4).
  A 4-bit allocation tag for each 16-byte granule of RAM, kept beside the
  RAM in memory the host gives on first touch; IRG (the RGSR_EL1 LFSR with
  GCR_EL1.RRND 0, a per-processor generator with RRND 1), GMI, ADDG, SUBG,
  SUBP, SUBPS; LDG, STG, STZG, ST2G, STZ2G (all index forms), STGP, LDGM,
  STGM, STZGM, DC GVA, DC GZVA; the tag check of loads and stores (SVE,
  SME, atomics and exclusives included) to Normal Tagged memory (MAIR 0xf0)
  under SCTLR_EL1.ATA / ATA0 and TCF / TCF0: synchronous (data abort, DFSC
  0x11, FAR with the tag), asynchronous (TFSR_EL1, TFSRE0_EL1), asymmetric;
  PSTATE.TCO (MSR, the TCO register, set on exception entry, SPSR bit 25),
  TCR_EL1.TCMA0 / TCMA1. Pages that are checked stay off the fast tables, so
  only their accesses take the slower way. Written from the Armv9.4-A
  pseudocode (sail-arm); `tests/vplat/a64/mte.c` checks it, and Linux (GKI
  6.12) reports `mte mte3`; a user program with `PROT_MTE` memory gets the
  same results as under `qemu-aarch64 -cpu max` (SIGSEGV with SEGV_MTESERR,
  then SEGV_MTEAERR in asynchronous mode). Off by default, as QEMU's
  `mte=on` and phones' firmware: a kernel built with `KASAN_HW_TAGS` (GKI)
  turns on its own tag checks when it sees MTE, and boots about 1.9 times
  slower (`kasan=off` avoids that and keeps MTE for user space). Not yet:
  SME2.1 and later, FEAT_MTE4 and the other MTE additions, the crypto
  extensions, PAN and the rest of Armv8.1, and AArch32 (there with
  `-cpu a53` or `a35`, at EL0: see the Arm core models).
- **Exceptions.** Synchronous exceptions with ESR_EL1, FAR_EL1 and ELR_EL1,
  IRQs, SP_EL0/SP_EL1 selection, EL0 traps of system registers. HVC and SMC
  from EL1 go to a built-in firmware with PSCI 1.1 (`CPU_ON`, `CPU_OFF`,
  `AFFINITY_INFO`, `SYSTEM_OFF`, `SYSTEM_RESET`, `PSCI_FEATURES`) and SMCCC
  1.1; there is no EL2 or EL3.
- **Memory.** VMSAv8-64 stage 1 with the 4 KiB granule through TTBR0 and
  TTBR1, block and page descriptors, the access permissions, PXN and UXN,
  the access flag, ASIDs (8 or 16 bits), top-byte ignore, `AT` into PAR_EL1
  and `TLBI`. Exclusive loads and stores with a monitor per processor.
- **Devices.** A GICv3 (distributor and one redistributor per processor,
  affinity routing, single security state, the system-register CPU
  interface; no ITS or LPIs), the generic timer (physical and virtual, PPIs
  30 and 27), a PL011 UART, the test finisher, the goldfish RTC, and the
  same virtio devices as on RISC-V (block, network, console, entropy, GPU),
  on virtio-mmio or behind a `pcie` host (generic ECAM, INTx on four SPIs
  from its `"irq"`). `-disk`, `-net` and `-vcon` add virtio-mmio devices at
  `0x0a000000` up, `0x1000` apart, on SPIs 16 up. `tests/vplat/a64/pcie.json`
  is the built-in board with a PCIe host.

The built-in arm board:

| Address | Device | Interrupt |
|---|---|---|
| `0x00100000` | test finisher | |
| `0x08000000` | GICv3 distributor | |
| `0x080a0000` | GICv3 redistributors, 128 KiB each | |
| `0x09000000` | PL011 UART | SPI 1 |
| `0x09010000` | goldfish RTC | SPI 2 |
| `0x40000000` | 1 GiB RAM | |

A Linux `Image` is loaded at the start of RAM plus its `text_offset`, the
device tree at the top of the first GiB with the initrd below it, and the
kernel starts at EL1 with `x0` pointing at the device tree. An ELF file
starts at its entry point. Received characters on the PL011 (`-input`,
`-input-at`, `-stdin`) are held until software sets `IMSC.RX` and arrive
1 ms later (Linux's driver empties the receive FIFO right after enabling
it).

Ubuntu 24.04's stock arm64 kernel (6.8, the generic `Image`) boots to a
BusyBox shell on the arm board, on one to four processors, in about 8
(one processor) to 11 seconds (four) of host time; `poweroff` ends the run
with exit code 0.

Speed: each 4 KiB page of RAM that code runs from keeps its instructions
decoded, the common integer, branch, load and store forms with a routine
of their own; loads, stores and fetches go through small caches of recent
translations to host memory. The boot above runs at about 115 MIPS on one
processor (65 with nothing decoded ahead). Pages decoded from are watched:
a store to one, by a processor or by a device, drops what was decoded
from it before the next instruction, so code that rewrites itself runs as
it would fetched afresh each time and runs are the same, instruction for
instruction, as with nothing decoded ahead. `MVPLAT_NO_DECODE=1` turns
the decoding off; where the host cannot watch pages (not 4 KiB pages, or
no signals), nothing is decoded ahead.

On x86-64 hosts the decoded instructions that start blocks often (32
times) are translated to host code (`src/vp/a64jit.inc`): a block runs up
to an unconditional branch, a system instruction or the end of its page,
at most 64 instructions, and leaves where a conditional branch is taken.
The integer forms (add and subtract with their flags, logical, moves,
bitfield moves, EXTR, CSEL, CCMP, multiply-add), the branches, and the
loads and stores of general registers (immediate and register offsets,
pairs) become host instructions; loads and stores look up the same small
caches of recent translations inline and call the decoded routine for
anything else (a miss, a page crossing, an unaligned SP, a held exclusive
monitor), and the other instructions are called. A store that writes a
watched code page leaves the block, so the rule above still holds, and
blocks that follow one another on a page run without going back to the
run loop until an interrupt, a device event or the quantum's end is due.
A run is the same, instruction for instruction, as with `-nojit`, which
turns the translation off. On the standard benchmarks (`bench/mvplat`) it
made CoreMark 4.7 times and Dhrystone 4.2 times as fast as decoding alone.

The tests are in `tests/vplat/a64` (`build.sh` builds them with clang);
`calc` compares integer, floating-point and NEON results with the same
program built for the host. `tests/vplat/a64/difftest/difftest.sh`
generates blocks of random register-only instructions (integer, NEON and
floating point, under random FPCR modes) and compares every register,
NZCV and FPSR after each block with QEMU's user-mode emulator, which runs
as a separate program; `tests/mvplat.sh` runs 1500 blocks when
`qemu-aarch64` is installed. `tests/vplat/get-linux-arm64.sh` fetches the
kernel and BusyBox for the Linux test.

Several processors take turns on one thread by default (the same run
every time). With `-mt` each runs on a host thread of its own, at once, a
quantum (20000 cycles by default) per round, storing to memory directly:
exclusive loads and stores, CAS and the LSE atomics use the host's
compare-and-swap (an exclusive store succeeds if memory still holds what
the load read), devices, the GIC and the firmware are used under one lock,
a broadcast TLBI reaches the other processors before their next
instruction and DSB waits for it, and the counter never reads below what
another processor read. A run with `-mt` is not the same twice. Busy work
on three processors ran 1.7 times as fast on a host with two physical
cores.

Not yet on AArch64: the commit log, and the extension's gdb server and
checkpoints (`-profile` works).

## x86-64

mvplat also runs x86-64 software on a built-in PC. An x86-64 ELF file
(machine 62) or a Linux `bzImage` picks it by itself; a platform file picks
it with `"arch": "x86_64"`.

```sh
mvplat prog.elf                         # bare metal: 64-bit mode, ring 0
mvplat prog.elf -harts 4                # four processors; INIT and STARTUP wake 1 to 3
mvplat -kernel bzImage -initrd root.cpio -append "console=ttyS0" -harts 2 -disk root.img
mvplat -bios OVMF.fd                    # UEFI firmware: to the UEFI shell on COM1
mvplat -bios OVMF.fd -keys-at "7:ver
"                                       # ... and type on the PS/2 keyboard
mvplat -bios OVMF.fd -kernel bzImage -initrd root.cpio -append "console=ttyS0"   # Linux through UEFI
```

The processor model is written from the public Intel and AMD manuals (the
Intel SDM and the AMD64 Architecture Programmer's Manual), not from another
simulator, and it is not a model of any vendor's core: CPUID reports the
vendor `MvplatX86CPU` and the brand "mvplat virtual x86-64 processor".

For software that only runs on processors it knows, a platform file may set
the CPUID vendor string and the leaf 1 signature (family, model, stepping)
for compatibility only; this claims nothing about the core behind them:

```json
{"arch": "x86_64", "harts": 1, "ram": "4G", "devices": [],
 "cpuid_vendor": "AuthenticAMD", "cpuid_signature": "0x00a00f00"}
```

Windows is such software: it stops with UNSUPPORTED_PROCESSOR (0x5D) for an
unknown vendor, and takes the local APIC timer as its clock only when it
counts as invariant (ARAT, and on the AMD path family 0x15 or later). With
the file above, OVMF boots the Windows Server 2025 evaluation DVD to Setup's
first page (about 63 simulated seconds). The AMD system and performance
counter MSRs it reads are there: VM_CR (SVM disabled), DE_CFG, HWCR,
SYSCFG, NB_CFG, OSVW, PERF_CTL0-3 and PERF_CTR0-3 (kept, not counting).

For finding why a guest stops, `MVPLAT_X86_STATE=1` prints, at the end of
the run, each processor's registers, the code around rip, the PE image rip
is in (base, size, CodeView PDB name, GUID and age, for public symbols), the
stack with values in that image shown as offsets, and the frame chain.
`MVPLAT_X86_PEEK="ADDR[:N],..."` adds N quadwords at each address (`img+OFF`
for an offset in that image; `list:HEAD:Q` follows a linked list), and
`MVPLAT_X86_DUMP="ADDR:LEN:FILE"` writes memory to a file.
`MVPLAT_X86_MSRLOG=1` reports each MSR access that raises #GP.

- **Modes.** Real mode, 16- and 32-bit protected mode, virtual-8086 mode,
  long mode (64-bit and compatibility). Segmentation with its checks, the
  GDT, LDT, IDT and TSS (no call gates or task switches yet); every exception
  with its error code, double fault and triple fault (a reset); IST stacks.
  SYSCALL / SYSRET, SYSENTER / SYSEXIT, SWAPGS, RDTSCP.
- **Paging.** 32-bit, PAE and 4-level paging with 4 KiB, 2 MiB, 4 MiB and
  1 GiB pages, accessed and dirty bits, NX, CR0.WP, SMEP, global pages
  (no SMAP or PCID yet); INVLPG, and a translation cache of 1024 entries
  per kind of access.
- **Instructions.** The integer set (with the BCD, string and REP forms,
  LOCK, CMPXCHG8B / 16B, MOVBE, POPCNT, CRC32), the x87 unit, MMX (the
  integer instructions on MM0..MM7, which are the x87 registers, and SSE's
  additions to them; not yet the SSSE3 MMX forms or CVTPI2PS and its kin),
  and SSE, SSE2, SSE3, SSSE3, SSE4.1 and SSE4.2 (with PCMPESTRI .. PCMPISTRM
  and DPPS / DPPD), with MXCSR's rounding, flush-to-zero and
  denormals-are-zero modes and its flags; the VEX encodings: AVX and AVX2
  on 128- and 256-bit registers (gathers, masked moves, permutes,
  broadcasts, variable shifts, the 32 compare predicates), FMA, F16C, BMI1,
  BMI2 and LZCNT. FXSAVE / FXRSTOR, XSAVE / XRSTOR / XGETBV / XSETBV for the
  x87, SSE and AVX state. On an x86-64 host the
  x87 instructions run on the host's own unit (the guest state goes in with
  FRSTOR and comes back with FNSAVE), so their values, condition codes and
  stack faults are the hardware's; on other hosts they are computed in
  double precision. No AVX-512, AES-NI, PCLMULQDQ, SHA, RDRAND or
  virtualization (VMX, SVM) yet.
- **The APIC.** Each processor's local APIC in xAPIC (MMIO) and x2APIC
  (MSR) modes: the timer (one-shot, periodic, TSC deadline), IPIs with
  every destination mode and shorthand, INIT and STARTUP, the task
  priority, level-triggered EOIs to the I/O APIC, LINT1 as NMI.
- **The PC.** RAM below 2 GiB and above 4 GiB, an I/O APIC with 24 pins,
  an HPET (3 timers at 100 MHz, legacy routing), the 8254 PIT and port
  0x61, CMOS with the real-time clock (2026-01-01 at power-on),
  port 0xcf9, COM1 (a 16550 with FIFOs and loopback) on IRQ 4,
  the ACPI fixed hardware at 0x600 (PM1 event and control blocks, the PM
  timer, soft-off), the 8042 keyboard controller with a PS/2 keyboard
  (scan code set 2, translated to set 1 when the controller byte says so)
  and a PS/2 mouse (with the wheel mouse ID) on IRQ 1 and 12, port 0x92,
  and the two 8259s (cascaded, edge or level by ICW1 or
  the registers at 0x4d0, rotation, special mask, poll), whose output
  reaches the first processor through LINT0 set to ExtINT (virtual wire
  mode) or while its APIC is off; every ISA interrupt goes to both the
  8259 and the I/O APIC. ACPI tables (RSDP, XSDT, FADT, FACS, MADT, HPET,
  MCFG and a DSDT with the PCI root bridge and \_S5) describe it.
- **PCI** (`src/vp/x86pci.hpp`). Configuration space through ports 0xcf8 /
  0xcfc and through ECAM (256 MiB at 0xe0000000); BARs with sizing, in a
  32-bit window [2 GiB, 0xe0000000), a 64-bit one above the RAM (32 GiB,
  aligned to its size) and I/O ports 0x6000..0xffff; INTx of device d's
  pin p on I/O APIC input 16 + (d + p - 1) % 4 (the DSDT's _PRT), MSI. The
  host bridge (00.0) and the LPC bridge (1f.0) have the register layout and
  IDs of a Q35 chipset (PCIEXBAR, PAM, PMBASE, PIRQ routing), which EDK2's
  OVMF recognizes.
- **Firmware.** `-bios` takes a UEFI flash image (OVMF.fd, 2 or 4 MiB) and
  maps it, writable, at the top of 4 GiB; the first processor starts at
  the reset vector, the others wait for INIT and STARTUP. The firmware
  configuration interface at ports 0x510..0x51b (`src/vp/x86fwcfg.hpp`, the
  interface QEMU documents, with DMA) gives the memory size, the processor
  count, `etc/e820`, the ACPI tables with the `etc/table-loader` commands
  that place them, and the kernel, initrd and command line of `-kernel`,
  `-initrd` and `-append`, which OVMF boots through the kernel's EFI stub.
  The CMOS holds the memory sizes too. OVMF keeps its variables in memory
  (no flash device yet). Port 0xe9 prints a character and port
  0xf4 ends the run with the value written, for bare-metal programs.
  virtio-mmio devices from `-disk`, `-net`, `-vcon` and the platform file
  sit at 0xfeb00000 up, on free ISA interrupts; the kernel command line
  gets their `virtio_mmio.device=` entries.

A bare-metal ELF starts in 64-bit mode at ring 0 with the first 4 GiB
mapped one to one (1 GiB pages), SSE enabled, the stack at the top of low
RAM and RDI pointing at the ACPI RSDP. A `bzImage` is started by the
64-bit boot protocol: the kernel at its preferred address, the zero page
with the e820 map and the RSDP, the command line and the initrd below 1
GiB.

Ubuntu 24.04's generic kernel boots to a BusyBox shell on one to four
processors, reads a virtio disk and powers off; it reaches the shell in
about 2 simulated seconds, in about 14 seconds on one host core (about
205 million instructions per second). The common 64-bit forms (MOV, the
ALU group, TEST, INC / DEC, NOT / NEG, IMUL, LEA, MOVZX / MOVSX, shifts,
PUSH / POP, CALL / RET, jumps, both also through a register or memory,
CMOVcc, SETcc, PAUSE, most of them also with 16-bit operands) are decoded once into a cache by linear address that keeps
their bytes, so rewritten code is decoded again; `MVPLAT_X86_NOCACHE=1`
turns it off (and the translator with it).

On an x86-64 host, code that runs often is translated (`src/vp/x86jit.inc`):
a run of those forms, up to 64 instructions, an unconditional jump or the
page's end, becomes the same instructions on the host working on the
processor's registers in memory, so the flags are the host's own (kept
from one instruction to the next Jcc or CMOVcc without being recomputed).
Memory goes through the same translation cache as the interpreter, inline;
a miss, a device access or a fault calls back into the machine, and a fault
is delivered at its instruction with the flags of the instructions before
it. A block is used only while the code page still holds the bytes it was
made from, and a store into its own page ends it after the instruction, so
rewritten code is always seen. Blocks go on to the next one directly: a
jump to a known address is linked to the block there, an indirect one (RET,
through a register) looks it up in a table, and the block entered checks
the budget, waiting interrupts and its code page's write count (code pages
are watched, read-only on the host until written, so the bytes need not be
compared). SHL, SHR and SAR by a constant are the host's too. About 96% of
the Ubuntu boot's instructions run in translated blocks, about 4.5 times as
fast as with the cache alone.
`MVPLAT_X86_NOJIT=1` turns translation off; without -q the summary says how
many blocks were translated and what share of the instructions ran in them.

The tests are in `tests/vplat/x86` (`build.sh` builds them with gcc on an
x86-64 host). `alu` is generated by `genalu.py`: 736 integer, SSE and x87
instructions with random and boundary inputs under random flags, rounding
and precision modes; the same program built for the host gives
`alu.expected`, so every result, flag and MXCSR or x87 status word must be
the host processor's (the x87 transcendental instructions are left out:
their last bits differ between Intel and AMD processors). `avx` is
generated by `genavx.py` the same way: the VEX instructions at both widths,
with register, memory and RIP-relative operands (`avx.expected` needs a host
with AVX2, FMA, F16C and BMI2). `trap`, `irq` and `smp` check exceptions and
privilege changes, the timers and interrupt controllers, and starting the
other processors. `jit` runs the same code interpreted and translated and
compares, takes page faults in the middle of translated blocks (a load, a
read-modify-write) and rewrites the next instruction of a block from inside
it. `tests/vplat/get-linux-x86.sh` fetches the kernel and
BusyBox for the Linux test.

With `-bios OVMF.fd`, the distribution's OVMF reaches the UEFI shell in
about 4 simulated seconds (about 20 seconds on one host core), and boots the
same Ubuntu kernel to its shell through UEFI. `pc` checks the 8259s
through LINT0, PCI configuration space and fw_cfg; the OVMF tests run when
the `ovmf` package is installed (or `MVPLAT_X86_OVMF` names an image).

- **Display** (`src/vp/x86vga.hpp`, PCI 00:01.0). A display adapter with a
  16 MiB linear framebuffer (BAR0) and the Bochs "DISPI" mode registers
  in a register BAR (BAR2), with the IDs 1234:1111 that OVMF's video
  driver takes: OVMF gives a UEFI GOP on it (1280 x 800, 32 bits). The
  picture goes to a PPM file at the end of the run (`-screen FILE`) and,
  while it changes, every simulated second (`-frames PREFIX`).
- **SATA** (`src/vp/x86ahci.hpp`, PCI 00:1f.2). An AHCI 1.3.1 controller
  with 6 ports: ATA disks from `-sata FILE` (up to 5; READ / WRITE DMA and
  PIO, 28- and 48-bit, IDENTIFY, FLUSH, the power commands; no NCQ) and an
  ATAPI CD/DVD drive from `-cdrom FILE` on the last port (INQUIRY, READ
  CAPACITY, READ (10) / (12), READ TOC, GET CONFIGURATION, MODE SENSE, the
  sense data), port reset and signatures, the received-FIS area, INTx or
  MSI. Images are mapped; writes stay in the run unless `-disk-write`.
- **NVMe** (`src/vp/x86nvme.hpp`, PCI 00:03.0 onwards). One NVM Express 1.4
  controller per `-nvme FILE` (up to 8), one namespace each: the admin
  queue and up to 16 I/O queue pairs, Identify (controller, namespace,
  active list, descriptors), queue create / delete, Get / Set Features,
  Get Log Page, Abort, asynchronous events (held); READ, WRITE, FLUSH,
  Dataset Management and Write Zeroes with PRP lists; INTx or MSI, with the
  interrupt mask registers. Images as for `-sata`.

`-keys-at S:TEXT` types TEXT on the PS/2 keyboard at S simulated seconds
(letters, digits, punctuation with shift, space, Enter for a newline, Tab,
Backspace, Esc) and named keys in braces: `{up}` `{down}` `{left}` `{right}`
`{home}` `{end}` `{pgup}` `{pgdn}` `{ins}` `{del}` `{f1}`..`{f12}` `{enter}`
`{tab}` `{esc}` `{space}` `{bs}`, with modifiers as `{alt+n}`, `{shift+tab}`,
`{ctrl+alt+del}`. The DSDT lists the keyboard, mouse, clock and COM1 behind
the LPC bridge, and the HPET.

`-vnc [HOST:]PORT` serves the display, keyboard and mouse to a VNC viewer
(the Remote Framebuffer protocol of RFC 6143, version 3.8, 3.7 or 3.3; one
viewer at a time). There is no password, so it listens on 127.0.0.1 unless
HOST says otherwise; from another computer, use an SSH tunnel
(`ssh -L 5900:127.0.0.1:5900 host`). A PORT below 100 is a display number
(`-vnc :1` is port 5901). The picture goes out as Raw 64 x 64 tiles that
changed, in the viewer's pixel format (true colour, 8, 16 or 32 bits), about
20 times a second of wall time, and a viewer that takes the DesktopSize
pseudo-encoding follows resolution changes. Keys (X keysyms) become PS/2
set 2 codes, the pointer's moves become PS/2 mouse packets (with the wheel
once the guest turns on the wheel mouse). While every processor idles,
simulated time keeps to the wall clock instead of skipping ahead, and the
run does not end for want of an interrupt, since the viewer may still send
one.

```
mvplat x86.json -bios OVMF.fd -nvme win.img -vnc :0     # then: vncviewer 127.0.0.1:5900
```

`-nic user` (or `-nic dgram:LOCAL,REMOTE`, the back ends of "Networks")
adds an Intel 82574L gigabit Ethernet adapter on PCI (8086:10D3, device 16
on, up to four), which Windows and Linux (`e1000e`) drive with the drivers
they ship. It is written from Intel's public datasheet: the register BAR and
I/O window, the NVM (EERD) with its MAC address 52:54:00:12:34:60, the PHY
through MDIC with the link up at 1000 Mb/s, receive queue 0 with legacy or
extended descriptors and the address filters, transmit queue 0 with legacy
and context/data descriptors, IP/TCP/UDP checksum insertion and TCP
segmentation (IPv4 and IPv6), and MSI or INTx interrupts (no MSI-X).

The user back end's gateway (10.0.2.2) gives the guest 10.0.2.15/24 by DHCP
and answers ARP and ping; it offers no route beyond itself (no DNS, no
Internet). `-net-fwd [HOST:]PORT:GUESTPORT` forwards TCP connections made
to PORT on the host (127.0.0.1 unless HOST is given) to GUESTPORT of the
guest behind the first `-nic user`, so the guest's servers can be reached:
Remote Desktop, for one.

```
mvplat x86.json -bios OVMF.fd -nvme win.img -nic user -net-fwd 13389:3389 -vnc :0
# then a Remote Desktop client to 127.0.0.1:13389
```

OVMF finds a FAT disk on the SATA controller or on an NVMe controller,
runs its `startup.nsh` and powers off (`tests/vplat/x86/mkfat.py` makes the
image). It boots a UEFI application from a CD (El Torito) and from
`\EFI\BOOT\BOOTX64.EFI` on an NVMe disk (`tests/vplat/x86/mkefi.py`,
`mkiso.py`). Linux's ahci and nvme drivers (modules in Ubuntu's kernel:
`tests/vplat/get-linux-x86.sh DIR mods` fetches them, `MVPLAT_X86_MODULES`
names the directory) read and write both disks with MSIs.

The firmware sits in a flash part (`src/vp/x86flash.hpp`, CFI with the
Intel command set) that OVMF finds and keeps its UEFI variables in: they
last across resets in a run, and from one run to the next with OVMF's
split image (`-bios OVMF_CODE.fd -bios-vars VARS.fd`, the store written
back at the end). With `-bios` a reset (port 0xcf9, the 8042, port 0x92,
a triple fault) restarts the system as a real reboot: every device back
to its power-on state, memory and disk writes kept, the first processor at
the reset vector; `-no-reboot` ends the run instead (as without firmware).

SMBIOS 3.0 tables (`src/vp/x86smbios.hpp`, DMTF DSP0134) go to the
firmware through fw_cfg (`etc/smbios/smbios-tables`, `smbios-anchor`): the
system ("minisim", "mvplat x86-64 PC"), the chassis, a processor per CPU
(CPUID leaf 1 as its ID, "MvplatX86CPU"), the memory array with a device
and an address range for each RAM range, boot status. The UEFI shell's
`smbiosview` lists them and Linux's DMI reads them.

A Darwin kernel (`-kernel` with an x86-64 Mach-O, `src/mvplat_xnu.inc`)
starts as Apple's EFI loader leaves it: 32-bit protected mode, paging
off, EAX pointing at `boot_args` version 2 with the command line
(`-append`), an EFI memory map, EFI system and runtime tables (CRC32
checked, ACPI 2.0 configuration entry), a flattened device tree (`/chosen`
with a random seed, `/efi/platform` with the bus frequency) and the
display. CPUID 0x40000010 gives the TSC and bus frequencies. This is from
XNU's public headers (`pexpert/i386/boot.h`, `pexpert/device_tree.h`);
`tests/vplat/x86/mkmacho.py` checks it with a small Mach-O.

The XNU probe (`.github/workflows/xnu-probe.yml`, run by hand or by a push
to a `claude/mvplat-xnu-probe` branch) builds XNU 24.6 from Apple's open
source on GitHub's macOS runner (`tests/vplat/xnu/build-xnu.sh`) and boots
`kernel.development` on mvplat in the same job. Nothing of XNU is kept:
no artifacts, no caches, only the text log. Two headers Apple does not
publish have stand-ins written from their call sites (`tests/vplat/xnu/stub`),
and `tests/vplat/xnu/patch-xnu.py` lists the four places the probe changes
XNU (an Intel-only CPU check, a kernel loaded without a kernel collection,
and two that need the corecrypto kext). With those, the kernel runs Mach
and BSD startup and IOKit's matching, and stops at "Unable to find driver
for this platform": the platform expert is a kext (AppleACPIPlatform) that
is not open source. Going further means writing our own platform, interrupt
and storage kexts; macOS itself is not a goal.

Not yet on x86-64: AVX-512, USB, the commit log, the gdb server and
checkpoints.

## Limits / Not yet

- AArch64: see [Arm (AArch64)](#arm-aarch64) for what is not there yet.
- x86-64: see [x86-64](#x86-64) for what is not there yet.
- No Zbkc,
  no Svadu (hardware A/D update), and every hart of a platform
  has the program's width. F and D
  round to nearest-ties-to-max-magnitude (RMM) exactly only in conversions
  to integers; other RMM results round as ties-to-even (differs only for a
  value exactly half way). Bare-metal software, RTOSes (FreeRTOS, Zephyr),
  OpenSBI, Linux with an rv64gc user space and the architecture tests run.
- Of virtio, the block, network, console, entropy and GPU (2D) devices: no
  9p, input or sound devices yet, 3D GPU only through gfxstream (no virgl or Venus renderer), no console multiport, and no indirect descriptors, `EVENT_IDX`, checksum or segmentation
  offload, or multiqueue. Disk images are raw (no qcow2). The `user` network
  answers ARP and ping only; there is no NAT to the host or a TAP back end.
- No Smepmp (`mseccfg`). H: no VMIDs, no guest external interrupts (GEILEN 0), RV64 only.
- One instruction per cycle unless `-cpumodel xj-e2` (the Xianji-E2 cores,
  RISC-V) or `-cpumodel a53` / `a35` / `a7` (Arm); no timing model of other
  cores. `-cpumodel` does not go with `-mt`.
- No Spike or QEMU back end yet (Spike is BSD-licensed and could be linked;
  QEMU is GPL and could only run as a separate program).
- One `rtl` window per platform, AXI4-Lite only (no AXI4 bursts, no
  outstanding transactions); a DMA transfer is one bus word.
- No IP-XACT import, no GUI; platform files are JSON.
- Checkpoints exclude `mvp` libraries and RTL windows.
- The commit log follows spike's layout but has not been compared with spike
  line by line in CI.

## virtio-gpu 3D

With `"renderer": "gfxstream"` the `virtio-gpu` device is a 3D one: it
offers `VIRGL`, `RESOURCE_BLOB` and `CONTEXT_INIT` (VIRTIO 1.2, 5.7) and
passes contexts, 3D resources, command buffers, blobs and fences to
[gfxstream](https://github.com/google/gfxstream) (Apache-2.0), the host
renderer of Android's virtual devices. The guest's Vulkan and OpenGL ES run
on the host: on its GPU, or on Mesa's lavapipe (Vulkan on the CPU) when it
has none, instead of on software rasterizers inside the simulated CPUs.
Android's own guest drivers (`vulkan.ranchu`, and ANGLE on top of it for
GLES) talk to it as they do on Cuttlefish.

gfxstream is not part of minisim and is not linked: mvplat loads
`libgfxstream_backend.so` when a platform asks for it, from
`"renderer_lib"`, `$MVPLAT_GFXSTREAM`, or the library path. To build it and
the CPU Vulkan driver on Ubuntu 24.04:

```
sudo apt-get install meson ninja-build libvulkan-dev mesa-vulkan-drivers libdrm-dev libegl-dev libgles-dev python3-mako
git clone https://github.com/google/gfxstream && cd gfxstream
meson setup -Dgfxstream-build=host --buildtype=release build && ninja -C build
export MVPLAT_GFXSTREAM=$PWD/build/host/libgfxstream_backend.so
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json   # lavapipe, when the host has no GPU
```

| Key | Meaning |
|---|---|
| `renderer` | `"gfxstream"` for 3D, `"none"` (the default) for 2D |
| `renderer_lib` | the library's path (relative to the platform file) |
| `renderer_flags` | gfxstream's renderer flags; default 104 = Vulkan (32) + external blobs (64) + surfaceless (8) |
| `gles` | `true` adds host OpenGL ES (flags 16 + 1), for the guest's `libEGL_emulation` instead of ANGLE |
| `renderer_features` | gfxstream feature overrides, `Name:enabled,Name:disabled` |
| `shm_size` | the host-visible region (default 1 GiB) |

Host-visible memory, which the guest maps (`RESOURCE_MAP_BLOB`, for
Vulkan's coherent memory and gfxstream's command rings), is shared memory
region 1. On PCI it is BAR2, 64-bit prefetchable, the size of the region
rounded up to a power of two, which the kernel assigns in the PCIe host's
`mmio64` window; the device tree gives that window as a second `ranges`
entry. The window is plain host memory reserved for the run, and a mapped
blob is gfxstream's own memory mapped into it (`mmap` of the file
descriptor gfxstream exports), so the guest's CPUs, under `-mt` too, and
the renderer share it with no copies and no exits. A platform with a 3D
virtio-gpu must give the host an `mmio64` window at least `shm_size` long.

A fenced command (`VIRTIO_GPU_FLAG_FENCE`, and per context ring with
`INFO_RING_IDX`) is passed on at once but its reply waits until gfxstream
reaches the fence; the device gives such replies back between quanta.
`SET_SCANOUT` and `SET_SCANOUT_BLOB` show a 3D resource or a blob; the
picture for `screen` and `frames` is read back from the renderer when one
is written. 2D resources keep working beside the 3D ones (the kernel's
console and dumb buffers use them).

The renderer works on host threads at host speed, so a 3D run is not
repeatable instruction for instruction as a 2D one is, and it cannot be
checkpointed. `MVPLAT_GFX_DEBUG=1` prints gfxstream's errors and warnings.
tests/vplat/gpu3d.c tests the device with a stand-in renderer
(tests/vplat/fakegfx.c), so the tests need neither gfxstream nor Vulkan.
