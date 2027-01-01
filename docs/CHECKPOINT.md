# Checkpoints: $save, $restart, msim -restore, msim -fork-runs, failure snapshots

From the shell, msim saves and restores a simulation by replay. A simulation in msim is
deterministic, so running it again from time 0 with the same command line
reaches the same state. A checkpoint records where that state is, and a
restore runs up to that point again with all output muted. Within one
run, `-fork-runs` goes on from a `$save` in memory instead (below).

| How | What it does |
|---|---|
| `$save("file")`, `$incsave("file")` (IEEE 1800-2023 D.9) | writes a checkpoint: which `$save` of the run it is, the time, a digest of every signal's value, the directory and the command line |
| `$restart("file")` | from inside a run: starts msim again with the same command line, muted until that `$save`, then goes on |
| `msim -restore file [+plusargs]` (also `-r`, as in `simv -r`) | from the shell: goes to the checkpoint's directory, runs its command line muted up to the `$save`, then prints and goes on. Plusargs after the file are added to the command line |
| `msim -fork-runs FILE` | in one run: at the first `$save`, forks one run per line of FILE, each going on from that state in memory (below) |

When the run gets back to the checkpoint, msim compares the state with the
saved digest. It prints `restored the checkpoint at time T` if they match.
Otherwise it warns that the run is not repeatable and carries on. A run is
not repeatable when something it reads before the checkpoint changed: the
clock (`$system("date")`), the environment, files, a DPI model, or a plusarg
added at restore that the design reads before the checkpoint.

## Forked runs: the shared start once (`-fork-runs`)

Most tests of a regression share their start: reset, boot, link training.
`msim -fork-runs FILE` runs that start once and forks the simulation where
it ends, so each test goes on from the same state in memory, with no
replay. The end of the shared start is the first `$save` or `$incsave` the
run reaches (the checkpoint file is written as usual). There msim forks one
run per line of FILE:

```
# DIR [-seed N] [+plusarg ...]
smoke   +UVM_TESTNAME=smoke
dma_1   +UVM_TESTNAME=dma -seed 1
dma_2   +UVM_TESTNAME=dma -seed 2
```

- Each run works in DIR (made if missing). Its output goes to `DIR/msim.log`;
  files opened by a relative name after the fork (the waveform, `-result`,
  the `-cov` database, `$fopen`) are made in DIR. A waveform that was
  already open starts again in DIR with every value at the fork time.
- The run's plusargs come before the shared ones, so `$test$plusargs` and
  `$value$plusargs` find them first. Only what the design reads after the
  `$save` sees them: read the test name after the shared start.
- `-seed N` sets the `$urandom` stream as `msim -seed N` does and gives every
  live process and object a new generator mixed with N (18.14). The same
  seed gives the same run.
- At most `-fork-jobs N` runs go at once (default: the physical cores). The
  parent prints `msim: run DIR: passed|failed (exit status S)` per run and
  exits with the worst status.

A forked run prints what a whole run with the same plusargs prints, when
the shared start does not read them. Forking needs Linux (`fork()`); it
copies memory only as the runs change it.

## Failure snapshots: the cycles before a failure, with waves

A long run that fails after hours is hard to debug without a waveform, and
a waveform of the whole run is too slow to write. msim (and a `-compile`
simv) keeps snapshots of the run in memory instead, always, with no
option: every 10 seconds of wall time it forks a copy of itself between
time slots, which waits and costs only the pages the run changes after
it. The last two are kept. When the run ends with a non-zero status
(`$fatal`, or `msim_fail` from a C model), the newest copy wakes up, writes
`msim_fail_<time>.vcd` (every signal, from the snapshot) and
`msim_fail_<time>.log` (its output), and runs to the failure again; msim
then says

```
msim: failed at time 3005: replayed from time 2005 into msim_fail_3005.vcd and msim_fail_3005.log
```

A run that passes, or fails within its first 10 seconds, keeps nothing.
No snapshot is taken while the machine lacks the memory for another copy
of the run, or in `msim -i`. `MSIM_SNAPSHOT_SECONDS` changes the interval
(the tests use it).

A C or C++ model called through DPI-C (a reference model compared
instruction by instruction, as DiffTest does) uses `include/msim_snapshot.h`:

| Function | What it does |
|---|---|
| `void msim_snapshot_now(void)` | take a snapshot at the end of this time slot, whatever the interval (at a trap, an interrupt) |
| `int msim_in_replay(void)` | 1 in the replay of a failure: the model can write more detail then |
| `void msim_fail(const char* message)` | end the run as failed, like `$fatal`, with the message on stderr |

## Limits

- A restore from the shell (`-restore`, `$restart`) costs as much time as
  the run up to the checkpoint, because nothing is kept in memory between
  runs. Within one run, `-fork-runs` keeps the state in memory instead.
- Files a forked run inherits open from the shared start (a `$fopen` before
  the `$save`, a DPI model's sockets) are shared by all runs.
- The sources and the command line must still be what they were at
  `$save` time. msim checks the resulting state, not the files.
- Interactive mode (`msim -i`): `save FILE` writes a checkpoint that also
  records the commands given so far; `restore FILE` and `msim -restore FILE`
  replay them (docs/DEBUG.md).
