# mvplat — virtual platform engine

`mvplat` runs the software of a system before its hardware exists. A
platform is a set of processors (RISC-V RV32 / RV64, Arm AArch64 or x86-64)
and a memory map of peripheral models, described in a JSON file; the software
is the same ELF, kernel or disk image the real board boots. The exit code is
the program's own, so a software test is a CI job like any other.

Free engine, Apache-2.0. Version 0.1.1 (`mvplat -version`).

## Build

```sh
cmake -B build
cmake --build build -j --target mvplat
```

## Quick start

```sh
mvplat prog.elf                                   # the built-in RV32 board
mvplat -platform soc.json prog.elf -harts 8       # eight harts, on every core
mvplat prog.elf -trace commits.log                # commit log in spike's format
emu --diff lib/minisim/libmvplat_ref.so -i p.bin  # as DiffTest's reference model (docs/VPLAT.md)
mvplat -bios fw_dynamic.bin -kernel Image -initrd root.cpio -append "console=ttyS0"   # Linux under OpenSBI
```

## What the free engine includes

- Instruction-set simulators: RISC-V RV32/RV64 GC with B, crypto bit-manipulation,
  Zfh, Zacas and more; AArch64; x86-64 with a PC platform (UEFI firmware,
  SATA / NVMe disks, display and keyboard, VNC).
- Translation to host code (JIT), with `-nojit` to interpret only.
- Several harts: turn-taking (`-serial`), parallel rounds (`-parallel`) or
  one thread per hart (`-mt`).
- Devices: UART, CLINT, PLIC, RAM, virtio block / network / console /
  entropy / GPU, PMP, Sv39/48/57 paging.
- JSON platform files, commit log (`-trace`), operating system boot options
  in the style of `-bios`, `-kernel`, `-initrd`, `-append`, `-dtb`.

## Main options

| Option | Meaning |
|---|---|
| `-platform FILE` | Platform in JSON (default: built-in `virt32` board) |
| `-harts N`, `-threads N`, `-quantum N` | Processors, host threads, cycles between synchronisations |
| `-serial`, `-parallel`, `-mt` | How several harts share the host |
| `-mhz F`, `-max-cycles N` | Clock and run limit (exit code 4 when reached) |
| `-input TEXT`, `-stdin` | Characters for the first UART |
| `-trace FILE`, `-nojit` | Commit log; interpreter only |
| `-bios`, `-kernel`, `-initrd`, `-append`, `-dtb` | Boot an operating system |
| `-sata`, `-cdrom`, `-nvme`, `-screen`, `-vnc` | x86-64 PC disks and display |
| `-mte` | AArch64 Memory Tagging Extension |

`mvplat -help` lists every option.

## Status and known gaps

- The gdb server, checkpoints, the profile, C / SystemC model libraries on
  the bus and RTL windows co-simulated with msim are a licensed extension
  loaded at run time; without it such a run stops with a message naming the
  missing part.
- One instruction per cycle: no pipeline or cache timing model. Full list in
  [docs/VPLAT.md](../../VPLAT.md#limits--not-yet).

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Software runs on the virtual platform in the AI closed loop, so firmware
  and RTL are checked together before tapeout.

## More

- Manual: [docs/VPLAT.md](../../VPLAT.md); Android notes: [docs/ANDROID.md](../../ANDROID.md); benchmarks: [bench/mvplat](../../../bench/mvplat/README.md)
- Source: `src/mvplat.cpp`, `src/mvplat_a64.inc`, `src/mvplat_x86.inc`, `src/vp/`
- Tests: `tests/mvplat.sh`, `tests/mvplat_isa.sh`
