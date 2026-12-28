# mlsp — SystemVerilog language server and VS Code extension

`mlsp` is a language server (LSP 3.17 over stdio) on the msim front end:
errors as you type, go to definition across files, ports, parameters and
packages, references, hover, outline, workspace symbols, completion, and
`mlint` findings on save, in any LSP editor. `editors/vscode/` is the VS Code
extension: it starts `mlsp` and runs `msim`, `mlint`, `mdebug` (waveforms) and
`mcov` (coverage in the gutter) on the design of the open file.

Free tool, Apache-2.0. Version 0.1.1 (`mlsp -version`).

## Build

```sh
CXX=g++ cmake -B build -DMINISIM_WITH_SLANG=ON
cmake --build build -j --target mlsp
```

The VS Code extension is in `editors/vscode/` (see [docs/LSP.md](../../LSP.md#vs-code) to package and install it).

## Quick start

```sh
mlsp                                  # serve an editor on stdin / stdout
mlsp -check tb/tb.sv                  # print what the editor would show
mlsp -check rtl/top.sv -- +incdir+rtl/inc +define+SIM
```

## Options and editor settings

| Option | Meaning |
|---|---|
| `-root DIR` | The workspace (default: the client's root, or the first file's directory) |
| `-f FILE` | Use exactly the files of this list instead of following the design |
| `-threads N` | Threads for indexing (default: all cores) |

Editor settings (`initializationOptions`, or under `"minisim"` in the
workspace configuration): `args` (front-end options), `fileList`, `binDir`
(where `mlint` is), `uvmHome`, `mlint.enable`, `mlint.args`.

## Status and known gaps

- No rename, code actions, formatting, semantic tokens, signature help,
  inlay hints or call hierarchy yet; no incremental re-elaboration.
- VHDL files are not analyzed yet.
- The extension is not yet on the VS Code Marketplace or Open VSX.
  Full list in [docs/LSP.md](../../LSP.md#limits--not-yet).

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- HeliosLM explanations and fix suggestions in the editor, from the same
  engines the AI closed loop uses.

## More

- Manual: [docs/LSP.md](../../LSP.md)
- Source: `src/mlsp.cpp`, `src/lsp/`, `editors/vscode/`
- Tests: `tests/mlsp_test.py`, `tests/mlsp/`
