#include <execinfo.h>
#include <condition_variable>
#include <mutex>
#include <csignal>
#include <ucontext.h>
#include <unistd.h>
// msim.cpp - one-step compile, elaborate and simulate, in the style of
// `irun` / `xrun` and `vcs -R`:
//
//   msim tb.sv dut.sv -top tb +define+WIDTH=8 +incdir+inc -f files.f -vcd waves.vcd
//
// Front end options (source files, -f/-F command files, +define+, +incdir+,
// -I, -D, -y/-v libraries, --top, -G) go to slang's own driver, which
// already accepts the VCS spellings. msim adds:
//
//   -top <name>      same as --top (the VCS / irun spelling)
//   -vcd [<file>]    write a VCD waveform (default file dump.vcd)
//   +vcd             same as -vcd dump.vcd
//   +notimingcheck   turn off the specify block timing checks (31)
//   -sdf [min|typ|max:]<instance>:<file>
//                    annotate an SDF file to an instance before time 0, as
//                    $sdf_annotate(file, instance) would (32); repeatable
//   +mindelays / +typdelays / +maxdelays
//                    pick the min, typ or max of min:typ:max delays (11.11)
//                    and of SDF triples (default typ)
//   -libmap <file>   a library map file (33.3); same as --libmap. -L <lib>
//                    sets the library search order (33.8.1); a config is
//                    chosen with -top <config>
//   +neg_tchk        allow negative $setuphold / $recrem limits (31.9)
//   +pulse_r/<n> +pulse_e/<n>
//                    reject and error pulse limits as n% of each path delay (30.7.2)
//   +pulse_on_event / +pulse_on_detect, +showcancelled / +noshowcancelled
//                    pulse styles of every path output (30.7.4)
//   -fst [<file>]    write an FST waveform (default dump.fst); -vcd x.fst too
//   -vcd-arrays [N]  also write unpacked array elements (arrays of up to N, default 1024)
//   -vcd-class [N]   also write class objects through handle variables (h.addr), N levels
//   -saif [<file>]   write switching activity as SAIF (default dump.saif): the
//                    time each bit spent at 0, 1 and x and its toggle count,
//                    for power analysis with mpower (docs/POWER.md)
//   -restore <file> [+args]  go back to a $save checkpoint and go on (docs/CHECKPOINT.md)
//   -elab            stop after elaboration, before the run (xrun -elaborate / -c)
//   -strict-drivers  illegal variable drivers (6.5, 9.2.2) are errors, not warnings
//   -parse           stop after parsing: syntax errors only (vlog / vlogan, mstep.inc)
//   -vlog, -vcom, -vopt, -vsim, -vlib, -vmap, -vlogan, -vhdlan, -vcs
//                    the rest is that Siemens / Synopsys step (also when msim
//                    runs under that name): docs/compat/COMPAT.md
//   -xrun, -irun     take the rest of the command line as xrun / irun options
//                    (also when msim runs as xrun, irun or xmverilog): docs/compat/XRUN.md
//   -profile [<file>] time every process and region and write a report
//                    (default simprofile.txt): busiest processes, time per
//                    instance, file and kind. Runs the interpreter on one thread.
//   -saif_forward <file>  a forward SAIF file (IEEE 1801-2024 Annex J.4, J.5)
//                    for -saif: a library one adds state- and path-dependent
//                    activity of its cells, an RTL one keeps only its mapped
//                    points (repeatable)
//   -maxtime <n>     stop after simulation time n: time-precision ticks, or with a unit (3ms, 500ns) (default: run until no events or $finish)
//                    when the limit ends a run with events pending: a note on stderr
//   -maxtime-status  exit status 4 when -maxtime ended the run that way
//   -uvm-error-status exit status 3 when the run reports a UVM_ERROR or UVM_FATAL
//   -result <file>   write the run's verdict as JSON (status, exit status, compile error,
//                    $fatal, -maxtime, UVM counts); see README.md "Exit status and run verdict"
//   -sv              accepted and ignored (input is always SystemVerilog)
//   +<plusarg>       any other +arg is a runtime plusarg ($test$plusargs, $value$plusargs)
//   -seed <n>        seed for $urandom / $urandom_range
//   -fork-runs <file> at the first $save / $incsave, fork one run per line of
//                    <file> ("DIR [-seed N] [+plusarg ...]"); each goes on from
//                    there in DIR. The shared start runs once (docs/CHECKPOINT.md)
//   -fork-jobs <n>   at most n forked runs at a time (default: the physical cores)
//   -compile         compiled mode: generate C++ for the design (codegen.hpp),
//                    build it with a C++ compiler into <dir>/simv, and run it.
//                    A design codegen cannot translate runs on the interpreter.
//                    With -cov the generated code counts hits too. An
//                    unchanged design reuses the simv already in <dir>; seeds
//                    and plusargs are passed to it at run time.
//   -o <dir>         build directory for -compile (default msim.d)
//   -no-static-comb  run continuous assigns and always_comb as ordinary
//                    event-driven processes instead of one levelized schedule
//   -no-static-seq   run NBA-only always @(edge) blocks as ordinary processes
//   -no-partition    apply every NBA on the main thread (no partition tasks)
//   -no-2state       -compile without the 2-state fast path (codegen.hpp fast())
//   -2state-only     -compile as a 2-state simulator: private signals keep
//                    their value only (8 bytes), X and Z there read as 0,
//                    and the domain reads others' X and Z as value bits
//   -no-cycle        -compile without the cycle domain (codegen.hpp cycleDomain())
//   -noassert, -nosva  leave concurrent assertions, assumptions and covers
//                    out (xrun -noassert, vsim -nosva); immediate ones stay
//   -threads <n>     worker threads (default: one per physical P core, at most
//                    8; cpu.hpp). `-threads all` uses every logical CPU, SMT
//                    siblings included. Results are the same for any n.
//   -pin / -no-pin   pin worker thread k to a distinct physical core, SMT
//                    siblings last (default: pin, except under a hypervisor)
//   -cpuinfo         print the detected CPU topology and exit
//   -cc <compiler>   C++ compiler for -compile (default $CXX, else c++)
//   -cfiles <n>      -compile: build the design as up to n C++ files in parallel
//                    (default: one per core, 16 at most, for a large design)
//   -O<n>            optimization level for -compile (default -O2)
//   -keyfile [[<owner>:]<key_keyname>=]<private.pem>
//                    an RSA private key for protected envelopes (`pragma
//                    protect begin_protected: IEEE 1735-2023 version 3, or
//                    IEEE 1800-2023 clause 34). Repeatable. With a name the
//                    key only opens tool blocks / key_blocks of that
//                    key_keyname (and key_keyowner). Encrypt with msimprotect.
//   -keyring <file>  private keys, `<owner> <name> <private.pem>` per line
//   -license <feature>[=<string>]  a licensed feature for licensed rights
//
// Protected code is decrypted in memory only. Diagnostics located in it are
// reported without their text, its signals are left out of the VCD, and
// -compile falls back to the interpreter so no generated C++ holds it.
//   -upf <file>      power-aware simulation with this IEEE 1801 (UPF) power
//                    intent (upf.hpp, upf_rt.inc). Adds package UPF for the
//                    testbench (supply_on, supply_off, ...).
//   -upf_top <inst>  the instance the UPF file describes, as a path from
//                    the simulation top (u_dut, or tb/u_dut); default: the
//                    UPF's set_design_top, else the simulation top
//   -upf_verbose     print supply, power state and simstate changes
//   -upf_cov <file>  low-power coverage: power states, transitions, isolation, retention
//
// DPI-C (IEEE 1800-2023 clause 35, annex J):
//   <file>.c / .cc / .cpp / .cxx, .o, .a   C or C++ for DPI imports; msim builds
//                    them, with svdpi.h on the include path, into one library
//                    (in -o <dir> if given, else a temporary directory)
//   <file>.so        a DPI library to load
//   -sv_lib <name>   load <name>.so (annex J.3), relative to -sv_root
//   -sv_root <dir>   directory for relative -sv_lib names
//   -sv_liblist <f>  a bootstrap file of library names (J.4)
//   -dpi_header <f>  write the C prototypes of every import and export to f
//   -mvp             add the virtual prototype layer: mvp.sv (mvp_axil_slave,
//                    mvp_irq_slave, mvp_clock) and the runtime its models use.
//                    Give your model C files on the command line as well; the
//                    bundled examples are in <prefix>/share/minisim/mvp/models
//   -uvm             the Accellera UVM library (IEEE 1800.2) in $UVM_HOME:
//                    +incdir+$UVM_HOME/src, uvm_pkg.sv, and UVM's C code
//                    (regular expressions, command line, HDL backdoor over
//                    VPI) built from uvm/uvm_dpi_minisim.cc
//   -uvm_home <dir>  the same with the library in <dir>
//   -uvmnodpi        the same without the C code (+define+UVM_NO_DPI)
//   -CFLAGS <s>      extra flags for compiling the C files
//   -LDFLAGS <s>     extra flags for linking them (e.g. -lm)
//
// VPI (IEEE 1800-2023 clauses 36-38):
//   -vpi <lib>[:<boot>]      load a VPI library before elaboration and run
//                    its vlog_startup_routines, and <boot> if given
//   The C files and .so libraries above are VPI libraries too: a library
//   with vlog_startup_routines has them run. A design that uses VPI runs on
//   one thread in the interpreter.
//
// Exit status: 0 when the simulation ran, 1 on a compile or lowering error,
// 2 on a bad command line.
#include <array>
#include <atomic>
#include <functional>
#include <sstream>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <unordered_set>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <filesystem>
#include <map>
#include <set>

#include <fcntl.h>
#include <malloc.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#include "codegen.hpp"
#include "exprsimp.hpp"
#include "cov_select.hpp"
#include "lower.hpp"
#include "saif.hpp"
#include "saif_fwd.hpp"
#include "slang/diagnostics/DiagnosticClient.h"
#include "slang/diagnostics/TextDiagnosticClient.h"
#include "slang/diagnostics/LookupDiags.h"
#include "slang/diagnostics/ExpressionsDiags.h"
#include "slang/driver/Driver.h"
#include "slang/analysis/AnalysisManager.h"
#include "slang/diagnostics/AnalysisDiags.h"
#include "slang/text/SourceManager.h"
#include "protect_front.hpp"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxTree.h"
#include "slang/syntax/SyntaxVisitor.h"
#include "slang/syntax/SyntaxRewriter.h"

#define MINISIM_NO_MAIN
#include "minisim.cpp"
#include "upf_rt.inc"
#include "upf_design.hpp"
#include "upf_hdl.hpp"
#include "dpi.inc"
#include "vhdl_env.inc"
#include "vpi.inc"
#include "interactive.inc"
#include "vendor_tasks.hpp"
#include "objview.inc"
#include "statview.inc"
#if MINISIM_VENDOR_COMPAT
#include "compat/xrun.inc"   // vendor layer: built only with -DMINISIM_VENDOR_COMPAT=ON
#endif
#include "runresult.inc"
#if MINISIM_VENDOR_COMPAT
#include "compat/mstep.inc"
#include "compat/msim_flags.inc"
#endif
#include "vhdl/front.hpp"

static bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

// slang's driver owns these + prefixes; everything else beginning with + is a plusarg.
static bool slangPlus(std::string_view a) {
    return startsWith(a, "+define+") || startsWith(a, "+incdir+") || startsWith(a, "+libext+");
}

// Single-quote a path for /bin/sh.
static std::string shq(const std::string& s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
}

#ifndef MINISIM_SRC_DIR
#define MINISIM_SRC_DIR "src"
#endif

#include "version.hpp"

static void version() {
    std::cout << "msim " MINISIM_VERSION;
    if (*MINISIM_GIT) std::cout << " (" MINISIM_GIT ")";
    std::cout << "\nIEEE 1800-2023 SystemVerilog simulator, slang front end\n"
                 "https://github.com/tonythetiger168/minisim\n";
}

// Kernel sources that -compile builds against. $MINISIM_INCLUDE wins. An
// installed msim (bin/msim) finds them in ../share/minisim/include next to
// itself; a build-tree msim uses the source tree it was configured from.
// libfst sources for an FST waveform from simv: $MINISIM_FST_SRC, the
// installed share/minisim/include/fst, or the build tree's fetched copy.
static std::string kernelIncludeDir();
static std::string fstSourceDir() {
    std::error_code ec;
    for (std::string d : {std::getenv("MINISIM_FST_SRC") ? std::string(std::getenv("MINISIM_FST_SRC")) : std::string(),
                          kernelIncludeDir() + "/fst",
#ifdef MINISIM_FST_DIR
                          std::string(MINISIM_FST_DIR),
#endif
                          std::string()})
        if (!d.empty() && std::filesystem::exists(d + "/fstapi.c", ec)) return d;
    return "";
}

static std::string kernelIncludeDir() {
    if (const char* e = std::getenv("MINISIM_INCLUDE")) return e;
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        auto inst = exe.parent_path().parent_path() / "share" / "minisim" / "include";
        if (std::filesystem::exists(inst / "minisim.cpp", ec)) return inst.string();
    }
    return MINISIM_SRC_DIR;
}

// svdpi.h for compiling DPI C code. An installed msim finds it in
// ../include next to itself; a build-tree msim uses the source tree.
static std::string dpiIncludeDir() {
    if (const char* e = std::getenv("MINISIM_DPI_INCLUDE")) return e;
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        auto inst = exe.parent_path().parent_path() / "include";
        if (std::filesystem::exists(inst / "svdpi.h", ec)) return inst.string();
    }
    return std::string(MINISIM_SRC_DIR) + "/../include";
}
// The virtual prototype layer (mvp/): mvp.sv for the design and mvp.c for the
// model library, found next to an installed msim or in the source tree.
static std::string mvpDir() {
    if (const char* e = std::getenv("MINISIM_MVP")) return e;
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        auto inst = exe.parent_path().parent_path() / "share" / "minisim" / "mvp";
        if (std::filesystem::exists(inst / "mvp.c", ec)) return inst.string();
    }
    return std::string(MINISIM_SRC_DIR) + "/../mvp";
}

// minisim's build of UVM's C code (uvm/uvm_dpi_minisim.cc), next to an
// installed msim or in the source tree.
static std::string uvmDpiDir() {
    if (const char* e = std::getenv("MINISIM_UVM")) return e;
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        auto inst = exe.parent_path().parent_path() / "share" / "minisim" / "uvm";
        if (std::filesystem::exists(inst / "uvm_dpi_minisim.cc", ec)) return inst.string();
    }
    return std::string(MINISIM_SRC_DIR) + "/../uvm";
}

static bool hasExt(const std::string& a, std::initializer_list<const char*> exts) {
    for (const char* e : exts)
        if (a.size() > strlen(e) && a.compare(a.size() - strlen(e), strlen(e), e) == 0) return true;
    return false;
}
// Annex J: -sv_lib names a library without its extension.
static std::string svLibPath(const std::string& root, std::string name) {
    if (!hasExt(name, {".so"})) name += ".so";
    if (!root.empty() && !name.empty() && name[0] != '/') name = root + "/" + name;
    return name;
}
// Build C files into one shared library. Returns false on a build error.
static bool buildShared(const std::vector<std::string>& files, const std::string& out, const std::string& cflags,
                        const std::string& ldflags) {
    std::string inc = dpiIncludeDir();
    std::vector<std::string> objs;
    bool cxx = false;
    for (auto& f : files) {
        if (hasExt(f, {".o", ".a"})) { objs.push_back(shq(f)); continue; }
        bool isC = hasExt(f, {".c"});
        cxx |= !isC;
        const char* cc = isC ? (std::getenv("CC") ? std::getenv("CC") : "cc") : (std::getenv("CXX") ? std::getenv("CXX") : "c++");
        std::string obj = out + "." + std::to_string(objs.size()) + ".o";
        std::string cmd = shq(cc) + " -c -fPIC -O2 -I" + shq(inc) + " " + cflags + " " + shq(f) + " -o " + shq(obj);
        if (std::system(cmd.c_str()) != 0) { std::cerr << "msim: DPI: C build failed: " << cmd << "\n"; return false; }
        objs.push_back(shq(obj));
    }
    const char* ld = cxx ? (std::getenv("CXX") ? std::getenv("CXX") : "c++") : (std::getenv("CC") ? std::getenv("CC") : "cc");
    std::string cmd = shq(ld) + " -shared -o " + shq(out);
    for (auto& o : objs) cmd += " " + o;
    cmd += " " + ldflags;
    if (std::system(cmd.c_str()) != 0) { std::cerr << "msim: DPI: link failed: " << cmd << "\n"; return false; }
    return true;
}

// How each process runs: on the static combinational schedule (rank and
// level), as a clocked function (seq), or as an ordinary coroutine.
struct Plan {
    std::vector<int> rank, level;
    std::vector<std::vector<int>> ins;
    std::vector<size_t> body;                       // leading Assigns of a comb process
    std::vector<std::vector<int>> outs;             // comb process outputs
    std::vector<char> seq;
    std::vector<std::vector<std::pair<int, Edge>>> ev;
    bool cyclic = false;   // some comb processes feed each other: no single forward sweep
    std::vector<char> onCycle;   // comb process on a cycle of comb processes
};
// A wire or variable whose drivers are all strong continuous assigns to
// fixed, disjoint bit ranges that cover it (assign w = ..., or assign w[k]
// = ... in a generate loop, one field of a packed struct per assign)
// resolves to those values side by side. Its assigns then write their bits
// directly, without driver resolution: Ibex's ALU drives a 32-bit net bit
// by bit, and resolving 32 drivers on each of 32 writes was a tenth of its
// run time; the drive of its ~1700 single-driver nets was another quarter.
static void mergePartialDrivers(LowerResult& lowered) {
    if (!S.varPathDrv.empty() || !S.loadsOf.empty() || !lowered.netDelays.empty()) return;
    if (!lowered.trans.empty()) return;   // switches resolve their nets from the drivers (S.tranOf is set later)
    for (uint8_t b : S.pathIn) if (b) return;
    size_t ns = S.sigs.size();
    std::vector<std::vector<Instr*>> by(ns);
    std::vector<char> bad(ns, 0);
    for (auto& [s, k] : lowered.netKinds)
        if ((size_t)s < ns) bad[(size_t)s] = 1;   // wand, trireg, ...: not set on S yet
    // A one-bit port whose outside net is not always strong (a tri0's pull,
    // a weak driver, a switch) passes that strength on through a driver of
    // its own (portStr, linked after this): that driver must stay. Marked as
    // main() does when it links them, through chains of such ports.
    if (!lowered.portStr.empty()) {
        std::vector<char> weak(ns, 0);
        for (auto& [s, k] : lowered.netKinds) if (k != NR_WIRE && (size_t)s < ns) weak[(size_t)s] = 1;
        for (auto& m : lowered.mos) if ((size_t)m.out < ns) weak[(size_t)m.out] = 1;
        for (auto& t : lowered.trans) { if ((size_t)t.a < ns) weak[(size_t)t.a] = 1; if ((size_t)t.b < ns) weak[(size_t)t.b] = 1; }
        for (auto& lp : lowered.procs)
            for (auto& i : lp.prog.code)
                if (i.drv >= 0 && i.sig >= 0 && (size_t)i.sig < ns && (i.s0 != STR_STRONG || i.s1 != STR_STRONG)) weak[(size_t)i.sig] = 1;
        for (bool more = true; more;) {
            more = false;
            for (auto& m : lowered.portStr)
                if ((size_t)m.src < ns && (size_t)m.out < ns && weak[(size_t)m.src] && !weak[(size_t)m.out]) { weak[(size_t)m.out] = 1; more = true; }
        }
        for (auto& m : lowered.portStr) if ((size_t)m.out < ns && weak[(size_t)m.src]) bad[(size_t)m.out] = 1;
    }
    for (auto& lp : lowered.procs)
        for (auto& i : lp.prog.code)
            if (i.k == IK::Force) return;   // release goes back to the drivers (10.6.2)
    for (auto& sp : lowered.subs)   // also a force in a task or function
        if (sp)
            for (auto& i : sp->code)
                if (i.k == IK::Force) return;
    for (auto& lp : lowered.procs) {
        auto& code = lp.prog.code;
        // Only a continuous assign: Assign, wait, jump back; or one that
        // calls a function first (its arguments and result are assigns
        // and a call before the driver), as SHA-3's box reshaping is.
        // MSIM_NOMERGECALLDRV keeps those as drivers.
        bool contAssign = code.size() == 3 && code[0].k == IK::Assign && code[1].k == IK::WaitEdge;
        // assign w[3:0] = 4'd5: a constant, assigned once (OpenC910 ties
        // off fields of its 271-bit dispatch buses this way).
        // Only into part of a net: a whole signal assigned a constant
        // keeps its driver (a constant array element is read in place).
        const bool constPart = code.size() == 1 && code[0].k == IK::Assign && code[0].hi >= 0;
        if (constPart) contAssign = true;
        static const bool callDrv = !std::getenv("MSIM_NOMERGECALLDRV");
        if (!contAssign && callDrv && code.size() > 3 && code[code.size() - 2].k == IK::WaitEdge &&
            code.back().k == IK::Jmp && code.back().target == 0) {
            contAssign = true;
            for (size_t k = 0; k + 2 < code.size(); k++)
                if (code[k].k != IK::Assign && code[k].k != IK::Call) contAssign = false;
        }
        for (auto& i : code) {
            if (i.k != IK::Assign || i.drv < 0 || i.sig < 0 || (size_t)i.sig >= ns) continue;
            bool ok = contAssign && i.dyn < 0 && i.gate < 0 && !i.arr && i.aidx.empty() && !i.bidx && !i.de && !i.delay && i.dly.empty() &&
                      i.s0 == STR_STRONG && i.s1 == STR_STRONG;
            if (ok) by[i.sig].push_back(&i); else bad[i.sig] = 1;
        }
    }
    for (size_t s = 0; s < ns; s++) {
        auto& g = S.sigs[s];
        if (bad[s] || by[s].empty() || g.kind != NR_WIRE) continue;
        if (s < S.tranOf.size() && !S.tranOf[s].empty()) continue;
        // One driver may write its range from more than one instruction
        // (OpenC910's PLIC read chains: five each): one entry per driver.
        std::map<int, std::pair<int, int>> rng;
        bool same = true;
        for (Instr* i : by[s]) {
            auto [it, fresh] = rng.emplace(i->drv, std::make_pair(i->hi, i->lo));
            if (!fresh && it->second != std::make_pair(i->hi, i->lo)) same = false;
        }
        if (!same || rng.size() != g.drv.size()) continue;
        std::vector<char> used(g.w, 0);
        bool disjoint = true;
        for (auto& [d, hl] : rng)
            for (int b = hl.first < 0 ? 0 : hl.second, h = hl.first < 0 ? g.w - 1 : hl.first; b <= h && disjoint; b++) {
                if (b < 0 || b >= g.w || used[b]) disjoint = false;
                else used[b] = 1;
            }
        // Every bit has its one driver, so no bit resolves to Z (or keeps
        // a variable's initial value) for want of one.
        for (char u : used) disjoint &= u != 0;
        if (!disjoint) continue;
        for (Instr* i : by[s]) i->drv = -1;
        g.drv.clear();
    }
}

// msim -compile: a signal whose only writer is a comb process `s = <constant>`
// (a tied-off port, a parameter-driven select: test_en_i = 0, Ibex's
// cheriot_enable_i) is a constant. Its reads in the comb and clocked
// processes become that constant, and an operator whose operands are all
// constants is folded, so the C++ compiler drops the logic that hangs on
// it, as Verilator does. Its process still writes it (a waveform, other
// readers). Only 64-bit 2-state values; never a signal anything else names
// as a target (an NBA, force, array element, ref argument, task output).
static size_t propagateConstants(LowerResult& lowered, const Plan& pl) {
    const size_t ns = S.sigs.size();
    std::vector<int> writes(ns, 0);
    std::vector<char> noConst(ns, 0);
    std::unordered_set<const Prog*> seen;
    auto range = [&](const ArrShape* a) {
        if (!a) return;
        for (int64_t k = 0; k < a->count; k++)
            if (a->base + k >= 0 && (size_t)(a->base + k) < ns) noConst[(size_t)(a->base + k)] = 1;
    };
    std::function<void(const E&)> ex = [&](const E& e) {
        if (!e) return;
        range(e->arr.get());
        if ((e->op == Op::AddrOf || e->op == Op::Addr || e->op == Op::ArrAddr) && e->sig >= 0 && (size_t)e->sig < ns) noConst[e->sig] = 1;
        if (e->op != Op::Ref && e->op != Op::Const && e->sig >= 0 && (size_t)e->sig < ns) noConst[e->sig] = 1;   // a container, a handle
        ex(e->at);
        for (auto& k : e->kids) ex(k);
    };
    std::function<void(const Prog*)> walk = [&](const Prog* p) {
        if (!p || !seen.insert(p).second) return;
        for (auto& in : p->code) {
            if (in.k != IK::WaitEdge && in.sig >= 0 && (size_t)in.sig < ns) writes[in.sig]++;
            range(in.arr.get());
            ex(in.e); ex(in.bidx); ex(in.de); ex(in.fd); ex(in.self);
            for (auto& a : in.args) ex(a);
            for (auto& a : in.aidx) ex(a);
            walk(in.callee);
            for (auto* b : in.branches) walk(b);
        }
    };
    for (auto& lp : lowered.procs) walk(&lp.prog);
    for (auto& f : lowered.finals) walk(&f.prog);
    // Candidates: the one Assign of a ranked comb process, whole, the only write.
    std::vector<const Instr*> unit(ns, nullptr);
    // Or a process that only assigns, once, at time 0 (an assign of a
    // constant: nothing to wait on; a declaration's initializer).
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        const auto& c = lowered.procs[i].prog.code;
        const bool comb = pl.rank[i] >= 0 && c.size() >= 2 && c[0].k == IK::Assign && c[1].k == IK::WaitEdge;
        bool once = pl.rank[i] < 0 && !pl.seq[i] && !c.empty() && !lowered.procs[i].reactive && lowered.procs[i].program < 0;
        for (auto& in : c) once &= in.k == IK::Assign;
        if (!comb && !once) continue;
        for (const Instr& a : c) {
            if (a.sig < 0 || (size_t)a.sig >= ns || a.hi >= 0 || a.arr || a.bidx || !a.aidx.empty() || a.tmp || writes[a.sig] != 1 || noConst[a.sig]) continue;
            const Sig& g = S.sigs[a.sig];
            if (g.w < 1 || g.w > 64 || g.val.real || g.val.str || g.fl) continue;
            if (a.drv >= 0 ? g.drv.size() != 1 || a.s0 == STR_HIZ || a.s1 == STR_HIZ : !g.drv.empty()) continue;
            unit[a.sig] = &a;
            if (comb) break;
        }
    }
    std::vector<char> known(ns, 0);
    std::vector<uint64_t> kv(ns, 0);
    // The elements of a parameter array read at a run-time index (lower.hpp
    // paramArray: "P$rom[k]", set once at time 0). After loops are unrolled
    // and functions inlined, most such reads have constant indices
    // (Keccak's PiRotate[x][y] in a function's loop): those read the
    // element's value. MSIM_NOROMFOLD: off.
    std::vector<char> rom(ns, 0);
    std::vector<uint64_t> romV(ns, 0);
    size_t nRom = 0;
    static const bool romFold = !std::getenv("MSIM_NOROMFOLD");
    for (size_t i = 0; romFold && i < lowered.procs.size(); i++) {
        if (lowered.procs[i].kind != "init" || pl.rank[i] >= 0 || pl.seq[i]) continue;
        for (const Instr& a : lowered.procs[i].prog.code) {
            if (a.k != IK::Assign || a.sig < 0 || (size_t)a.sig >= ns || a.hi >= 0 || a.arr || a.bidx || !a.aidx.empty() || writes[a.sig] != 1) continue;
            const Sig& g = S.sigs[a.sig];
            if (g.name.find("$rom[") == std::string::npos || g.w < 1 || g.w > 64 || g.val.real || g.val.str || g.fl || !g.drv.empty()) continue;
            if (!a.e || a.e->op != Op::Const || a.e->k.x || a.e->k.z || a.e->k.real || a.e->k.str || !a.e->k.hi.empty()) continue;
            Val v = a.e->k;
            uint64_t m = g.w >= 64 ? ~0ULL : (1ULL << g.w) - 1;
            if (v.w < g.w && v.sgn && v.w < 64 && ((v.v >> (v.w - 1)) & 1)) v.v |= ~0ULL << v.w;
            romV[a.sig] = v.v & m;
            rom[a.sig] = 1;
            nRom++;
        }
    }
    // The width of an expression, where it is plain (a signal, a select).
    auto widthOf = [&](const E& e) -> int {
        if (!e) return -1;
        if (e->op == Op::Ref && !e->at && e->sig >= 0 && (size_t)e->sig < ns) return S.sigs[e->sig].w;
        if (e->op == Op::DynSlice) return e->hi;
        if (e->op == Op::Slice) return e->hi - e->lo + 1;
        if (e->op == Op::Const) return e->k.w;
        return -1;
    };
    auto pure = [](Op o) {
        switch (o) {
            case Op::Not: case Op::And: case Op::Or: case Op::Xor: case Op::Add: case Op::Sub: case Op::Mul:
            case Op::Eq: case Op::Ne: case Op::CaseEq: case Op::CaseZEq: case Op::CaseXEq: case Op::WildEq:
            case Op::Lt: case Op::Le: case Op::Gt: case Op::Ge: case Op::Shl: case Op::Shr: case Op::Asr: case Op::Resize:
            case Op::LogNot: case Op::LogAnd: case Op::LogOr: case Op::RedAnd: case Op::RedOr: case Op::RedXor:
            case Op::Slice: case Op::Index: case Op::Concat: case Op::Mux:
                return true;
            default: return false;
        }
    };
    // The expression with the known signals as constants, folded; the same
    // pointer when nothing changed (expressions may be shared).
    std::function<E(const E&)> fold = [&](const E& e) -> E {
        if (!e) return e;
        if (e->op == Op::Ref) {
            if (e->at || e->sig < 0 || (size_t)e->sig >= ns || !known[e->sig]) return e;
            Val k = make(kv[e->sig], 0, S.sigs[e->sig].w);
            k.sgn = e->sgn;
            return konst(k);
        }
        if (e->op == Op::Const || e->at) return e;
        if (e->op == Op::ArrRead && nRom && e->arr) {   // P$rom[i][j] at constant indices
            std::vector<int64_t> idx;
            std::vector<E> ks;
            bool allK = true;
            for (auto& k : e->kids) {
                E f = fold(k);
                if (!f || f->op != Op::Const || f->k.x || f->k.z || f->k.real || f->k.str || !f->k.hi.empty()) { allK = false; break; }
                idx.push_back(v_to_i64(f->k));
            }
            if (allK) {
                int64_t off = e->arr->offset(idx);
                int64_t sg = off < 0 ? -1 : e->arr->base + off;
                if (sg >= 0 && (size_t)sg < ns && rom[(size_t)sg]) {
                    Val k = make(romV[(size_t)sg], 0, e->arr->elemW);
                    k.sgn = e->arr->sgn;
                    return konst(k);
                }
            }
        }
        if (e->op == Op::DynSlice && e->kids.size() == 2 && romFold) {   // a[i +: w] at a constant i: a[i+w-1:i]
            E a = fold(e->kids[0]), i = fold(e->kids[1]);
            int W = widthOf(a);
            if (i && i->op == Op::Const && !i->k.x && !i->k.z && !i->k.real && !i->k.str && i->k.hi.empty() && W > 0) {
                int64_t st = v_to_i64(i->k);
                if (e->lo) st = st - e->hi + 1;
                if (st >= 0 && st + e->hi <= W) {
                    auto n = std::make_shared<Expr>(*e);
                    n->op = Op::Slice;
                    n->kids = {a};
                    n->lo = (int)st;
                    n->hi = (int)st + e->hi - 1;
                    return n;
                }
            }
        }
        std::vector<E> kids;
        bool changed = false, allConst = !e->kids.empty();
        kids.reserve(e->kids.size());
        for (auto& k : e->kids) {
            E f = fold(k);
            changed |= f != k;
            allConst &= f && f->op == Op::Const && f->k.hi.empty() && !f->k.real && !f->k.str;
            kids.push_back(std::move(f));
        }
        if (!pure(e->op)) {
            if (!changed) return e;
            auto n = std::make_shared<Expr>(*e);
            n->kids = std::move(kids);
            return n;
        }
        if (e->op == Op::Mux && kids.size() == 3 && kids[0] && kids[0]->op == Op::Const) {
            int t = truth(kids[0]->k);
            if (t == 1) return kids[1];
            if (t == 0) return kids[2];
        }
        if (allConst) {
            auto n = std::make_shared<Expr>(*e);
            n->kids = kids;
            Val v = eval(n, [](int) -> Val { return Val{}; });
            if (!v.real && !v.str && v.hi.empty() && v.w >= 1 && v.w <= 64) return konst(v);
        }
        if (!changed) return e;
        auto n = std::make_shared<Expr>(*e);
        n->kids = std::move(kids);
        return n;
    };
    size_t nk = 0;
    for (bool again = true; again;) {
        again = false;
        for (size_t s = 0; s < ns; s++) {
            if (!unit[s] || known[s]) continue;
            E f = fold(unit[s]->e);
            if (!f || f->op != Op::Const || f->k.x || f->k.z || f->k.real || f->k.str || !f->k.hi.empty()) continue;
            Val v = f->k;
            uint64_t m = S.sigs[s].w >= 64 ? ~0ULL : (1ULL << S.sigs[s].w) - 1;
            if (v.w < S.sigs[s].w && v.sgn && v.w < 64 && ((v.v >> (v.w - 1)) & 1)) v.v |= ~0ULL << v.w;   // sign-extended to the target
            kv[s] = v.v & m;
            known[s] = 1;
            nk++;
            again = true;
        }
    }
    if (!nk && !nRom) return 0;
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        if (pl.rank[i] < 0 && !pl.seq[i]) continue;
        for (auto& in : lowered.procs[i].prog.code) {
            in.e = fold(in.e);
            in.bidx = fold(in.bidx);
            for (auto& a : in.aidx) a = fold(a);
        }
    }
    return nk;
}

// Algebraic simplification of the compiled processes' expressions
// (exprsimp.hpp): rules exact under 4-state semantics only. The
// interpreter keeps the expressions as lowered, so it stays the reference
// the compiled model is checked against. MSIM_NOSIMP=1 turns it off.
static exprsimp::Stats simplifyExprs(LowerResult& lowered, const Plan& pl) {
    exprsimp::Simplifier sp([](int s) -> int {
        if (s < 0 || (size_t)s >= S.sigs.size()) return -1;
        const Sig& g = S.sigs[s];
        return g.val.real || g.val.str ? -1 : g.w;
    });
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        if (pl.rank[i] < 0 && !pl.seq[i]) continue;
        for (auto& in : lowered.procs[i].prog.code) {
            in.e = sp.run(in.e);
            in.bidx = sp.run(in.bidx);
            for (auto& a : in.aidx) a = sp.run(a);
        }
    }
    return sp.stats;
}

// A select written at a run-time index whose index folded to a constant
// (v[IRQ_EBREAK] = 1 with a parameter): an ordinary constant part select, so
// the compiled model can keep v in its own storage. Only in range, never
// for an array element or a descending (-:) select. MSIM_NOCONSTSEL: off.
static size_t constSelects(LowerResult& lowered, const Plan& pl) {
    size_t n = 0;
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        if (pl.rank[i] < 0 && !pl.seq[i]) continue;
        for (auto& in : lowered.procs[i].prog.code) {
            if ((in.k != IK::Assign && in.k != IK::Nba) || !in.bidx || in.bidx->op != Op::Const || in.arr || !in.aidx.empty() || in.pdown ||
                in.sig < 0 || (size_t)in.sig >= S.sigs.size())
                continue;
            const Val& k = in.bidx->k;
            if (k.x || k.z || !k.hi.empty() || k.real || k.str) continue;
            int64_t b = (int64_t)v_to_i64(k) - in.lo;
            int w = in.pw ? in.pw : 1, W = S.sigs[in.sig].w;
            if (b < 0 || b + w > W) continue;
            in.bidx = nullptr;
            in.lo = (int)b;
            in.hi = (int)b + w - 1;
            in.pw = 0;
            n++;
        }
    }
    return n;
}

// An NBA to every bit of a register through a part select (x[2:0] <= v
// for a 3-bit x, the C910 style): the same as a write of the whole
// register, and written as one so the compiled model can store it at the
// NBA (directNba) instead of through a commit list. MSIM_NOFULLPART: off.
static size_t fullParts(LowerResult& lowered, const Plan& pl) {
    size_t n = 0;
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        if (!pl.seq[i]) continue;
        for (auto& in : lowered.procs[i].prog.code) {
            if (in.k != IK::Nba || in.hi < 0 || in.lo != 0 || in.bidx || in.arr || !in.aidx.empty() || in.pdown || in.drv >= 0 ||
                in.dyn >= 0 || in.sig < 0 || (size_t)in.sig >= S.sigs.size())
                continue;
            if (in.hi + 1 != S.sigs[in.sig].w) continue;
            in.hi = in.lo = -1;
            n++;
        }
    }
    return n;
}

// A run of one-bit copies x[b] = y[j], x[b+1] = y[j+1], ... (a function
// that reshapes a vector bit by bit, unrolled and inlined: SHA-3's
// bitarray_to_box, 1600 of them) becomes one copy of up to 64 bits,
// x[b+n-1:b] = y[j+n-1:j]. The other instructions of the run become jumps
// to the next one, so no jump target moves; a run never spans an
// instruction something jumps to. MSIM_NOBITRUNS: off.
static size_t mergeBitRuns(LowerResult& lowered, const Plan& pl) {
    size_t merged = 0;
    auto one = [](const Instr& i) {
        return i.k == IK::Assign && i.sig >= 0 && i.hi >= 0 && i.hi == i.lo && !i.bidx && !i.arr && i.aidx.empty() && !i.de && !i.delay &&
               i.dly.empty() && i.dlyE.empty() && i.drv < 0 && i.gate < 0 && i.dyn < 0 && i.init.empty() && !i.tmp && !i.xq && i.e &&
               i.e->op == Op::Slice && i.e->hi == i.e->lo && !i.e->at && i.e->kids.size() == 1 && i.e->kids[0] && i.e->kids[0]->op == Op::Ref &&
               !i.e->kids[0]->at && i.e->kids[0]->sig >= 0 && i.e->kids[0]->sig != i.sig;
    };
    for (size_t p = 0; p < lowered.procs.size(); p++) {
        if (pl.rank[p] < 0 && !pl.seq[p]) continue;
        auto& code = lowered.procs[p].prog.code;
        std::vector<char> tgt(code.size() + 1, 0);
        for (auto& i : code)
            if (i.k == IK::Jmp || i.k == IK::JmpIfNot) {
                if (i.target < tgt.size()) tgt[i.target] = 1;
                if (i.xt != Instr::NOX && i.xt < tgt.size()) tgt[i.xt] = 1;
            }
        for (size_t a = 0; a < code.size();) {
            if (!one(code[a])) { a++; continue; }
            const int x = code[a].sig, y = code[a].e->kids[0]->sig;
            size_t b = a + 1;
            while (b < code.size() && b - a < 64 && !tgt[b] && one(code[b]) && code[b].sig == x && code[b].e->kids[0]->sig == y &&
                   code[b].lo == code[a].lo + (int)(b - a) && code[b].e->lo == code[a].e->lo + (int)(b - a) &&
                   code[b].e->kids[0]->sgn == code[a].e->kids[0]->sgn)
                b++;
            if (b - a >= 2) {
                const int n = (int)(b - a);
                auto e = std::make_shared<Expr>(*code[a].e);
                e->hi = e->lo + n - 1;
                code[a].e = e;
                code[a].hi = code[a].lo + n - 1;
                for (size_t k = a + 1; k < b; k++) {
                    uint32_t ln = code[k].line;
                    code[k] = Instr{};
                    code[k].k = IK::Jmp;
                    code[k].target = k + 1;
                    code[k].line = ln;
                }
                merged += (size_t)n - 1;
            }
            a = b;
        }
    }
    return merged;
}

// -x-assign 0 / -x-initial 0 (Verilator's options of the same names): the
// design runs as a 2-state model would. Every X bit of a literal becomes 0
// (picorv32 writes 'bx as a don't-care into a dozen registers every cycle,
// which kept a 4-state simulator on its 4-state path for the whole run).
// The patterns of ===, !==, case, casez, casex and ==? keep their X bits:
// there an X is a value to match or a wildcard, not an assignment.
static void xAssignZero(LowerResult& lowered) {
    std::unordered_set<Expr*> seen;
    auto zero = [](const E& e) -> E {
        Val k = e->k;
        if (k.real || k.str) return e;
        bool any = (k.x & ~k.z) != 0;
        for (auto& h : k.hi) any |= (h.x & ~h.z) != 0;
        if (!any) return e;
        auto clr = [](uint64_t& v, uint64_t& x, uint64_t z) { uint64_t m = x & ~z; v &= ~m; x &= ~m; };
        clr(k.v, k.x, k.z);
        for (auto& h : k.hi) clr(h.v, h.x, h.z);
        return konst(k);
    };
    std::function<void(E&)> walk = [&](E& e) {
        if (!e) return;
        if (e->op == Op::Const) { e = zero(e); return; }
        if (!seen.insert(e.get()).second) return;
        const bool pat = e->op == Op::CaseEq || e->op == Op::CaseZEq || e->op == Op::CaseXEq || e->op == Op::WildEq ||
                         (e->op == Op::LogNot && !e->kids.empty() && e->kids[0] && e->kids[0]->op == Op::CaseEq);
        for (auto& k : e->kids)
            if (!(pat && k && k->op == Op::Const)) walk(k);
        if (e->at) walk(e->at);
    };
    auto prog = [&](Prog& p) {
        for (auto& i : p.code) {
            walk(i.e);
            walk(i.fd);
            walk(i.bidx);
            walk(i.de);
            for (auto& a : i.args) walk(a);
            for (auto& a : i.aidx) walk(a);
            for (auto& a : i.init) walk(a.second);
        }
    };
    for (auto& lp : lowered.procs) prog(lp.prog);
    for (auto& lp : lowered.finals) prog(lp.prog);
    for (auto& sp : lowered.subs)
        if (sp) prog(*sp);
}

// -x-initial 0: every variable starts at 0 instead of X (6.8); nets keep
// their Z until a driver runs. Declaration initializers still run at time 0.
// A net that nothing drives (an input port left unconnected: OpenPiton's
// system leaves chip.oram_on open), or the bits of one that no driver
// reaches (sparc's lsu_stb_empty[3:2] with two threads), reads 0, as in
// Verilator, instead of a Z that keeps the whole design 4-state.
// The nets xInitialZero set to 0: -compile starts them so too (netXInit).
static std::set<int>& openZero() { static std::set<int> s; return s; }
static void xInitialZero(const LowerResult& lowered) {
    // Per signal: the bits some instruction writes (all of them unless a
    // constant part select [hi:lo] says otherwise).
    std::vector<uint64_t> covered(S.sigs.size(), 0);         // limb 0
    std::unordered_map<size_t, std::vector<uint64_t>> coveredHi;   // the other limbs of a wide one
    auto mark = [&](long x, int lo = 0, int hi = -1) {   // bits [hi:lo]; hi < 0: all
        if (x < 0 || (size_t)x >= covered.size()) return;
        const int w = S.sigs[(size_t)x].w;
        if (hi < 0 || hi >= w) hi = w - 1;
        if (lo < 0) lo = 0;
        for (int b = lo; b <= hi;) {
            const int limb = b / 64, e = std::min(hi, limb * 64 + 63);
            const int n = e - b + 1;
            const uint64_t m = (n >= 64 ? ~0ULL : ((1ULL << n) - 1)) << (b % 64);
            if (limb == 0) covered[(size_t)x] |= m;
            else {
                auto& v = coveredHi[(size_t)x];
                if (v.size() < (size_t)limb) v.resize((size_t)limb, 0);
                v[(size_t)limb - 1] |= m;
            }
            b = e + 1;
        }
    };
    std::unordered_set<const Prog*> seen;
    std::function<void(const Prog*)> prog = [&](const Prog* p) {
        if (!p || !seen.insert(p).second) return;
        for (const Instr& i : p->code) {
            switch (i.k) {
            case IK::WaitEdge: case IK::Jmp: case IK::JmpIfNot: case IK::WaitDelay: case IK::Finish:
            case IK::Display: case IK::Strobe: case IK::Monitor: break;
            case IK::Assign: case IK::Nba: case IK::Force:
                if (i.hi >= 0 && i.lo >= 0 && i.lo <= i.hi && !i.bidx && !i.arr && i.aidx.empty()) mark(i.sig, i.lo, i.hi);
                else mark(i.sig);
                for (auto& a : i.args) if (a && a->op == Op::Ref) mark(a->sig);
                break;
            default:
                mark(i.sig);
                for (auto& a : i.args) if (a && a->op == Op::Ref) mark(a->sig);   // output arguments, switch terminals
            }
            if (i.arr) for (int k = 0; k < i.arr->count; k++) mark((long)(i.arr->base + k));
            prog(i.callee);
            for (const Prog* b : i.branches) prog(b);
        }
    };
    for (auto& lp : lowered.procs) prog(&lp.prog);
    for (auto& lp : lowered.finals) prog(&lp.prog);
    for (auto& sp : lowered.subs) prog(sp.get());
    const bool open0 = !vpi::st().active && !std::getenv("MSIM_NOOPEN0");
    for (size_t k = 0; k < S.sigs.size(); k++) {
        auto& g = S.sigs[k];
        if (g.net && open0 && g.drv.empty() && !g.val.real && !g.val.str) {
            const uint64_t all = g.w >= 64 ? ~0ULL : (1ULL << g.w) - 1;
            auto hiIt = coveredHi.find(k);
            if (!covered[k] && hiIt == coveredHi.end()) {   // nothing drives it
                g.val.v = g.val.x = g.val.z = 0;
                for (auto& h : g.val.hi) h.v = h.x = h.z = 0;
                openZero().insert((int)k);
            } else {   // only some bits: the rest read 0
                bool any = false;
                const uint64_t m = ~covered[k] & all;
                if (m) { g.val.v &= ~m; g.val.x &= ~m; g.val.z &= ~m; any = true; }
                for (size_t l = 0; l < g.val.hi.size(); l++) {
                    const int top = g.w - 64 * (int)(l + 1);
                    const uint64_t al = top >= 64 ? ~0ULL : (1ULL << top) - 1;
                    const uint64_t c = hiIt != coveredHi.end() && l < hiIt->second.size() ? hiIt->second[l] : 0;
                    const uint64_t ml = ~c & al;
                    if (ml) { auto& h = g.val.hi[l]; h.v &= ~ml; h.x &= ~ml; h.z &= ~ml; any = true; }
                }
                if (any) openZero().insert((int)k);
            }
            continue;
        }
        if (g.net && open0 && !g.drv.empty() && !g.val.real && !g.val.str && g.kind == NR_WIRE) {
            // A resolved net: a pull-down on the bits no driver reaches (as
            // `unconnected_drive pull0 would put on an open port, 22.9).
            const uint64_t all = g.w >= 64 ? ~0ULL : (1ULL << g.w) - 1;
            uint64_t m = ~covered[k] & all;
            Drv d;
            d.v = Val{0, all & ~m, g.w, all & ~m, false};   // z (an x that is z) except where it pulls 0
            auto hiIt = coveredHi.find(k);
            d.v.hi = g.val.hi;
            for (size_t l = 0; l < d.v.hi.size(); l++) {
                const int top = g.w - 64 * (int)(l + 1);
                const uint64_t al = top >= 64 ? ~0ULL : (1ULL << top) - 1;
                const uint64_t c = hiIt != coveredHi.end() && l < hiIt->second.size() ? hiIt->second[l] : 0;
                const uint64_t ml = ~c & al;
                m |= ml;
                auto& h = d.v.hi[l];
                h.v = 0; h.x = h.z = al & ~ml;
            }
            if (m) {
                d.s0 = d.s1 = STR_PULL;
                g.drv.push_back(d);
                g.val = resolveDrives(g.drv.data(), g.drv.size(), g.w);
                openZero().insert((int)k);
            }
            continue;
        }
        if (g.net || g.val.real || g.val.str) continue;
        g.val.v &= ~g.val.x;
        g.val.x = g.val.z = 0;
        for (auto& h : g.val.hi) { h.v &= ~h.x; h.x = h.z = 0; }
    }
}

// A for loop with a constant trip count in a clocked process (the reset of
// a register file: for (int i = 0; i < 16; i++) rf[i] <= 0) is unrolled:
// each copy reads i as a constant, so an array write gets its fixed
// element and the process needs neither the blocking writes of i nor a
// jump back. It then runs in the cycle domain like any other register
// process (bench/gen_soc.py: 512 such processes were coroutines). The loop
// variable is automatic and local to the loop (12.7.1); it is kept out of
// the waveform, which never shows automatic variables (21.7.1.2).
// Blocking writes of the body (a variable declared in the loop: logic t;
// t = ...) are copied with it.
//
// With comb set, the same is done in combinational processes (always_comb,
// always @*: body; wait; goto 0), before splitCombBlocks: a loop that sets
// one bit per pass (for (int i = 0; i < 32; i++) r[i] = a[31 - i]) becomes
// straight code, which runs without the compare and step of each pass and
// can be split like any other block.
static void unrollSeqLoops(LowerResult& lowered, bool comb = false, bool subsOnly = false) {
    std::set<int> lv(loopVarSigs().begin(), loopVarSigs().end());
    if (lv.empty()) return;
    const bool dbg = std::getenv("MSIM_WHYUNROLL") != nullptr;
    auto plainW = [](const Instr& i) {
        return i.sig >= 0 && i.hi < 0 && !i.arr && i.aidx.empty() && !i.bidx && i.drv < 0 && i.dyn < 0 && !i.de && !i.delay &&
               i.dly.empty() && !i.tmp && i.gate < 0 && !i.udp;
    };
    // The value of e when signal `var` holds `v` and nothing else is read.
    // Only constants, signal reads and plain operators: a read the Reader
    // does not see (a queue's size(), a dynamic array element, a system
    // function) is not a constant (for (i = 0; i < q.size(); i++)).
    std::function<bool(const E&)> plainTree = [&](const E& e) -> bool {
        if (!e) return true;
        if (e->op != Op::Const && e->op != Op::Ref && !(e->op >= Op::Not && e->op <= Op::Mux) && e->op != Op::Pow) return false;
        if (e->arr || e->at) return false;
        for (auto& k : e->kids) if (!plainTree(k)) return false;
        return true;
    };
    auto constEval = [&plainTree](const E& e, int var, const Val* v, Val& out) {
        if (!plainTree(e)) return false;
        bool other = false;
        Reader rd = [&](int s) -> Val {
            if (v && s == var) return *v;
            other = true;
            return S.sigs[(size_t)s].val;
        };
        try { out = eval(e, rd); } catch (...) { return false; }
        return !other;
    };
    std::function<E(const E&, int, const Val&)> sub = [&](const E& e, int var, const Val& v) -> E {
        if (!e) return e;
        if (e->op == Op::Ref && e->sig == var && !e->at && !e->arr) { Val k = v; k.sgn = e->sgn; return konst(k); }
        bool hit = false;
        std::function<bool(const E&)> has = [&](const E& x) {
            if (!x) return false;
            if (x->op == Op::Ref && x->sig == var) return true;
            if (has(x->at)) return true;
            for (auto& k : x->kids) if (has(k)) return true;
            return false;
        };
        hit = has(e);
        if (!hit) return e;
        auto c = std::make_shared<Expr>(*e);
        c->at = sub(c->at, var, v);
        for (auto& k : c->kids) k = sub(k, var, v);
        // Fold what is constant now (rf[i - 1], irq[i] with i known): the
        // generated code then indexes a fixed bit instead of computing one.
        bool pure = !c->at && !c->arr && c->op >= Op::Not && c->op <= Op::Mux && !c->kids.empty();
        for (auto& k : c->kids) pure &= k && k->op == Op::Const;
        // a[i +: w] with i known and in range: a fixed part select.
        if (c->op == Op::DynSlice && !c->at && c->kids.size() == 2 && c->kids[1]->op == Op::Const && !c->kids[1]->k.x && c->kids[0]) {
            const E& a = c->kids[0];
            int aw = a->op == Op::Slice ? a->hi - a->lo + 1 : a->op == Op::Ref && !a->at && !a->arr ? S.sigs[(size_t)a->sig].w : -1;
            int64_t st = v_to_i64(c->kids[1]->k);
            if (c->lo) st = st - c->hi + 1;
            if (aw > 0 && st >= 0 && st + c->hi <= aw) {
                auto sl = node(Op::Slice);
                sl->kids = {a};
                sl->hi = (int)st + c->hi - 1;
                sl->lo = (int)st;
                return sl;
            }
        }
        if (pure) {
            Val r;
            Reader none = [](int s) -> Val { return S.sigs[(size_t)s].val; };
            try { r = eval(c, none); return konst(r); } catch (...) {}
        }
        return c;
    };
    // Unrolls the loops of `code` from `from` on: i = c; top: if (!(cond))
    // goto E; body; i = f(i); goto top; E: with a straight body. Returns
    // how many it unrolled.
    std::set<int> used;
    auto unrollCode = [&](std::vector<Instr>& code, size_t from) -> int {
        int nUnrolled = 0;
        for (size_t pc = from; pc + 3 < code.size(); pc++) {
            // i = c; top: if (!(cond)) goto E; body; step: i = f(i); goto top; E:
            const Instr& a = code[pc];
            if (a.k != IK::Assign || !lv.count(a.sig) || !plainW(a)) continue;
            int var = a.sig;
            const Instr& t = code[pc + 1];
            if (t.k != IK::JmpIfNot || t.xt != Instr::NOX || t.target < pc + 4 || t.target >= code.size()) continue;
            size_t top = pc + 1, E = t.target, step = E - 2;
            if (code[E - 1].k != IK::Jmp || code[E - 1].target != top) continue;
            if (code[step].k != IK::Assign || code[step].sig != var || !plainW(code[step])) continue;
            bool ok = true;
            for (size_t b = top + 1; b < step && ok; b++) {
                const Instr& x = code[b];
                if (x.k == IK::Nba) ok = x.sig != var && x.drv < 0 && x.dyn < 0 && !x.nbaLater && !x.de && !x.delay;
                else if (x.k == IK::Assign)   // a blocking write of the block's own (not a driver, not of i)
                    ok = x.sig != var && x.drv < 0 && x.dyn < 0 && x.dsrc < 0 && !x.de && !x.delay && x.dly.empty() && x.gate < 0 && !x.udp;
                else if (x.k == IK::Jmp || x.k == IK::JmpIfNot)
                    ok = x.target > b && x.target <= E && x.xt == Instr::NOX;   // forward, inside or to the end
                else if (x.k == IK::Call) {   // a plain function call whose body does not name i
                    ok = comb && x.callee && !x.lay && !x.self && x.vslot == -1 && x.init.empty() && x.dinit.empty();
                    if (ok) {
                        std::vector<int> sg; std::vector<const Prog*> seen;
                        collectProgRefs(*x.callee, sg, seen);
                        std::unordered_set<int> wr; seen.clear();
                        collectProgWrites(*x.callee, wr, seen);
                        ok = std::find(sg.begin(), sg.end(), var) == sg.end() && !wr.count(var);
                    }
                }
                else ok = false;
            }
            // Nothing else jumps into the loop.
            for (size_t b = 0; b < code.size() && ok; b++) {
                if (b >= top && b < E) continue;
                const Instr& x = code[b];
                if ((x.k == IK::Jmp || x.k == IK::JmpIfNot) && ((x.target > pc && x.target < E) || (x.xt != Instr::NOX && x.xt > pc && x.xt < E)))
                    ok = false;
            }
            Val v;
            if (!ok || !constEval(a.e, var, nullptr, v)) continue;
            int w = S.sigs[(size_t)var].w;
            v = v_resize(v, w, v.sgn); v.sgn = false;
            std::vector<Instr> out;
            size_t bodyN = step - (top + 1);
            std::vector<size_t> breaks;   // jumps to E, patched at the end
            int iters = 0;
            while (ok) {
                Val c;
                if (!constEval(t.e, var, &v, c) || c.x) { ok = false; break; }
                if (truth(c) != 1) break;
                if (++iters > (comb ? 256 : 64) || out.size() + bodyN > 4096) { ok = false; break; }
                size_t base = out.size();
                for (size_t b = top + 1; b < step; b++) {
                    Instr x = code[b];
                    x.e = sub(x.e, var, v);
                    for (auto& ai : x.aidx) ai = sub(ai, var, v);
                    x.bidx = sub(x.bidx, var, v);   // v[i*8 +: 8] <= ...: the bit index too
                    for (auto& ai : x.args) ai = sub(ai, var, v);
                    if (x.k == IK::Jmp || x.k == IK::JmpIfNot) {
                        if (x.target == E) breaks.push_back(out.size());
                        else x.target = base + (x.target - (top + 1));   // the step: the end of this copy
                    }
                    // and, in a comb block, an Assign to one: the block can then be a static function (prog.hpp: combShape)
                    if ((x.k == IK::Nba || (comb && x.k == IK::Assign)) && x.arr && x.arr->base >= 0 && !x.arr->dynElem && !x.aidx.empty()) {   // a fixed element now?
                        std::vector<int64_t> idx;
                        bool fixed = true;
                        for (auto& ai : x.aidx) {
                            Val iv;
                            if (!constEval(ai, -1, nullptr, iv) || iv.x) { fixed = false; break; }
                            idx.push_back(v_to_i64(iv));
                        }
                        if (fixed) {
                            int64_t off = x.arr->offset(idx);
                            if (off < 0) { x = Instr{}; x.k = IK::Jmp; x.target = out.size() + 1; }   // an invalid index writes nothing (7.4.6)
                            else { x.sig = x.arr->base + (int)off; x.arr = nullptr; x.aidx.clear(); }
                        }
                    }
                    out.push_back(std::move(x));
                }
                Val nv;
                if (!constEval(code[step].e, var, &v, nv)) { ok = false; break; }
                v = v_resize(nv, w, nv.sgn); v.sgn = false;
            }
            if (!ok) continue;
            // Splice: [pc, E) becomes `out`; later targets move by the difference.
            size_t start = pc;
            long delta = (long)out.size() - (long)(E - pc);
            for (auto& x : out) if ((x.k == IK::Jmp || x.k == IK::JmpIfNot)) x.target += start;
            for (size_t b : breaks) out[b].target = start + out.size();
            for (size_t b = 0; b < code.size(); b++) {
                if (b >= pc && b < E) continue;
                Instr& x = code[b];
                if ((x.k == IK::Jmp || x.k == IK::JmpIfNot) && x.target >= E) x.target += delta;
                if (x.xt != Instr::NOX && x.xt >= E) x.xt += delta;
            }
            for (auto& x : out) x.line = x.line ? x.line : code[pc].line;
            code.erase(code.begin() + (long)pc, code.begin() + (long)E);
            code.insert(code.begin() + (long)pc, out.begin(), out.end());
            used.insert(var);
        nUnrolled++;
            if (dbg) std::cerr << "unrolled " << S.sigs[(size_t)var].name << ": " << iters << " times, " << out.size() << " instructions\n";
            pc += out.size() ? out.size() - 1 : 0;
        }
        return nUnrolled;
    };
    // msim -compile: the loops of a function called without a frame (a
    // SHA-3 box reshaped bit by bit in three nested loops), innermost
    // first, so that inlineCombCalls can make it part of the comb block
    // that calls it. MSIM_NOSUBUNROLL turns it off.
    if (subsOnly) {
        std::set<Prog*> callees;
        std::unordered_set<const Prog*> seen;
        std::function<void(const Prog&)> walk = [&](const Prog& p) {
            for (auto& i : p.code) {
                if (i.k == IK::Call && i.callee && !i.lay && !i.self && i.vslot == -1 && i.init.empty() && i.dinit.empty())
                    callees.insert(const_cast<Prog*>(i.callee));
                if (i.callee && seen.insert(i.callee).second) walk(*i.callee);
                for (auto* b : i.branches) if (b && seen.insert(b).second) walk(*b);
            }
        };
        for (auto& lp : lowered.procs) walk(lp.prog);
        for (Prog* p : callees) {
            if (!p->roots.empty() || !p->spans.empty()) continue;
            for (int k = 0; k < 8 && unrollCode(p->code, 0) > 0; k++) {}
        }
    }
    for (auto& lp : lowered.procs) {
        if (lp.program >= 0 || lp.reactive) continue;
        auto& code = lp.prog.code;
        size_t n = code.size();
        if (n < 3 || !lp.prog.roots.empty() || !lp.prog.spans.empty() || code[n - 1].k != IK::Jmp || code[n - 1].target != 0)
            continue;
        // Before inlining, only the blocks that call: their loops stop
        // inlineCombCalls, which takes forward branches only.
        if (subsOnly && std::none_of(code.begin(), code.end(), [](const Instr& x) { return x.k == IK::Call; })) continue;
        if (comb ? code[n - 2].k != IK::WaitEdge || code[0].k == IK::WaitEdge : code[0].k != IK::WaitEdge) continue;
        auto nCalls = [&] { return std::count_if(code.begin(), code.end(), [](const Instr& x) { return x.k == IK::Call; }); };
        const auto calls0 = subsOnly ? nCalls() : 0;
        unrollCode(code, comb ? 0 : 1);
        if (subsOnly && nCalls() > calls0) lp.prog.callsUnrolled = true;
        // What is left of an unrolled variable here: constant writes (its
        // initial value at the block's entry) that nothing reads.
        std::set<int> mine;
        for (auto& x : code) if (x.k == IK::Assign && used.count(x.sig)) mine.insert(x.sig);
        if (mine.empty()) continue;
        std::function<void(const E&)> rd = [&](const E& e) {
            if (!e) return;
            if (e->op == Op::Ref) mine.erase(e->sig);
            if (e->arr) mine.erase(e->arr->base);
            rd(e->at);
            for (auto& k : e->kids) rd(k);
        };
        for (auto& x : code) {
            rd(x.e); rd(x.bidx); rd(x.de); rd(x.fd); rd(x.self);
            for (auto& a : x.aidx) rd(a);
            for (auto& a : x.args) rd(a);
            if (x.k != IK::Assign && x.sig >= 0) mine.erase(x.sig);
            for (auto& [sg, ed] : x.events) mine.erase(sg);
        }
        for (size_t b = 0; b < code.size(); b++) {
            Instr& x = code[b];
            Val k;
            if (x.k == IK::Assign && mine.count(x.sig) && plainW(x) && constEval(x.e, -1, nullptr, k)) {
                int ln = x.line;
                x = Instr{}; x.k = IK::Jmp; x.target = b + 1; x.line = ln;
            }
        }
    }
    for (int x : used) S.sigs[(size_t)x].hide = true;
}

// A nonblocking write to an element of a small array chosen at run time
// (rf[wa] <= y) becomes one fixed write per element, each behind its
// compare: if (wa == 0) rf[0] <= y; else if (wa == 1) ... An index that
// matches none (x, z or out of range) writes nothing, as before (7.4.6).
// The clocked process then has only fixed targets and joins the cycle domain.
static void fixArrayNbas(LowerResult& lowered) {
    std::function<bool(const E&)> pure = [&](const E& e) {
        if (!e) return true;
        if (e->at) return false;
        if (!(e->op <= Op::Mux || e->op == Op::WildEq || (e->op == Op::ArrRead && e->arr && !e->arr->dynElem))) return false;
        for (auto& k : e->kids) if (!pure(k)) return false;
        return true;
    };
    for (auto& lp : lowered.procs) {
        if (lp.program >= 0 || lp.reactive) continue;
        auto& code = lp.prog.code;
        size_t n = code.size();
        if (n < 3 || !lp.prog.roots.empty() || !lp.prog.spans.empty() || code[0].k != IK::WaitEdge || code[n - 1].k != IK::Jmp ||
            code[n - 1].target != 0)
            continue;
        bool any = false;
        for (auto& x : code) if (x.k == IK::Nba && x.arr) any = true;
        if (!any) continue;
        std::vector<Instr> out;
        std::vector<char> made;          // a jump made here: its target is already a new pc
        std::vector<size_t> at(n + 1);   // old pc -> new pc
        for (size_t pc = 0; pc < n; pc++) {
            at[pc] = out.size();
            made.resize(out.size(), 0);
            const Instr& x = code[pc];
            const ArrShape* a = x.arr.get();
            bool ok = x.k == IK::Nba && a && a->base >= 0 && !a->dynElem && x.aidx.size() == 1 && a->dims.size() == 1 && a->count >= 1 &&
                      a->count <= 32 && x.drv < 0 && x.dyn < 0 && !x.nbaLater && !x.de && !x.delay && x.dly.empty() && !x.bidx &&
                      std::min(a->dims[0].first, a->dims[0].second) >= 0 && pure(x.aidx[0]) && pure(x.e);
            if (!ok) { out.push_back(x); made.push_back(0); continue; }
            auto [l, r] = a->dims[0];
            std::vector<size_t> ends;
            for (int o = 0; o < a->count; o++) {
                int64_t idx = l <= r ? l + o : l - o;
                Instr j; j.k = IK::JmpIfNot; j.line = x.line;
                j.e = node(Op::Eq, {x.aidx[0], konst(make((uint64_t)idx, 0, 64))});
                size_t jp = out.size();
                out.push_back(j);
                Instr w = x;
                w.sig = a->base + o; w.arr = nullptr; w.aidx.clear();
                out.push_back(w);
                Instr e; e.k = IK::Jmp; e.line = x.line;
                ends.push_back(out.size());
                out.push_back(e);
                out[jp].target = out.size();   // relative to out, as new pcs
            }
            for (size_t k : ends) out[k].target = out.size();
            made.resize(out.size(), 1);
        }
        at[n] = out.size();
        for (size_t k = 0; k < out.size(); k++) {
            Instr& x = out[k];
            if ((x.k != IK::Jmp && x.k != IK::JmpIfNot) || made[k]) continue;
            x.target = at[std::min<size_t>(x.target, n)];
            if (x.xt != Instr::NOX) x.xt = at[std::min<size_t>(x.xt, n)];
        }
        code = std::move(out);
    }
}

// -x-initial 0: a block with a level-sensitive list (`always @(a or b)`,
// `always @*`) also runs once at time 0, as Verilator settles its
// combinational logic before the first edge. With every variable at 0
// from the start, no input changes at time 0, and a block whose inputs
// are reset to 0 would never run: OpenPiton's io_xbar output control
// (always @(current_route_f or planned_f) sets the route masks) then
// kept its masks at 0 and dropped every packet. In 4-state the X to 0
// change at reset runs it. Blocks rotateAtStar took start armed instead.
//     WaitEdge ; body ; Jmp 0
// becomes
//     JmpIfNot first -> W ; first = 0 ; Jmp B ; W: WaitEdge ; B: body ; Jmp 0
static void levelBlocksAtZero(LowerResult& lowered) {
    size_t done = 0;
    for (auto& pr : lowered.procs) {
        Prog& q = pr.prog;
        const size_t n = q.code.size();
        if (pr.kind != "Always" || !pr.loops || pr.program >= 0 || pr.reactive || n < 2) continue;
        if (!q.roots.empty() || !q.spans.empty()) continue;
        const Instr& w = q.code[0];
        if (w.k != IK::WaitEdge || w.dynWait || q.code[n - 1].k != IK::Jmp || q.code[n - 1].target != 0) continue;
        bool ok = true;
        if (w.events.empty()) ok = w.edge == ANY && w.sig >= 0;
        else for (auto& [sg, ed] : w.events.vec()) ok &= ed == ANY && sg >= 0;
        for (size_t pc = 1; ok && pc < n; pc++) {
            const Instr& x = q.code[pc];
            if (x.k != IK::Jmp && x.k != IK::JmpIfNot) ok &= x.target == 0;
        }
        if (!ok) continue;
        int first = S.sig("$level0_" + std::to_string(done++), 1, false);
        S.sigs[(size_t)first].val = Val{1, 0, 1, 0, false};
        S.sigs[(size_t)first].hide = true;
        for (size_t pc = 1; pc < n; pc++) {
            Instr& x = q.code[pc];
            if (x.k != IK::Jmp && x.k != IK::JmpIfNot) continue;
            if (x.target > 0) x.target += 3;
            if (x.xt != Instr::NOX && x.xt > 0) x.xt += 3;
        }
        Instr g; g.k = IK::JmpIfNot; g.e = ref(first); g.target = 3; g.line = w.line; g.file = w.file;
        Instr c; c.k = IK::Assign; c.sig = first; c.e = konst(Val{0, 0, 1, 0, false}); c.line = w.line; c.file = w.file;
        Instr j; j.k = IK::Jmp; j.target = 4; j.line = w.line; j.file = w.file;
        const Instr pre[3] = {g, c, j};
        q.code.insert(q.code.begin(), pre, pre + 3);
    }
}

// `always @*` (9.4.2.2) lowers to WaitEdge(reads) ; body ; Jmp 0: it waits
// first, so it is not a combinational shape (body ; WaitEdge ; Jmp 0) and
// stays a coroutine. A body of plain assignments and forward jumps becomes
//     JmpIfNot armed -> W ; body ; W: WaitEdge(reads, armed) ; Jmp 0
// which the static schedule ranks like an always_comb (as Verilator treats
// @*). Unlike always_comb, @* does not run at time 0: its outputs keep their
// values until an input changes. `armed` (2-state, 0) is set by a one-shot
// process that waits once on the same inputs, so the body runs from the
// first change on, as the waiting process would. MSIM_NOATSTAR=1 keeps the
// coroutines.
//
// A block that writes its outputs with nonblocking assignments
// (`always @(a or b) t <= a + b;`, as OpenPiton's credit counters do) is
// taken the same way when nothing else writes those outputs and the block
// does not read them: the writes become blocking, as Verilator makes them
// (its COMBDLY), in -compile only. Its readers see the new value in the active region
// instead of after the NBA region, which a design without races cannot
// tell apart. MSIM_NOCOMBDLY=1 keeps such blocks as coroutines.
static void rotateAtStar(LowerResult& lowered, bool compiled) {
    const bool dbg = std::getenv("MSIM_WHYATSTAR") != nullptr;
    const bool combDly = compiled && !std::getenv("MSIM_NOCOMBDLY");   // the interpreter keeps 9.4.2's NBA timing
    size_t done = 0, np = lowered.procs.size();
    std::vector<int> writers;   // per signal: the processes that write it (2: more than one)
    if (combDly) {
        writers.assign(S.sigs.size(), 0);
        for (auto& lp : lowered.procs) {
            std::set<int> mine;
            std::vector<const Prog*> todo{&lp.prog}, seen;
            while (!todo.empty()) {
                const Prog* p = todo.back(); todo.pop_back();
                if (std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
                seen.push_back(p);
                for (const Instr& i : p->code) {
                    if ((i.k == IK::Assign || i.k == IK::Nba || i.k == IK::Force || i.k == IK::Release) && i.sig >= 0) mine.insert(i.sig);
                    if (i.arr) for (int k = 0; k < i.arr->count; k++) mine.insert((int)(i.arr->base + k));
                    if (i.callee) todo.push_back(i.callee);
                    for (const Prog* b : i.branches) if (b) todo.push_back(b);
                }
            }
            for (int x : mine) if ((size_t)x < writers.size()) writers[(size_t)x] = std::min(2, writers[(size_t)x] + 1);
        }
        for (auto& lp : lowered.finals)
            for (const Instr& i : lp.prog.code) if (i.sig >= 0 && (size_t)i.sig < writers.size()) writers[(size_t)i.sig] = 2;
    }
    // A hand-written list names a vector by its full range (C910's
    // `always @(a[2:0] or b)` for a 3-bit a): the event is on the signal
    // "__event<n>" that a continuous assign keeps equal to a[2:0], so it
    // does not name a. A full-range slice changes exactly when a does: wait
    // on a itself. -1: not such a signal, -2: assigned something else.
    std::unordered_map<int, int> evSrc;
    if (!std::getenv("MSIM_NOEVSLICE")) {
        auto src = [](const E& e) -> int {
            if (!e || e->at) return -1;
            if (e->op == Op::Ref && !e->arr && e->sig >= 0) return e->sig;
            if (e->op == Op::Slice && e->kids.size() == 1 && e->kids[0] && e->kids[0]->op == Op::Ref && !e->kids[0]->at &&
                !e->kids[0]->arr && e->kids[0]->sig >= 0 && e->lo == 0 && e->hi + 1 == S.sigs[(size_t)e->kids[0]->sig].w)
                return e->kids[0]->sig;
            return -1;
        };
        auto scan = [&](const Prog& p) {
            for (const Instr& i : p.code) {
                if (i.k != IK::Assign && i.k != IK::Nba) continue;   // a wait on it reads it
                if (i.sig < 0 || (size_t)i.sig >= S.sigs.size() || S.sigs[(size_t)i.sig].name.compare(0, 7, "__event") != 0) continue;
                int s = i.k == IK::Assign && i.hi < 0 && !i.arr && i.aidx.empty() && !i.bidx ? src(i.e) : -1;
                if (s >= 0 && S.sigs[(size_t)s].w != S.sigs[(size_t)i.sig].w) s = -1;
                auto [it, fresh] = evSrc.emplace(i.sig, s < 0 ? -2 : s);
                if (!fresh && it->second != s) it->second = -2;
            }
        };
        for (auto& lp : lowered.procs) scan(lp.prog);
    }
    for (size_t pi = 0; pi < np; pi++) {
        auto& pr = lowered.procs[pi];
        Prog& q = pr.prog;
        size_t n = q.code.size();
        if (pr.kind != "Always" || !pr.loops || pr.program >= 0 || pr.reactive || n < 3) continue;
        if (!q.roots.empty() || !q.spans.empty()) continue;
        const Instr& w = q.code[0];
        const Instr& j = q.code[n - 1];
        if (w.k != IK::WaitEdge || w.dynWait || j.k != IK::Jmp || j.target != 0) continue;
        std::vector<std::pair<int, Edge>> ev = w.events.empty() ? std::vector<std::pair<int, Edge>>{{w.sig, w.edge}} : w.events.vec();
        bool ok = true;
        for (auto& [sg, ed] : ev) ok &= ed == ANY && sg >= 0;
        if (ok && !evSrc.empty()) {
            std::vector<std::pair<int, Edge>> ev2;
            std::set<int> seen;
            for (auto [sg, ed] : ev) {
                if (auto it = evSrc.find(sg); it != evSrc.end() && it->second >= 0) sg = it->second;
                if (seen.insert(sg).second) ev2.push_back({sg, ed});
            }
            ev.swap(ev2);
        }
        std::set<int> nbaT, asgT;
        for (size_t pc = 1; ok && pc + 1 < n; pc++) {
            const Instr& x = q.code[pc];
            if (x.k == IK::Jmp || x.k == IK::JmpIfNot) {
                ok &= x.target > pc && x.target <= n - 1 && (x.xt == Instr::NOX || (x.xt > pc && x.xt <= n - 1));
            } else if (x.k == IK::Assert) ok &= x.join == 1 || x.join == 2;
            else if (x.k == IK::Nba && combDly && !x.de && !x.delay && x.dly.empty() && x.dlyE.empty() && !x.nbaLater && x.drv < 0 &&
                     x.sig >= 0 && (size_t)x.sig < writers.size() && !x.arr && x.aidx.empty() && !x.bidx)
                nbaT.insert(x.sig);
            else { ok &= x.k == IK::Assign && !x.de && !x.delay && x.dly.empty(); if (ok) asgT.insert(x.sig); }
        }
        if (!ok) continue;
        for (int t : nbaT) ok &= writers[(size_t)t] == 1 && !asgT.count(t);
        if (!ok) { if (dbg) std::cerr << "@* kept: an NBA target written elsewhere, line " << q.code[1].line << "\n"; continue; }
        // The wait must cover everything the body reads (the sensitivity of
        // @*, or a complete hand-written list).
        auto rs = combReadSet(q);
        std::set<int> have;
        for (auto& e : ev) have.insert(e.first);
        for (auto& e : rs) ok &= have.count(e.first) > 0;
        if (!ok) { if (dbg) std::cerr << "@* kept: the wait misses a read, line " << q.code[1].line << "\n"; continue; }
        for (auto& e : rs) ok &= !nbaT.count(e.first);
        if (!ok) { if (dbg) std::cerr << "@* kept: reads its own NBA target, line " << q.code[1].line << "\n"; continue; }
        for (size_t pc = 1; pc + 1 < n; pc++) if (q.code[pc].k == IK::Nba) q.code[pc].k = IK::Assign;
        int armed = S.sig("$atstar" + std::to_string(done), 1, false);
        S.sigs[(size_t)armed].val = Val{g_xInit0 ? 1u : 0u, 0, 1, 0, false};   // -x-initial 0: runs at time 0 (levelBlocksAtZero)
        S.sigs[(size_t)armed].hide = true;
        Instr gate;
        gate.k = IK::JmpIfNot;
        gate.e = ref(armed);
        gate.target = n - 1;
        gate.line = q.code[1].line;
        gate.file = q.code[1].file;
        Instr wait = q.code[0];
        ev.push_back({armed, ANY});
        wait = waitInstr(ev);
        wait.line = q.code[0].line;
        wait.file = q.code[0].file;
        q.code[0] = gate;
        q.code.insert(q.code.end() - 1, wait);
        // The one-shot process: wait for the first change, then arm.
        LoweredProc arm;
        arm.kind = "Always";
        arm.loops = false;
        arm.scope = pr.scope;
        Instr w1 = waitInstr(std::vector<std::pair<int, Edge>>(ev.begin(), ev.end() - 1));
        Instr set;
        set.k = IK::Assign;
        set.sig = armed;
        set.e = konst(Val{1, 0, 1, 0, false});
        arm.prog.code = {w1, set};
        // The one-shot process takes the block's place in the start order,
        // so it waits as early as the block would have (a change at time 0
        // from a later process still wakes it); the block, now ranked, goes last.
        LoweredProc blk = std::move(pr);
        lowered.procs[pi] = std::move(arm);
        lowered.procs.push_back(std::move(blk));
        done++;
    }
    if (dbg) std::cerr << "@* rotated: " << done << "\n";
}

// A clocked block that keeps working values in module variables with
// blocking assignments (PicoRV32's `set_mem_do_rinst = 0; ... if (...)
// set_mem_do_rinst = 1;`) is not a seqShape: its Assigns wake readers, so
// it stays a coroutine. When no other process, final block or wait touches
// such a variable and nothing dumps waveforms, nobody can see the change
// events: its Assigns become temporaries (Instr::tmp, a store without
// notification; the value is still kept in the signal, so a read before the
// first write of an activation sees the last one, as before), and the block
// can join the static clocked schedule. MSIM_NOSEQTMP=1 keeps them.
static void localizeSeqBlocking(LowerResult& lowered) {
    const bool dbg = std::getenv("MSIM_WHYSEQTMP") != nullptr;
    size_t ns = S.sigs.size();
    // Per signal: the process that touches it, -1 none, -2 more than one or something else.
    std::vector<int> owner(ns, -1);
    auto touch = [&](int s, int who) {
        if (s < 0 || (size_t)s >= ns) return;
        int& o = owner[s];
        o = (o == -1 || o == who) ? who : -2;
    };
    auto scanProg = [&](const Prog& top, int who) -> bool {
        std::vector<const Prog*> seen, todo{&top};
        while (!todo.empty()) {
            const Prog* p = todo.back(); todo.pop_back();
            if (std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
            seen.push_back(p);
            for (const Instr& i : p->code) {
                if (i.k == IK::Dump) return false;
                touch(i.sig, who);
                for (auto& [sg, ed] : i.events) touch(sg, who);
                if (i.arr) for (int k = 0; k < i.arr->count; k++) touch(i.arr->base + k, who);
                if (i.k == IK::Call && i.callee) todo.push_back(i.callee);
                for (const Prog* b : i.branches) todo.push_back(b);
            }
            std::vector<int> rd;
            std::vector<const Prog*> seen2;
            collectProgRefs(*p, rd, seen2);
            for (int r : rd) touch(r, who);
        }
        return true;
    };
    for (size_t pi = 0; pi < lowered.procs.size(); pi++)
        if (!scanProg(lowered.procs[pi].prog, (int)pi)) return;
    for (auto& f : lowered.finals) if (!scanProg(f.prog, -2)) return;
    for (auto& sp : lowered.subs) if (sp) for (const Instr& i : sp->code) if (i.k == IK::Dump) return;
    size_t done = 0, procsDone = 0;
    for (size_t pi = 0; pi < lowered.procs.size(); pi++) {
        auto& pr = lowered.procs[pi];
        Prog& q = pr.prog;
        size_t n = q.code.size();
        if (!pr.loops || pr.program >= 0 || pr.reactive || n < 3) continue;
        if (!q.roots.empty() || !q.spans.empty()) continue;
        if (q.code[0].k != IK::WaitEdge || q.code[n - 1].k != IK::Jmp || q.code[n - 1].target != 0) continue;
        bool edge = !q.code[0].events.empty() || q.code[0].edge != ANY;
        for (auto& [sg, ed] : q.code[0].events) edge &= ed != ANY;
        // A block woken by any change that schedules nonblocking assignments
        // (a VHDL process: `t = a & b; y <= t; y__9 <= f(t);`) is no
        // combinational shape either, so its private working values may go
        // silent the same way.
        bool nba = false;
        for (size_t pc = 1; pc + 1 < n; pc++) nba |= q.code[pc].k == IK::Nba;
        if (!edge && !nba) continue;   // a clocked block, or one that only schedules
        std::vector<size_t> cand;
        bool ok = true;
        for (size_t pc = 1; ok && pc + 1 < n; pc++) {
            const Instr& x = q.code[pc];
            if (x.k != IK::Assign || x.tmp) continue;
            ok = x.sig >= 0 && (size_t)x.sig < ns && owner[x.sig] == (int)pi && x.drv < 0 && !x.arr && x.aidx.empty() &&
                 x.dyn < 0 && !x.de && !x.delay && x.dly.empty() && x.gate < 0 && !x.udp;
            cand.push_back(pc);
        }
        if (!ok || cand.empty()) {
            if (dbg && !cand.empty()) std::cerr << "seqtmp kept: line " << q.code[1].line << "\n";
            continue;
        }
        static const long lim = std::getenv("MSIM_SEQTMPMAX") ? std::atol(std::getenv("MSIM_SEQTMPMAX")) : -1;   // debug: bisect
        if (lim >= 0 && (long)procsDone >= lim) continue;
        for (size_t pc : cand) q.code[pc].tmp = true;
        if (dbg) for (size_t pc : cand) std::cerr << "seqtmp: line " << q.code[pc].line << " " << S.sigs[q.code[pc].sig].name << " (signal " << q.code[pc].sig << ", process " << pi << ")\n";
        done += cand.size();
        procsDone++;
    }
    if (dbg) std::cerr << "seqtmp: " << done << " assigns in " << procsDone << " clocked blocks\n";
}

// Subroutine calls in a combinational block (always_comb, or an assign whose
// value calls a function) are expanded in place, so the block is straight
// code that the static schedule can rank and split like any other. A static
// subroutine keeps its arguments, result and locals in signals that every
// caller shares; the expanded copy gets its own, when no value ever travels
// between callers through them: here and in every other process each read
// follows a whole write in the same activation.
// A call of a task that does nothing (PicoRV32's `assert in a non-formal
// build calls `task empty_statement; begin end endtask`) becomes a jump to
// the next instruction: a call keeps a clocked block out of the static
// schedule and the cycle domain, where one empty call per block made two
// PicoRV32 blocks per core run as coroutines on every clock edge.
// MSIM_NOEMPTYCALL=1 keeps the calls.
static void dropEmptyCalls(LowerResult& lowered) {
    size_t n = 0;
    auto empty = [](const Prog* c) {
        if (!c) return false;
        for (auto& x : c->code) if (x.k != IK::Ret) return false;
        return c->roots.empty() && c->spans.empty();
    };
    for (auto& pr : lowered.procs)
        for (size_t pc = 0; pc < pr.prog.code.size(); pc++) {
            Instr& i = pr.prog.code[pc];
            if (i.k != IK::Call || !empty(i.callee) || i.lay || !i.init.empty()) continue;
            Instr j;
            j.k = IK::Jmp;
            j.target = pc + 1;
            j.line = i.line;
            j.file = i.file;
            i = std::move(j);
            n++;
        }
    if (std::getenv("MSIM_WHYATSTAR")) std::cerr << "empty task calls dropped: " << n << "\n";
}

static void inlineCombCalls(LowerResult& lowered) {
    const bool dbg = std::getenv("MSIM_WHYINLINE") != nullptr;
    auto plainAssign = [](const Instr& i) {
        return i.k == IK::Assign && i.sig >= 0 && !i.arr && i.aidx.empty() && !i.de && !i.delay && i.dly.empty() && i.drv < 0 &&
               i.dyn < 0 && i.dsrc < 0 && i.dres < 0 && i.dkey < 0 && !i.tmp;
    };
    auto plainCall = [](const Instr& i) {
        return i.k == IK::Call && i.callee && !i.lay && !i.self && i.vslot == -1 && i.init.empty() && i.dinit.empty();
    };
    // A body that is only assignments, forward branches, deferred assertions and such calls.
    std::function<bool(const Prog&, int)> okBody = [&](const Prog& c, int depth) {
        if (depth > 16 || !c.roots.empty() || !c.spans.empty()) return false;   // spans: a disable finds it by its own code (9.6.2)
        for (size_t pc = 0; pc < c.code.size(); pc++) {
            const Instr& i = c.code[pc];
            if (i.k == IK::Jmp || i.k == IK::JmpIfNot) {
                if (i.target <= pc || i.xt != Instr::NOX) return false;
            } else if (i.k == IK::Ret) {
            } else if (i.k == IK::Assert) {
                if (i.join != 1 && i.join != 2) return false;
            } else if (i.k == IK::Call) {
                if (!plainCall(i) || !okBody(*i.callee, depth + 1)) return false;
            } else if (!plainAssign(i)) return false;
        }
        return true;
    };
    std::function<void(const E&, std::set<int>&)> refs = [&](const E& e, std::set<int>& out) {
        if (!e) return;
        if (e->sig >= 0) out.insert(e->sig);
        if (e->arr) out.insert(e->arr->base);
        refs(e->at, out);
        for (auto& k : e->kids) refs(k, out);
    };
    auto instrRefs = [&](const Instr& i, std::set<int>& out) {
        refs(i.e, out); refs(i.bidx, out); refs(i.de, out); refs(i.fd, out); refs(i.self, out);
        for (auto& a : i.args) refs(a, out);
        for (auto& a : i.aidx) refs(a, out);
        for (auto& a : i.init) refs(a.second, out);
        if (i.k == IK::Assert) {
            const AssertInfo& a = asserts().at(i.sig);
            for (auto* cs : {&a.passCap, &a.failCap, &a.passSlot, &a.failSlot})
                for (auto& c : *cs) refs(c, out);
        }
    };
    // Every candidate a body may read before it has written it whole
    // (`def`: written so far; a wait forgets them all). Returns false for a
    // body it cannot follow: its candidates are then all in `bad`.
    std::set<int> cand, bad;
    bool univ = false;   // every signal is a candidate (othersBad below)
    auto isCand = [&](int x) { return univ || cand.count(x) > 0; };
    // def: the bits written so far of each signal (all ones: the whole of it).
    using Def = std::map<int, uint64_t>;
    auto full = [&](int x) -> uint64_t { int w = x >= 0 && (size_t)x < S.sigs.size() ? S.sigs[(size_t)x].w : 0; return w > 0 && w < 64 ? (1ULL << w) - 1 : ~0ULL; };
    auto isDef = [&](const Def& d, int x) { auto it = d.find(x); return it != d.end() && (it->second & full(x)) == full(x); };
    auto both = [](const Def& a, const Def& b) { Def r; for (auto& [x, m] : a) { auto it = b.find(x); if (it != b.end() && (m & it->second)) r[x] = m & it->second; } return r; };
    const char* curWhy = "";
    auto mark = [&](int x, const char* why) { if (univ) { bad.insert(x); return; } if (bad.insert(x).second && dbg && x >= 0 && (size_t)x < S.sigs.size()) std::cerr << "    shared: " << S.sigs[(size_t)x].name << " (" << why << ", " << curWhy << ")\n"; };
    std::function<void(const Prog&, Def&, int)> flow = [&](const Prog& q, Def& def, int depth) {
        size_t n = q.code.size();
        std::vector<char> has(n + 1, 0), back(n + 1, 0);
        std::vector<Def> in(n + 1);
        for (size_t pc = 0; pc < n; pc++)
            if ((q.code[pc].k == IK::Jmp || q.code[pc].k == IK::JmpIfNot) && q.code[pc].target <= pc) back[std::min(q.code[pc].target, n)] = 1;
        auto meet = [&](size_t t, const Def& d) {
            t = std::min(t, n);
            if (!has[t]) { in[t] = d; has[t] = 1; return; }
            in[t] = both(in[t], d);
        };
        in[0] = def; has[0] = 1;
        Def out;   // at the exits
        bool exits = false;
        auto leave = [&](const Def& d) {
            if (!exits) { out = d; exits = true; return; }
            out = both(out, d);
        };
        for (size_t pc = 0; pc < n; pc++) {
            if (back[pc]) { in[pc].clear(); has[pc] = 1; }
            if (!has[pc]) continue;   // not reached (the code after a return)
            Def d = std::move(in[pc]);
            const Instr& i = q.code[pc];
            std::set<int> rd;
            instrRefs(i, rd);
            bool known = true, falls = true;
            switch (i.k) {
                case IK::Assign:
                    if (i.sig >= 0 && (i.bidx || !plainAssign(i) || (i.hi >= 0 && S.sigs[(size_t)i.sig].w > 64))) rd.insert(i.sig);   // keeps the other bits
                    break;
                case IK::Jmp: falls = false; break;
                case IK::JmpIfNot: case IK::Display: case IK::Finish: case IK::Assert: case IK::Ret: break;
                case IK::WaitDelay: break;
                case IK::WaitEdge:
                    if (i.events.empty()) { if (isCand(i.sig)) mark(i.sig, "waited on"); }
                    for (auto& [sg, ed] : i.events) if (isCand(sg)) mark(sg, "waited on");
                    break;
                case IK::Call: break;
                default: known = false; break;
            }
            for (int x : rd) if (isCand(x) && !isDef(d, x)) mark(x, "read before written");
            if (!known) {   // anything else: whatever it names is out
                if (i.sig >= 0 && isCand(i.sig)) mark(i.sig, "other use");
                for (int x : rd) if (isCand(x)) mark(x, "other use");
                for (int x : {i.dsrc, i.dres, i.dkey, i.dyn}) if (isCand(x)) mark(x, "other use");
                for (const Prog* b : i.branches) { Def e; flow(*b, e, depth + 1); }
                d.clear();
            }
            if (i.k == IK::Assign && plainAssign(i) && !i.bidx) {
                if (i.hi < 0) d[i.sig] = ~0ULL;
                else if (S.sigs[(size_t)i.sig].w <= 64) d[i.sig] |= (i.hi - i.lo >= 63 ? ~0ULL : ((1ULL << (i.hi - i.lo + 1)) - 1)) << i.lo;
            }
            if (i.k == IK::WaitDelay || i.k == IK::WaitEdge) d.clear();
            if (i.k == IK::Call) {
                if (i.callee && depth < 16 && !i.lay) flow(*i.callee, d, depth + 1);
                else {
                    if (i.callee) {
                        std::vector<int> sg; std::vector<const Prog*> seen;
                        collectProgRefs(*i.callee, sg, seen);
                        for (int x : sg) if (isCand(x)) mark(x, "other use");
                        std::unordered_set<int> wr; seen.clear();
                        collectProgWrites(*i.callee, wr, seen);
                        for (int x : wr) if (isCand(x)) mark(x, "other use");
                    }
                    d.clear();
                }
            }
            if (i.k == IK::Ret) { leave(d); continue; }
            if (i.k == IK::Jmp || i.k == IK::JmpIfNot) { if (i.target > pc) meet(i.target, d); }
            if (i.k == IK::JmpIfNot && i.xt != Instr::NOX && i.xt > pc) meet(i.xt, d);
            if (falls) meet(pc + 1, d);
        }
        if (has[n]) leave(in[n]);
        def = exits ? out : Def{};
    };
    // What every other process and final block would mark, computed once:
    // the signals each one reads before it writes them whole, waits on or
    // uses some other way (flow with every signal a candidate). A process's
    // own entry is left out of its count; a block inlined below is
    // measured again. Checking every process against each calling block in
    // turn took NVDLA (hundreds of thousands of processes) half an hour.
    std::vector<std::vector<int>> othBad;
    std::unordered_map<int, int> othCnt;
    std::set<int> assertRd;
    auto badOf = [&](const Prog& q) {
        univ = true;
        bad.clear();
        Def d;
        flow(q, d, 0);
        univ = false;
        std::vector<int> v(bad.begin(), bad.end());
        bad.clear();
        return v;
    };
    auto prepare = [&] {
        if (!othBad.empty()) return;
        othBad.resize(lowered.procs.size() + lowered.finals.size());
        for (size_t k = 0; k < othBad.size(); k++) {
            othBad[k] = badOf(k < lowered.procs.size() ? lowered.procs[k].prog : lowered.finals[k - lowered.procs.size()].prog);
            for (int x : othBad[k]) othCnt[x]++;
        }
        for (auto& a : asserts())
            for (auto* cs : {&a.passCap, &a.failCap, &a.passSlot, &a.failSlot})
                for (auto& c : *cs) refs(c, assertRd);
    };
    int serial = 0;
    for (size_t pi = 0; pi < lowered.procs.size(); pi++) {
        LoweredProc& lp = lowered.procs[pi];
        if (lp.program >= 0 || lp.reactive) continue;
        const Prog& p = lp.prog;
        size_t n = p.code.size();
        if (n < 3 || !p.roots.empty() || !p.spans.empty() || p.code[n - 1].k != IK::Jmp || p.code[n - 1].target != 0 || p.code[n - 2].k != IK::WaitEdge) continue;
        bool calls = false, ok = true;
        for (size_t pc = 0; pc + 2 < n && ok; pc++) {
            const Instr& i = p.code[pc];
            if (i.k == IK::Call) { calls = true; ok = plainCall(i) && okBody(*i.callee, 0); }
            // A loop of the block itself too (an issue picker's for loops
            // around a call to an age compare): flow() below starts a loop's
            // head with nothing written, and the splice moves every target
            // past the call, backward ones as well.
            else if (i.k == IK::Jmp || i.k == IK::JmpIfNot) ok = i.target <= n - 2 && i.xt == Instr::NOX;
            else if (i.k == IK::Assert) ok = i.join == 1 || i.join == 2;
            else ok = i.k == IK::Assign;
        }
        if (!calls || !ok) {
            if (dbg && !ok) {
                size_t f = 0;
                bool anyCall = false;
                for (size_t pc = 0; pc + 2 < n; pc++) anyCall |= p.code[pc].k == IK::Call;
                for (size_t pc = 0; pc + 2 < n; pc++) {
                    const Instr& i = p.code[pc];
                    bool g = i.k == IK::Call ? plainCall(i) && okBody(*i.callee, 0)
                           : i.k == IK::Jmp || i.k == IK::JmpIfNot ? i.target > pc && i.target <= n - 2 && i.xt == Instr::NOX
                           : i.k == IK::Assert ? i.join == 1 || i.join == 2 : i.k == IK::Assign;
                    if (!g) { f = pc; break; }
                }
                if (anyCall)
                    std::cerr << "inline " << lp.kind << " line " << p.code[0].line << ": kept, instruction " << f << " kind " << (int)p.code[f].k
                              << " line " << p.code[f].line << (p.code[f].k == IK::Call ? (plainCall(p.code[f]) ? " (call body)" : " (call form)") : "") << "\n";
            }
            continue;
        }
        prepare();
        // The signals of the subroutines: everything their bodies name.
        cand.clear(); bad.clear();
        {
            std::vector<const Prog*> seen;
            std::function<void(const Prog&)> names = [&](const Prog& c) {
                if (std::find(seen.begin(), seen.end(), &c) != seen.end()) return;
                seen.push_back(&c);
                for (auto& i : c.code) {
                    if (i.k == IK::Assign && i.sig >= 0) cand.insert(i.sig);
                    refs(i.e, cand); refs(i.bidx, cand);
                    if (i.k == IK::Call) names(*i.callee);
                }
            };
            for (size_t pc = 0; pc + 2 < n; pc++) if (p.code[pc].k == IK::Call) names(*p.code[pc].callee);
        }
        // The expanded body.
        std::vector<Instr> code = p.code;
        bool big = false;
        for (size_t pos = 0; pos < code.size() && !big;) {
            if (code[pos].k != IK::Call) { pos++; continue; }
            const Prog& c = *code[pos].callee;
            size_t L = c.code.size();
            std::vector<Instr> mid;
            for (size_t k = 0; k < L; k++) {
                Instr i = c.code[k];
                if (i.k == IK::Ret) { Instr j; j.k = IK::Jmp; j.file = i.file; j.line = i.line; j.target = pos + L; i = j; }
                else if (i.k == IK::Jmp || i.k == IK::JmpIfNot) i.target = pos + std::min(i.target, L);
                i.hits = i.taken = 0;
                mid.push_back(std::move(i));
            }
            for (auto& i : code)
                if ((i.k == IK::Jmp || i.k == IK::JmpIfNot) && i.target > pos) i.target += L - 1;
            code.erase(code.begin() + (long)pos);
            code.insert(code.begin() + (long)pos, mid.begin(), mid.end());
            code.back().target = 0;
            big = code.size() > 20000;
        }
        if (big) { if (dbg) std::cerr << "inline " << lp.kind << " line " << p.code[0].line << ": over 20000 instructions\n"; continue; }
        // Calls in an unrolled loop: each trip gets its own copy of the bodies
        // (a branch predictor's table lookups, each folding a 64-bit history,
        // per fetch slot, made one block of 10k instructions that the C++
        // compiler could not build in 16 GB). Such a block stays as it was.
        if (p.callsUnrolled && code.size() > 8192) {
            if (dbg) std::cerr << "inline " << lp.kind << " line " << p.code[0].line << ": " << code.size() << " instructions after unrolled calls, kept\n";
            continue;
        }
        // Which candidates are scratch: never waited on, written only by
        // plain blocking assignments, and written before read everywhere.
        for (int x : cand)
            if (x < 0 || (size_t)x >= S.sigs.size() || S.sigs[(size_t)x].net || !S.sigs[(size_t)x].drv.empty()) mark(x, "other use");
        {
            Prog q;
            q.code = code;
            curWhy = "this block";
            Def d;
            flow(q, d, 0);
        }
        curWhy = "another process";
        for (int x : cand) {
            auto it = othCnt.find(x);
            const int mine = std::binary_search(othBad[pi].begin(), othBad[pi].end(), x) ? 1 : 0;
            if (it != othCnt.end() && it->second - mine > 0) mark(x, "read before written");
            if (assertRd.count(x)) mark(x, "other use");
        }
        std::map<int, int> clone;
        for (int x : cand) {
            if (bad.count(x)) continue;
            bool used = false;
            for (auto& i : code) {
                std::set<int> rd;
                instrRefs(i, rd);
                if (i.k == IK::Assign) rd.insert(i.sig);
                if (rd.count(x)) { used = true; break; }
            }
            if (!used) continue;
            // Named as a temporary of the lowering (_tf...), without the
            // characters that mark array elements and internal signals.
            std::string nm = S.sigs[(size_t)x].name;
            nm = nm.substr(nm.rfind('.') == std::string::npos ? 0 : nm.rfind('.') + 1);
            for (char& ch : nm) if (!std::isalnum((unsigned char)ch)) ch = '_';
            int w = S.sigs[(size_t)x].w;
            clone[x] = S.sig("_tfc" + std::to_string(serial++) + "_" + nm, w, false);
            S.sigs[(size_t)clone[x]].hide = true;
        }
        std::function<E(const E&)> sub = [&](const E& e) -> E {
            if (!e) return e;
            std::set<int> rd;
            refs(e, rd);
            bool hit = false;
            for (int x : rd) hit |= clone.count(x) > 0;
            if (!hit) return e;
            auto c = std::make_shared<Expr>(*e);
            if (c->sig >= 0 && !c->arr) { auto it = clone.find(c->sig); if (it != clone.end()) c->sig = it->second; }
            c->at = sub(c->at);
            for (auto& k : c->kids) k = sub(k);
            return c;
        };
        for (auto& i : code) {
            if (i.k == IK::Assign) { auto it = clone.find(i.sig); if (it != clone.end()) i.sig = it->second; }
            i.e = sub(i.e); i.bidx = sub(i.bidx);
            for (auto& a : i.args) a = sub(a);
        }
        Prog trial = lp.prog;
        trial.code = code;
        CombShape sh;
        bool shaped = combShape(trial, sh);
        if (dbg) {
            std::cerr << "inline " << lp.kind << " line " << p.code[0].line << ": " << n << " -> " << code.size() << " instructions, " << clone.size()
                      << " private of " << cand.size() << (shaped ? "" : " (still not a static block)") << "\n";
        }
        lp.prog.code = std::move(code);
        if (!othBad.empty()) {   // its new code, for the blocks after it
            for (int x : othBad[pi]) othCnt[x]--;
            othBad[pi] = badOf(lp.prog);
            for (int x : othBad[pi]) othCnt[x]++;
        }
    }
}


// An always_comb with if / case that writes several signals, as one slice per
// group of outputs: the block's control flow with only the assignments to
// that group, minus the branches that no longer choose anything, waiting on
// just the signals the slice reads. A controller that sets thirty outputs in
// one case statement otherwise makes everything it reads feed everything it
// writes; on Ibex that tied 106 blocks into one cycle of whole-block
// dependencies, and every change in it re-ran the whole controller.
// Outputs are grouped when one's slice reads the other (an intermediate
// value inside the block), so a slice only reads final values from outside
// its group. The block's deferred assertions form a group of their own.
static void splitCombBlocks(LowerResult& lowered) {
    size_t np = lowered.procs.size();
    // Temporaries of the lowering (_tf<n>: a unique case's "which item
    // matched") that only one process names: a slice that reads one carries
    // the assignments to it, so they do not tie the outputs together.
    std::vector<int> users(S.sigs.size(), 0);
    {
        std::function<void(const E&, std::set<int>&)> all = [&](const E& e, std::set<int>& out) {
            if (!e) return;
            if (e->sig >= 0) out.insert(e->sig);
            for (auto& k : e->kids) all(k, out);
        };
        std::vector<const Prog*> seen;
        std::function<void(const Prog*, std::set<int>&)> walk = [&](const Prog* p, std::set<int>& out) {
            if (!p || std::find(seen.begin(), seen.end(), p) != seen.end()) return;
            seen.push_back(p);
            for (auto& in : p->code) {
                if (in.sig >= 0) out.insert(in.sig);
                all(in.e, out); all(in.bidx, out); all(in.de, out);
                for (auto& a : in.args) all(a, out);
                for (auto& a : in.aidx) all(a, out);
                for (auto& [sg, ed] : in.events) out.insert(sg);
                walk(in.callee, out);
                for (auto* b : in.branches) walk(b, out);
            }
        };
        for (auto& lp : lowered.procs) {
            std::set<int> m;
            seen.clear();
            walk(&lp.prog, m);
            for (int x : m) if ((size_t)x < users.size()) users[(size_t)x]++;
        }
    }
    auto isTemp = [&](int sg) {
        return sg >= 0 && (size_t)sg < users.size() && users[(size_t)sg] == 1 && S.sigs[(size_t)sg].name.rfind("_tf", 0) == 0;
    };
    for (size_t pi = 0; pi < np; pi++) {
        if (lowered.procs[pi].program >= 0 || lowered.procs[pi].reactive) continue;
        CombShape sh;
        {
            const Prog& p = lowered.procs[pi].prog;
            if (!combShape(p, sh) || !sh.branches || sh.outs.size() + (sh.asserts ? 1 : 0) < 2) continue;
        }
        const Prog orig = lowered.procs[pi].prog;
        const auto& code = orig.code;
        size_t n = code.size(), end = n - 2;   // code[end] is the wait
        bool ok = true;
        const char* why = "";
        struct Rep { const char*& w; bool& ok; const LoweredProc& lp; size_t no; ~Rep() { if (std::getenv("MSIM_WHYSPLIT")) std::cerr << "split " << lp.kind << " line " << (lp.prog.code.empty() ? 0 : lp.prog.code[0].line) << " outs " << no << ": " << (*w ? w : "split") << "\n"; } } rep{why, ok, lowered.procs[pi], sh.outs.size()};
        std::set<int> refAll;
        std::function<void(const E&, std::set<int>&)> refs = [&](const E& e, std::set<int>& out) {
            if (!e) return;
            if (e->arr) { ok = false; why = "arr"; }   // an element chosen at run time: no fixed set of signals
            if (e->op == Op::Ref && e->sig >= 0) out.insert(e->sig);
            for (auto& k : e->kids) refs(k, out);
        };
        for (size_t pc = 0; pc < end; pc++) {
            const Instr& i = code[pc];
            if ((i.k == IK::Jmp || i.k == IK::JmpIfNot) && i.target <= pc) { ok = false; why = "loop"; }   // a loop
            if (i.tmp || i.xt != Instr::NOX) { ok = false; why = "-xprop code"; }   // shared temporaries, out-of-line jumps
            if (i.bidx) { ok = false; why = "variable bit select"; }
            if (i.k == IK::Assert) {
                const AssertInfo& a = asserts().at(i.sig);
                for (auto* cs : {&a.passCap, &a.failCap})
                    for (auto& c : *cs) refs(c, refAll);
            }
            refs(i.e, refAll);
        }
        const Instr& w = code[end];
        std::vector<std::pair<int, Edge>> ev = w.events;
        if (ev.size() <= 1) ev = {{w.sig, w.edge}};
        for (auto& [sg, ed] : ev) if (!refAll.count(sg)) { ok = false; if (!*why) why = "waits on a signal the body does not name"; }
        if (!ok) continue;
        // Output index of each instruction: its signal's, or the assertions' (last).
        size_t no = sh.outs.size() + (sh.asserts ? 1 : 0);
        auto outOf = [&](const Instr& i) -> int {
            if (i.k == IK::Assert) return (int)sh.outs.size();
            if (i.k != IK::Assign || isTemp(i.sig)) return -1;
            for (size_t k = 0; k < sh.outs.size(); k++) if (sh.outs[k] == i.sig) return (int)k;
            return -1;
        };
        std::vector<int> grp(no);
        for (size_t k = 0; k < no; k++) grp[k] = (int)k;
        std::function<int(int)> find = [&](int x) { while (grp[x] != x) x = grp[x] = grp[grp[x]]; return x; };
        // The slice of one group: nxt[pc] is the first instruction it keeps
        // at or after pc (end: none). A branch is kept when its two ways differ.
        std::vector<size_t> nxt(n);
        std::vector<char> keep(n);
        auto slice = [&](int g) {
            std::set<int> temps;   // the temporaries the slice reads: their assignments stay too
            for (;;) {
                nxt[end] = end;
                for (size_t pc = end; pc-- > 0;) {
                    const Instr& i = code[pc];
                    keep[pc] = 0;
                    if (i.k == IK::Jmp) nxt[pc] = nxt[i.target];
                    else if (i.k == IK::JmpIfNot) {
                        size_t a = nxt[pc + 1], b = nxt[i.target];
                        if (a == b) nxt[pc] = a;
                        else { nxt[pc] = pc; keep[pc] = 1; }
                    } else if ((outOf(i) >= 0 && find(outOf(i)) == g) || (i.k == IK::Assign && temps.count(i.sig))) { nxt[pc] = pc; keep[pc] = 1; }
                    else nxt[pc] = nxt[pc + 1];
                }
                size_t before = temps.size();
                std::set<int> rd;
                for (size_t pc = 0; pc < end; pc++) if (keep[pc]) refs(code[pc].e, rd);
                for (int x : rd) if (isTemp(x)) temps.insert(x);
                if (temps.size() == before) break;
            }
        };
        for (bool again = true; again;) {
            again = false;
            for (size_t k = 0; k < no && !again; k++) {
                if (find((int)k) != (int)k || (k < sh.outs.size() && isTemp(sh.outs[k]))) continue;
                slice((int)k);
                std::set<int> rd;
                for (size_t pc = 0; pc < end; pc++) {
                    if (!keep[pc]) continue;
                    refs(code[pc].e, rd);
                    if (code[pc].k == IK::Assign && (code[pc].hi >= 0 || code[pc].bidx)) rd.insert(code[pc].sig);   // a part write keeps the other bits
                }
                for (size_t j = 0; j < sh.outs.size(); j++)
                    if (rd.count(sh.outs[j]) && !isTemp(sh.outs[j]) && find((int)j) != (int)k) { grp[find((int)j)] = (int)k; again = true; }
            }
        }
        std::vector<int> roots;
        for (size_t k = 0; k < no; k++)
            if (find((int)k) == (int)k && !(k < sh.outs.size() && isTemp(sh.outs[k]))) roots.push_back((int)k);
        if (roots.size() < 2) { why = "one group"; continue; }
        std::vector<Prog> progs;
        for (int g : roots) {
            slice(g);
            Prog q;
            q.pd = orig.pd; q.pstate = orig.pstate;
            std::vector<size_t> at(n, 0);       // old pc -> new index
            std::vector<std::pair<size_t, size_t>> fix;   // new index of a jump, old target pc
            std::set<int> rd;
            for (size_t pc = 0; pc < end; pc++) {
                if (!keep[pc]) continue;
                at[pc] = q.code.size();
                Instr i = code[pc];
                refs(i.e, rd);
                if (i.k == IK::Assert) {
                    const AssertInfo& a = asserts().at(i.sig);
                    for (auto* cs : {&a.passCap, &a.failCap})
                        for (auto& c : *cs) refs(c, rd);
                }
                q.code.push_back(i);
                if (i.k == IK::JmpIfNot) fix.push_back({q.code.size() - 1, nxt[i.target]});
                // Falls through to the next kept instruction, or jumps to where it went.
                size_t to = nxt[pc + 1], nextKept = pc + 1;
                while (nextKept < end && !keep[nextKept]) nextKept++;
                if (to != nextKept) {
                    Instr j; j.k = IK::Jmp; j.file = i.file; j.line = i.line;
                    q.code.push_back(j);
                    fix.push_back({q.code.size() - 1, to});
                }
            }
            size_t first = nxt[0];
            if (first != end) {
                size_t fk = 0;
                while (fk < end && !keep[fk]) fk++;
                if (first != fk) { ok = false; why = "entry"; break; }   // cannot happen: the first kept instruction is nxt[0]
            }
            at[end] = q.code.size();
            for (auto& [ni, old] : fix) q.code[ni].target = at[old];
            Instr wt = w;
            wt.events.clear();
            for (auto& e : ev) if (rd.count(e.first)) wt.events.push_back(e);
            if (wt.events.empty()) { ok = false; why = "a slice waits on nothing"; break; }   // reads nothing it waits on: leave the block whole
            if (wt.events.size() == 1) { wt.sig = wt.events[0].first; wt.edge = wt.events[0].second; wt.events.clear(); }
            q.code.push_back(wt);
            Instr back = code[n - 1];
            q.code.push_back(back);
            progs.push_back(std::move(q));
        }
        if (!ok) continue;
        for (auto& q : progs) {
            CombShape c;
            if (!combShape(q, c)) { ok = false; why = "slice shape"; break; }
        }
        if (!ok) continue;
        // A temporary that several slices assign (each recomputes it before
        // reading it) gets its own copy in every slice after the first: one
        // signal written by several processes stays in S.sigs, and every
        // write there checks for waiters (MSIM_NOSPLITTEMP=1: shared).
        if (!std::getenv("MSIM_NOSPLITTEMP")) {
            std::map<int, int> nSl;
            for (auto& q : progs) {
                std::set<int> w;
                for (auto& i : q.code) if (i.k == IK::Assign && isTemp(i.sig)) w.insert(i.sig);
                for (int x : w) nSl[x]++;
            }
            static int splitSerial = 0;
            for (size_t k = 1; k < progs.size(); k++) {
                std::map<int, int> clone;
                for (auto& i : progs[k].code)
                    if (i.k == IK::Assign && nSl.count(i.sig) && nSl[i.sig] > 1 && !clone.count(i.sig)) {
                        const auto& t = S.sigs[(size_t)i.sig];
                        std::string nm = t.name.substr(t.name.rfind('.') == std::string::npos ? 0 : t.name.rfind('.') + 1);
                        for (char& ch : nm) if (!std::isalnum((unsigned char)ch)) ch = '_';
                        const int w = t.w;
                        const int c = S.sig("_tfs" + std::to_string(splitSerial++) + "_" + nm, w, false);
                        S.sigs[(size_t)c].hide = true;
                        clone[i.sig] = c;
                    }
                if (clone.empty()) continue;
                if (std::getenv("MSIM_WHYSPLIT")) std::cerr << "split: slice " << k << " gets its own copy of " << clone.size() << " temporaries\n";
                std::function<E(const E&)> sub = [&](const E& e) -> E {
                    if (!e) return e;
                    bool hit = e->sig >= 0 && !e->arr && clone.count(e->sig);
                    E at = sub(e->at);
                    std::vector<E> kids;
                    for (auto& kd : e->kids) { kids.push_back(sub(kd)); hit |= kids.back() != kd; }
                    hit |= at != e->at;
                    if (!hit) return e;
                    auto c = std::make_shared<Expr>(*e);
                    if (c->sig >= 0 && !c->arr) { auto it = clone.find(c->sig); if (it != clone.end()) c->sig = it->second; }
                    c->at = at;
                    c->kids = std::move(kids);
                    return c;
                };
                for (auto& i : progs[k].code) {
                    if (i.k == IK::Assign) { auto it = clone.find(i.sig); if (it != clone.end()) i.sig = it->second; }
                    i.e = sub(i.e); i.bidx = sub(i.bidx); i.de = sub(i.de);
                    for (auto& a : i.args) a = sub(a);
                    for (auto& a : i.aidx) a = sub(a);
                }
            }
        }
        LoweredProc tmpl = lowered.procs[pi];
        lowered.procs[pi].prog = std::move(progs[0]);
        for (size_t k = 1; k < progs.size(); k++) {
            LoweredProc lp = tmpl;
            lp.prog = std::move(progs[k]);
            lowered.procs.push_back(std::move(lp));
        }
    }
}

// Under -upf, a process stays a coroutine on the interpreter when power can
// gate it (it is in a power domain) or it runs UPF code (an isolation or
// level-shifter cell on a port connection, the UPF package): the rest of the
// design is planned, and runs on several threads, as without -upf.
// A process that writes a signal the UPF runtime watches (a supply or power
// state control, a logic expression's operand) stays a coroutine too, so the
// power states see its value in the same order as without planning.
static bool upfPinned(const Prog& q) {
    if (!g_upf) return false;
    if (q.pd >= 0) return true;
    static const std::set<int> watched = [] {
        std::set<int> w;
        for (auto& [sg, e] : upfrt::rt().watch) w.insert(sg);
        return w;
    }();
    for (auto& i : q.code)
        if ((i.k == IK::Assign || i.k == IK::Nba) && i.sig >= 0 && watched.count(i.sig)) return true;
    std::function<bool(const E&)> has = [&](const E& e) -> bool {
        if (!e) return false;
        if (e->op == Op::SysFn && e->hi == SF_UPF) return true;
        if (has(e->at)) return true;
        for (auto& k : e->kids) if (has(k)) return true;
        return false;
    };
    for (auto& i : q.code) {
        if (has(i.e) || has(i.bidx) || has(i.de) || has(i.fd) || has(i.self)) return true;
        for (auto& a : i.args) if (has(a)) return true;
        for (auto& a : i.aidx) if (has(a)) return true;
        if (i.k == IK::Call || i.k == IK::Fork) return true;   // the callee may run UPF code
    }
    return false;
}

// msim -compile: combinational processes that feed each other (a cycle of
// whole-block dependencies, such as routers whose ready outputs depend on
// the ready inputs that their neighbours compute) keep the design out of the
// cycle domain and the partitions. Each such cycle becomes one process that
// runs its members in turn until the signals fed back to an earlier member
// stop changing, as the interpreter's levelized schedule does (it re-runs a
// cycle's ranks until they are stable) and as Verilator does for UNOPTFLAT
// logic. The loop stops after kCycleLimit passes. MSIM_NOCYCMERGE turns it off;
// MSIM_WHYCYCMERGE reports each merged cycle.
static void mergeCombCycles(LowerResult& lowered) {
    static constexpr uint64_t kCycleLimit = 1000;
    const bool dbg = std::getenv("MSIM_WHYCYCMERGE") != nullptr;
    std::vector<CombShape> shapes;
    std::vector<size_t> procOf;
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        CombShape c;
        if (lowered.procs[i].program < 0 && !lowered.procs[i].reactive && !upfPinned(lowered.procs[i].prog) && combShape(lowered.procs[i].prog, c)) {
            shapes.push_back(c);
            procOf.push_back(i);
        }
    }
    std::vector<int> cyc;
    bool cyclic = false;
    g_combCycles = &cyc;
    combSchedule(shapes, nullptr, &cyclic);
    g_combCycles = nullptr;
    if (!cyclic) return;
    std::map<int, std::vector<size_t>> comps;   // cycle -> indices into shapes
    for (size_t a = 0; a < cyc.size(); a++)
        if (cyc[a] >= 0) comps[cyc[a]].push_back(a);
    // a feeds b through signal o: b reads bits of o that a writes (as combSchedule).
    auto feeds = [&](size_t a, size_t b, std::set<int>* through) {
        bool any = false;
        for (int o : shapes[a].outs) {
            bool reads = false, hit = false;
            for (auto& r : shapes[b].rbits) {
                if (r.sig != o) continue;
                reads = true;
                for (auto& w : shapes[a].wbits)
                    if (w.sig == o && (w.lo < 0 || r.lo < 0 || (w.lo <= r.hi && r.lo <= w.hi))) hit = true;
            }
            if (!reads) for (int x : shapes[b].ins) if (x == o) hit = true;   // waits on it, reads it in a call
            if (hit) { any = true; if (through) through->insert(o); }
        }
        return any;
    };
    std::vector<char> drop(lowered.procs.size(), 0);
    static int serial = 0;
    size_t nMerged = 0;
    // A large cycle stays as separate processes: merged, any change re-ran all
    // of it (OpenTitan's rram_ctrl, 15227 blocks: 44% of the run, 1.8x
    // slower than event-driven). The design then has no cycle domain.
    static const size_t maxMerge = [] { const char* e = std::getenv("MSIM_CYCMERGEMAX"); return e ? (size_t)std::atol(e) : (size_t)64; }();
    for (auto& [id, mem] : comps) {
        if (mem.size() < 2) continue;
        if (mem.size() > maxMerge) {
            if (dbg) std::cerr << "cycle " << id << ": " << mem.size() << " blocks, not merged (over " << maxMerge << ", MSIM_CYCMERGEMAX)\n";
            continue;
        }
        size_t m = mem.size();
        std::vector<std::vector<size_t>> out(m), in(m);
        for (size_t x = 0; x < m; x++)
            for (size_t y = 0; y < m; y++)
                if (x != y && feeds(mem[x], mem[y], nullptr)) { out[x].push_back(y); in[y].push_back(x); }
        // Order with few back edges (Eades, Lin and Smyth): sinks to the end,
        // sources to the front, otherwise the node with most out minus in.
        std::vector<char> done(m, 0);
        std::vector<size_t> head, tail;
        auto deg = [&](size_t v, bool o) { size_t d = 0; for (size_t w : (o ? out[v] : in[v])) d += !done[w]; return d; };
        for (size_t left = m; left > 0;) {
            bool moved = true;
            while (moved) {
                moved = false;
                for (size_t v = 0; v < m; v++)
                    if (!done[v] && deg(v, true) == 0) { tail.push_back(v); done[v] = 1; left--; moved = true; }
                for (size_t v = 0; v < m; v++)
                    if (!done[v] && deg(v, false) == 0) { head.push_back(v); done[v] = 1; left--; moved = true; }
            }
            if (!left) break;
            size_t best = m; long bd = 0;
            for (size_t v = 0; v < m; v++)
                if (!done[v]) { long d = (long)deg(v, true) - (long)deg(v, false); if (best == m || d > bd) { best = v; bd = d; } }
            head.push_back(best); done[best] = 1; left--;
        }
        std::vector<size_t> ord = head;
        ord.insert(ord.end(), tail.rbegin(), tail.rend());
        std::vector<size_t> pos(m);
        for (size_t k = 0; k < m; k++) pos[ord[k]] = k;
        // The signals a later (or the same) member writes for an earlier one.
        std::set<int> fb;
        for (size_t x = 0; x < m; x++)
            for (size_t y : out[x])
                if (pos[y] <= pos[x]) feeds(mem[x], mem[y], &fb);
        if (fb.empty()) continue;
        Prog merged = lowered.procs[procOf[mem[ord[0]]]].prog;
        merged.code.clear();
        auto tmpSig = [&](const std::string& base, int w) {
            std::string nm = base;
            nm = nm.substr(nm.rfind('.') == std::string::npos ? 0 : nm.rfind('.') + 1);
            for (char& ch : nm) if (!std::isalnum((unsigned char)ch)) ch = '_';
            int t = S.sig("_tfk" + std::to_string(serial++) + "_" + nm, w, false);
            S.sigs[(size_t)t].hide = true;
            return t;
        };
        auto assign = [&](int sig, E e) { Instr a; a.k = IK::Assign; a.sig = sig; a.e = std::move(e); a.tmp = true; return a; };
        const int cnt = tmpSig("passes", 32);
        merged.code.push_back(assign(cnt, konst(make(0, 0, 32))));
        const size_t top = merged.code.size();
        std::vector<std::pair<int, int>> olds;   // signal, its value at the top of the pass
        for (int f : fb) {
            int o = tmpSig(S.sigs[(size_t)f].name, S.sigs[(size_t)f].w);
            olds.push_back({f, o});
            merged.code.push_back(assign(o, ref(f)));
        }
        std::set<std::pair<int, Edge>> evs;
        for (size_t k = 0; k < m; k++) {
            const Prog& q = lowered.procs[procOf[mem[ord[k]]]].prog;
            const size_t n = q.code.size(), at = merged.code.size(), end = at + (n - 2);
            merged.segs.push_back({at, end});
            for (size_t i = 0; i + 2 < n; i++) {
                Instr c = q.code[i];
                if (c.k == IK::Jmp || c.k == IK::JmpIfNot) {
                    c.target = c.target >= n - 2 ? end : at + c.target;
                    if (c.xt != Instr::NOX) c.xt = c.xt >= n - 2 ? end : at + c.xt;
                }
                merged.code.push_back(std::move(c));
            }
            const Instr& w = q.code[n - 2];
            if (w.events.empty()) evs.insert({w.sig, w.edge});
            else for (auto& e : w.events) evs.insert(e);
        }
        merged.code.push_back(assign(cnt, bin(Op::Add, ref(cnt), konst(make(1, 0, 32)))));
        E changed;
        for (auto& [f, o] : olds) {
            E ne = un(Op::LogNot, bin(Op::CaseEq, ref(o), ref(f)));
            changed = changed ? bin(Op::LogOr, changed, ne) : ne;
        }
        Instr again;
        again.k = IK::JmpIfNot;
        again.e = bin(Op::LogAnd, changed, bin(Op::Lt, ref(cnt), konst(make(kCycleLimit, 0, 32))));
        again.target = merged.code.size() + 2;   // the wait
        merged.code.push_back(again);
        Instr back;
        back.k = IK::Jmp;
        back.target = top;
        merged.code.push_back(back);
        Instr wt;
        wt.k = IK::WaitEdge;
        wt.edge = ANY;
        for (auto& e : evs) wt.events.push_back(e);
        if (wt.events.size() == 1) { wt.sig = wt.events[0].first; wt.edge = wt.events[0].second; wt.events.clear(); }
        merged.code.push_back(wt);
        Instr j0;
        j0.k = IK::Jmp;
        j0.target = 0;
        merged.code.push_back(j0);
        CombShape chk;
        if (!combShape(merged, chk)) { if (dbg) std::cerr << "cycle " << id << ": merged block is not a comb shape, left as it is\n"; continue; }
        if (dbg) {
            std::cerr << "cycle " << id << ": " << m << " blocks merged, " << fb.size() << " signals fed back:";
            size_t k = 0;
            for (int f : fb) { if (k++ == 8) { std::cerr << " ..."; break; } std::cerr << " " << S.sigs[(size_t)f].name; }
            std::cerr << "\n";
        }
        lowered.procs[procOf[mem[ord[0]]]].prog = std::move(merged);
        lowered.procs[procOf[mem[ord[0]]]].loops = true;
        for (size_t k = 1; k < m; k++) drop[procOf[mem[ord[k]]]] = 1;
        nMerged++;
    }
    if (!nMerged) return;
    std::vector<LoweredProc> keep;
    keep.reserve(lowered.procs.size());
    for (size_t i = 0; i < lowered.procs.size(); i++)
        if (!drop[i]) keep.push_back(std::move(lowered.procs[i]));
    lowered.procs = std::move(keep);
}

// msim -compile: a continuous assign that copies one whole signal into
// another of the same width (a = b; port connections, clock and reset
// buffers, feed-throughs: OpenTitan has about 100,000) costs a process run
// and a kernel write per change of b, and a delta cycle for every reader.
// Each reader of a reads b instead, and the assign goes, as Verilator's
// assignment substitution does. Only when a has no other writer and every
// place that reads it is a process (or a subroutine, a final block) msim
// can rewrite: designs with clocking blocks, concurrent assertions,
// covergroups, timing checks or paths keep their assigns. With a waveform, a
// is a mirror of b (Sim::addMirror): written as an alias of b, never twice.
// a's own value is no longer updated (nothing reads it).
// MSIM_NOWIRESUB turns it off; MSIM_WHYWIRESUB reports the count.
static void substituteWires(LowerResult& lowered) {
    const bool dbg = std::getenv("MSIM_WHYWIRESUB") != nullptr;
    {
        const char* why = !concAsserts().empty() ? "concurrent assertions" : !clockings().empty() ? "clocking blocks"
                        : !cgDefs().empty() || !cgInsts().empty() ? "covergroups" : !timingChecks().empty() ? "timing checks"
                        : !pathRecs().empty() ? "specify paths"
                        : !gateRecs().empty() && (vpi::st().active || !sdfRequests().empty() || sdfAtRunTime()) ? "gate delays changed at run time"
                        : !sampleClocks().empty() || !shadowPairs().empty() ? "sampled values"
                        : nullptr;
        if (why) { if (dbg) std::cerr << "wire substitution: off (" << why << ")\n"; return; }
    }
    const size_t ns = S.sigs.size();
    std::vector<char> bad(ns, 0);   // nonzero: why (below)   // written, or named in a way msim does not rewrite
    std::vector<int> cand(ns, -1);  // a -> the process with the assign a = b
    int why = 0;   // MSIM_WHYWIRESUB: the first reason a copy stays
    auto mark = [&](int s) { if (s >= 0 && (size_t)s < ns && !bad[(size_t)s]) bad[(size_t)s] = (char)why; };
    auto range = [&](const ArrShape* a) {
        if (!a) return;
        for (int64_t k = 0; k < a->count; k++) mark((int)(a->base + k));
    };
    why = 1; for (auto& t : vifTab()) for (int s : t) mark(s);
    why = 2; for (auto& [s, k] : lowered.netKinds) mark(s);
    for (auto& [s, k] : lowered.freeVars) mark(s);
    why = 3; for (auto& d : lowered.trans) { mark(d.a); mark(d.b); }   // switches, strengths, net delays: the kernel's
    for (auto& d : lowered.mos) { mark(d.out); mark(d.src); }
    {   // a one-bit port connection is a switch only when its source can be weak (msimMain, 23.3.3.7)
        std::vector<char> weak(ns, 0);
        for (auto& [s, k] : lowered.netKinds) if (k != NR_WIRE && (size_t)s < ns) weak[(size_t)s] = 1;
        for (auto& d : lowered.mos) if ((size_t)d.out < ns) weak[(size_t)d.out] = 1;
        for (auto& d : lowered.trans) { if ((size_t)d.a < ns) weak[(size_t)d.a] = 1; if ((size_t)d.b < ns) weak[(size_t)d.b] = 1; }
        for (auto& lp : lowered.procs)
            for (auto& i : lp.prog.code)
                if (i.drv >= 0 && i.sig >= 0 && (size_t)i.sig < ns && (i.s0 != STR_STRONG || i.s1 != STR_STRONG)) weak[(size_t)i.sig] = 1;
        for (bool more = true; more;) {
            more = false;
            for (auto& d : lowered.portStr)
                if ((size_t)d.src < ns && (size_t)d.out < ns && weak[(size_t)d.src] && !weak[(size_t)d.out]) { weak[(size_t)d.out] = 1; more = true; }
        }
        for (auto& d : lowered.portStr) if ((size_t)d.src < ns && weak[(size_t)d.src]) { mark(d.out); mark(d.src); }
    }
    for (auto& [s, d] : lowered.netDelays) mark(s);
    for (auto& d : lowered.trireg) mark(d.sig);
    // A delayed gate or continuous assign keeps the signals it drives (its
    // delay applies to them), and so does a copy of one: its net starts at z
    // and the copy's write at time 0 is an event its readers see, which the
    // gate's own output (x from the start) does not make. Copies elsewhere
    // in the design still go: C910's gate delays had turned substitution
    // off for all of its clock copies.
    std::vector<char> gateOut(ns, 0);
    for (auto& g : gateRecs())
        for (int s : g.outs) { mark(s); if (s >= 0 && (size_t)s < ns) gateOut[(size_t)s] = 1; }
    std::function<void(const E&)> ex = [&](const E& e) {
        if (!e) return;
        why = 4; if (e->op != Op::Ref || e->at) mark(e->sig);
        why = 5; range(e->arr.get());
        ex(e->at);
        for (auto& k : e->kids) ex(k);
    };
    auto isCand = [&](const LoweredProc& lp) -> const Instr* {
        const Prog& p = lp.prog;
        if (lp.program >= 0 || lp.reactive || p.code.size() != 3 || !p.roots.empty() || !p.spans.empty()) return nullptr;
        const Instr& a = p.code[0];
        if (a.k != IK::Assign || p.code[1].k != IK::WaitEdge || p.code[2].k != IK::Jmp || p.code[2].target != 0) return nullptr;
        if (a.sig < 0 || (size_t)a.sig >= ns || a.bidx || a.arr || !a.aidx.empty() || a.de || a.delay || !a.dly.empty() ||
            !a.dlyE.empty() || a.gate >= 0 || a.udp || a.tmp || a.xq || a.dyn >= 0 || a.s0 != STR_STRONG || a.s1 != STR_STRONG) return nullptr;
        // A port bound to the whole of a vector by a part select
        // (.q(state[3:0])) is a copy too: other simulators collapse it
        // with the rest, and keeping it alone makes it a delta later than
        // the copies around it (OpenPiton's MIL state machine then reads
        // its new inputs with the old state).
        if (a.hi >= 0 && (a.lo != 0 || a.hi != S.sigs[(size_t)a.sig].w - 1)) return nullptr;
        if (!a.e) return nullptr;
        const Expr* r = a.e.get();
        if (r->op == Op::Slice && r->kids.size() == 1 && r->kids[0] && r->kids[0]->op == Op::Ref && r->kids[0]->sig >= 0 &&
            (size_t)r->kids[0]->sig < ns && r->lo == 0 && r->hi == S.sigs[(size_t)r->kids[0]->sig].w - 1)
            r = r->kids[0].get();
        if (r->op != Op::Ref || r->at || r->arr || !r->kids.empty()) return nullptr;
        int b = r->sig;
        if (b < 0 || (size_t)b >= ns || b == a.sig) return nullptr;
        const auto& A = S.sigs[(size_t)a.sig];
        const auto& B = S.sigs[(size_t)b];
        if (A.w != B.w || A.val.real || B.val.real || A.kind != NR_WIRE || A.fl || B.fl) return nullptr;
        // A net b that starts other than a (an undriven net's z; a driven
        // net starts at x): reading b for a would lose a's change at time 0.
        if (a.drv >= 0 ? A.drv.size() != 1 : !A.drv.empty()) return nullptr;
        return &a;
    };
    std::unordered_set<const Prog*> seen;
    std::function<void(const Prog&, const Instr*)> scan = [&](const Prog& p, const Instr* own) {
        for (auto& in : p.code) {
            if (&in == own) continue;
            if (in.k == IK::Dump) { std::fill(bad.begin(), bad.end(), 9); return; }
            why = 6 + (in.k == IK::Assign || in.k == IK::Nba); if (in.k != IK::WaitEdge) { mark(in.sig); for (auto& [sg, ed] : in.events) mark(sg); }
            why = 8; mark(in.dsrc); mark(in.dres); mark(in.dkey); mark(in.dyn);
            for (auto& [slot, s] : in.dinit) mark(s);
            why = 5; range(in.arr.get());
            ex(in.e); ex(in.bidx); ex(in.de); ex(in.fd);
            for (auto& x : in.args) ex(x);
            for (auto& x : in.aidx) ex(x);
            for (auto& x : in.dlyE) ex(x);
            for (auto& [slot, x] : in.init) ex(x);
            if (in.callee && seen.insert(in.callee).second) scan(*in.callee, nullptr);
            for (auto* b : in.branches) if (b && seen.insert(b).second) scan(*b, nullptr);
        }
    };
    std::vector<const Instr*> own(lowered.procs.size(), nullptr);
    std::vector<int> srcOf(lowered.procs.size(), -1);   // the copy's source (through a whole-width slice)
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        own[i] = isCand(lowered.procs[i]);
        if (own[i]) srcOf[i] = own[i]->e->op == Op::Slice ? own[i]->e->kids[0]->sig : own[i]->e->sig;
        if (own[i]) { int a = own[i]->sig; if (cand[(size_t)a] >= 0) bad[(size_t)a] = 10; else cand[(size_t)a] = (int)i; }
        scan(lowered.procs[i].prog, own[i]);
    }
    for (auto& lp : lowered.finals) scan(lp.prog, nullptr);
    for (auto& sp : lowered.subs) if (sp && seen.insert(sp.get()).second) scan(*sp, nullptr);
    // a and b start alike (a driven net starts at x; an undriven net's z
    // or a variable's initializer differ): else reading b for a would lose
    // a's change at time 0.
    auto same = [](const Val& p, const Val& q, int w) {   // bits [w-1:0] only
        for (int k = 0; k * 64 < w; k++) {
            const uint64_t m = w - k * 64 >= 64 ? ~0ULL : (1ULL << (w - k * 64)) - 1;
            auto limb = [&](const Val& r, int f) -> uint64_t {
                if (!k) return f == 0 ? r.v : f == 1 ? r.x : r.z;
                if ((size_t)(k - 1) >= r.hi.size()) return 0;
                const auto& h = r.hi[(size_t)(k - 1)];
                return f == 0 ? h.v : f == 1 ? h.x : h.z;
            };
            for (int f = 0; f < 3; f++) if ((limb(p, f) & m) != (limb(q, f) & m)) return false;
        }
        return true;
    };
    why = 11;
    for (size_t a = 0; a < ns; a++)
        if (cand[a] >= 0 && !bad[a] && !same(S.sigs[a].val, S.sigs[(size_t)srcOf[(size_t)cand[a]]].val, S.sigs[a].w)) bad[a] = (char)why;
    // A source an initial block writes at time 0, before its first wait (a
    // testbench's reset set as the simulation starts): through the copy, a
    // reader that starts later (an always @* armed after the initial) still
    // sees the change a delta later, as the interpreter has it (OpenPiton's
    // sys_rst_n); read directly it would not. Such copies stay. A write
    // after a delay is left alone: keeping that copy would put the reset a
    // delta behind the clock copies around it.
    {
        std::vector<char> initW(ns, 0);
        for (auto& lp : lowered.procs) {
            if (lp.kind != "Initial") continue;
            const auto& code = lp.prog.code;
            for (size_t pc = 0; pc < code.size(); pc++) {
                const Instr& in = code[pc];
                if (in.k == IK::Assign || in.k == IK::Nba) { if (in.sig >= 0 && (size_t)in.sig < ns) initW[(size_t)in.sig] = 1; }
                else if (!((in.k == IK::Jmp || in.k == IK::JmpIfNot) && in.target > (int)pc) && in.k != IK::Display) break;
            }
        }
        why = 12;
        for (size_t a = 0; a < ns; a++)
            if (cand[a] >= 0 && !bad[a] && initW[(size_t)srcOf[(size_t)cand[a]]]) bad[a] = (char)why;
    }
    std::vector<int> alias(ns, -1);
    for (size_t a = 0; a < ns; a++)
        if (cand[a] >= 0 && !bad[a] && !gateOut[(size_t)srcOf[(size_t)cand[a]]]) alias[a] = srcOf[(size_t)cand[a]];
    auto root = [&](int a) {
        int r = a;
        for (size_t n = 0; alias[(size_t)r] >= 0; n++) { r = alias[(size_t)r]; if (n > ns) return -1; }   // a loop of copies
        return r;
    };
    {
        std::vector<char> loop(ns, 0);   // found first, so that clearing one does not leave the others a root
        for (size_t a = 0; a < ns; a++) if (alias[a] >= 0 && root((int)a) < 0) loop[a] = 1;
        for (size_t a = 0; a < ns; a++) if (loop[a]) alias[a] = -1;
    }
    std::vector<int> rootOf(ns, -1);
    size_t n = 0;
    for (size_t a = 0; a < ns; a++) if (alias[a] >= 0) { rootOf[a] = root((int)a); n++; S.addMirror((int)a, rootOf[a]); }
    if (dbg) {
        static const char* whyName[] = {"", "virtual interface", "net kind", "switch or net delay", "read other than whole", "array element", "named by a statement",
                                        "written elsewhere", "container", "$dumpvars", "two copies into it",
                                        "starts other than its source", "source written by an initial block at time 0"};
        size_t by[13] = {};
        for (size_t a = 0; a < ns; a++) if (cand[a] >= 0 && bad[a] > 0 && bad[a] < 13) by[(size_t)bad[a]]++;
        for (int k = 1; k < 13; k++) if (by[k]) std::cerr << "wire substitution: " << by[k] << " kept: " << whyName[k] << "\n";
    }
    if (dbg) std::cerr << "wire substitution: " << n << " of " << std::count_if(cand.begin(), cand.end(), [](int c) { return c >= 0; }) << " copies\n";
    if (!n) return;
    std::unordered_set<const Expr*> done;
    std::function<void(const E&)> rw = [&](const E& e) {
        if (!e || !done.insert(e.get()).second) return;
        if (e->op == Op::Ref && e->sig >= 0 && (size_t)e->sig < ns && rootOf[(size_t)e->sig] >= 0) e->sig = rootOf[(size_t)e->sig];
        rw(e->at);
        for (auto& k : e->kids) rw(k);
    };
    auto rwSig = [&](int& s) { if (s >= 0 && (size_t)s < ns && rootOf[(size_t)s] >= 0) s = rootOf[(size_t)s]; };
    std::unordered_set<const Prog*> seen2;
    std::function<void(Prog&)> fix = [&](Prog& p) {
        for (auto& in : p.code) {
            if (in.k == IK::WaitEdge) {
                rwSig(in.sig);
                for (auto& [s, ed] : in.events) rwSig(s);
                // a and b in one list: one event
                std::sort(in.events.begin(), in.events.end());
                in.events.erase(std::unique(in.events.begin(), in.events.end()), in.events.end());
                // Down to one: the single-event form (sig, edge), which is
                // what readers of a one-event wait look at.
                if (in.events.size() == 1) { in.sig = in.events[0].first; in.edge = in.events[0].second; in.events.clear(); }
            }
            rw(in.e); rw(in.bidx); rw(in.de); rw(in.fd);
            for (auto& x : in.args) rw(x);
            for (auto& x : in.aidx) rw(x);
            for (auto& x : in.dlyE) rw(x);
            for (auto& [slot, x] : in.init) rw(x);
            if (in.callee && seen2.insert(in.callee).second) fix(const_cast<Prog&>(*in.callee));
            for (auto* b : in.branches) if (b && seen2.insert(b).second) fix(const_cast<Prog&>(*b));
        }
    };
    std::vector<LoweredProc> keep;
    keep.reserve(lowered.procs.size());
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        if (own[i] && rootOf[(size_t)own[i]->sig] >= 0) continue;
        keep.push_back(std::move(lowered.procs[i]));
    }
    lowered.procs = std::move(keep);
    for (auto& lp : lowered.procs) fix(lp.prog);
    for (auto& lp : lowered.finals) fix(lp.prog);
    for (auto& sp : lowered.subs) if (sp && seen2.insert(sp.get()).second) fix(*sp);
}

static Plan plan(const LowerResult& lowered, bool staticComb, bool staticSeq) {
    size_t n = lowered.procs.size();
    Plan p;
    p.rank.assign(n, -1);
    p.level.assign(n, 0);
    p.ins.assign(n, {});
    p.body.assign(n, 0);
    p.outs.assign(n, {});
    p.seq.assign(n, 0);
    p.ev.assign(n, {});
    if (staticComb) {
        std::vector<CombShape> shapes;
        std::vector<size_t> procOf;
        for (size_t i = 0; i < n; i++) {
            CombShape c;
            if (lowered.procs[i].program < 0 && !lowered.procs[i].reactive && !upfPinned(lowered.procs[i].prog) && combShape(lowered.procs[i].prog, c)) { shapes.push_back(c); procOf.push_back(i); }
        }
        std::vector<int> lv;
        // MSIM_WHYCYCLE=1: the blocks that feed each other (they keep the
        // design out of the partitions and the cycle domain).
        std::vector<int> cyc;
        g_combCycles = &cyc;
        std::vector<size_t> order = combSchedule(shapes, &lv, &p.cyclic);
        g_combCycles = nullptr;
        p.onCycle.assign(n, 0);
        for (size_t a = 0; a < cyc.size(); a++)
            if (cyc[a] >= 0) p.onCycle[procOf[a]] = 1;
        static const bool why = std::getenv("MSIM_WHYCYCLE") != nullptr;
        for (size_t a = 0; why && a < cyc.size(); a++) {
            if (cyc[a] < 0) continue;
            std::string o, in;
            for (int x : shapes[a].outs) o += S.sigs[x].name + " ";
            for (int x : shapes[a].ins) in += S.sigs[x].name + " ";
            std::cerr << "cycle " << cyc[a] << ": " << lowered.procs[procOf[a]].kind << " writes " << o << "| reads " << in << "\n";
        }
        // MSIM_WHYLOOP=1: for each cycle, one shortest loop through its
        // blocks, with the signal bits that close each step (a loop that is
        // not one bit by bit is a false loop of whole-signal granularity).
        static const bool whyLoop = std::getenv("MSIM_WHYLOOP") != nullptr;
        if (whyLoop) {
            std::map<int, std::vector<size_t>> comps;
            for (size_t a = 0; a < cyc.size(); a++) if (cyc[a] >= 0) comps[cyc[a]].push_back(a);
            auto bits = [](int lo, int hi) { return lo < 0 ? std::string("[*]") : "[" + std::to_string(hi) + ":" + std::to_string(lo) + "]"; };
            for (auto& [id, mem] : comps) {
                std::set<size_t> in(mem.begin(), mem.end());
                std::unordered_map<int, std::vector<size_t>> readers;   // signal -> members reading it
                for (size_t b : mem) {
                    std::set<int> seen;
                    for (auto& r : shapes[b].rbits) if (seen.insert(r.sig).second) readers[r.sig].push_back(b);
                    for (int x : shapes[b].ins) if (seen.insert(x).second) readers[x].push_back(b);
                }
                // Edge a -> b through o, with the bits a writes and b reads.
                auto step = [&](size_t a, auto&& f) {
                    for (int o : shapes[a].outs) {
                        auto it = readers.find(o);
                        if (it == readers.end()) continue;
                        for (size_t b : it->second) {
                            bool hit = false, anyR = false;
                            std::string wb, rb;
                            for (auto& r : shapes[b].rbits) {
                                if (r.sig != o) continue;
                                anyR = true;
                                for (auto& w : shapes[a].wbits)
                                    if (w.sig == o && (w.lo < 0 || r.lo < 0 || (w.lo <= r.hi && r.lo <= w.hi))) { hit = true; wb = bits(w.lo, w.hi); rb = bits(r.lo, r.hi); }
                            }
                            if (!anyR) { hit = true; wb = "[?]"; rb = "(waits/calls)"; }
                            if (hit) f(b, o, wb, rb);
                        }
                    }
                };
                // BFS from the first member back to it.
                const size_t s0 = mem[0];
                std::map<size_t, std::tuple<size_t, int, std::string, std::string>> prev;
                std::deque<size_t> q{s0};
                bool found = false;
                while (!q.empty() && !found) {
                    size_t a = q.front(); q.pop_front();
                    step(a, [&](size_t b, int o, const std::string& wb, const std::string& rb) {
                        if (found || prev.count(b)) return;
                        prev[b] = {a, o, wb, rb};
                        if (b == s0) found = true; else q.push_back(b);
                    });
                }
                std::cerr << "loop " << id << " (" << mem.size() << " blocks):" << (found ? "" : " no path back") << "\n";
                if (!found) continue;
                std::vector<std::string> lines;
                size_t at = s0;
                do {
                    auto& [a, o, wb, rb] = prev[at];
                    lines.push_back("  " + lowered.procs[procOf[a]].kind + " writes " + S.sigs[o].name + wb + " -> read as " + rb + " by " + lowered.procs[procOf[at]].kind);
                    at = a;
                } while (at != s0 && lines.size() < 200);
                for (auto it = lines.rbegin(); it != lines.rend(); ++it) std::cerr << *it << "\n";
            }
        }
        for (size_t r = 0; r < order.size(); r++) {
            size_t i = procOf[order[r]];
            p.rank[i] = (int)r;
            p.level[i] = lv[r];
            p.ins[i] = shapes[order[r]].ins;
            p.body[i] = shapes[order[r]].body;
            p.outs[i] = shapes[order[r]].outs;
        }
    }
    if (staticSeq)
        for (size_t i = 0; i < n; i++)
            if (p.rank[i] < 0 && lowered.procs[i].program < 0 && !lowered.procs[i].reactive && !upfPinned(lowered.procs[i].prog) && seqShape(lowered.procs[i].prog, p.ev[i])) p.seq[i] = 1;
    // MSIM_WHYCORO=1: the processes left as coroutines, with the kinds of
    // instruction that are neither an assign nor a jump.
    if (std::getenv("MSIM_WHYCORO"))
        for (size_t i = 0; i < n; i++) {
            if (p.rank[i] >= 0 || p.seq[i]) continue;
            const Prog& q = lowered.procs[i].prog;
            std::string w;
            int waits = 0, blk = 0, nba = 0, arr = 0, back = 0;
            std::set<int> ks;
            for (size_t pc = 0; pc < q.code.size(); pc++) {
                const Instr& x = q.code[pc];
                if (x.k == IK::WaitEdge) waits++;
                else if (x.k == IK::Assign) { blk++; if (x.arr || !x.aidx.empty() || x.bidx) arr++;
                    if (x.sig >= 0 && (size_t)x.sig < S.sigs.size()) w += " blk(" + S.sigs[(size_t)x.sig].name + ")";
                    if (x.arr) w += " arrW(" + S.sigs[x.arr->base].name + " n=" + std::to_string(x.arr->count) + ")";
                    else if (x.bidx) w += " bidx(" + S.sigs[x.sig].name + ")";
                    if (x.dyn >= 0) w += " dyn"; if (x.de || x.delay || !x.dly.empty()) w += " dly"; }
                else if (x.k == IK::Assert) w += " assert.join" + std::to_string(x.join);
                else if (x.k == IK::Call) w += " call(n=" + std::to_string(x.callee ? x.callee->code.size() : 0) + ")";
                else if (x.k == IK::Nba) { nba++; if (x.arr || !x.aidx.empty() || x.bidx) arr++; }
                else if (x.k == IK::Jmp || x.k == IK::JmpIfNot) { if (x.target <= pc && !(x.k == IK::Jmp && pc + 1 == q.code.size())) back++; }
                else ks.insert((int)x.k);
            }
            for (int k : ks) w += " ik" + std::to_string(k);
            std::cerr << "coro " << lowered.procs[i].kind << " n=" << q.code.size() << " waits=" << waits << " blk=" << blk << " nba=" << nba
                      << " arr=" << arr << " back=" << back << " roots=" << q.roots.size() << w << " : " << (q.code.size() > 2 && q.code[q.code.size() - 2].k == IK::WaitEdge ? S.sigs[q.code[q.code.size() - 2].sig].name : std::string("?")) << "\n";
        }
    return p;
}

// Inputs to Sim::buildPartitions, by rank, and every fixed NBA target.
static void partitionInputs(const LowerResult& lowered, const Plan& pl, std::vector<std::vector<int>>& outs,
                            std::vector<std::vector<int>>& ins, std::vector<int>& targets) {
    for (size_t i = 0; i < pl.rank.size(); i++) {
        if (pl.rank[i] < 0) continue;
        if ((size_t)pl.rank[i] >= outs.size()) { outs.resize(pl.rank[i] + 1); ins.resize(pl.rank[i] + 1); }
        outs[pl.rank[i]] = pl.outs[i];
        ins[pl.rank[i]] = pl.ins[i];
    }
    for (size_t i = 0; i < pl.seq.size(); i++)
        if (pl.seq[i]) seqTargets(lowered.procs[i].prog, targets);
}

// -compile: generate, build and run. Returns the exit status, or -1 when the
// design needs the interpreter.
// simv -cov: the counters of each compiled instruction (hits, then taken
// jumps) and the toggle masks per signal, read back into the instructions and
// S so writeCoverage() writes the same database as an interpreted run.
static bool readCompiledCov(const std::string& path, const std::vector<std::pair<const Prog*, size_t>>& slots) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    auto rd = [&](void* p, size_t n) { return std::fread(p, 8, n, f) == n; };
    uint64_t n = 0, ns = 0;
    bool ok = rd(&n, 1) && n >= 2 * slots.size();
    std::vector<uint64_t> cv(ok ? n : 0);
    ok = ok && rd(cv.data(), n) && rd(&ns, 1) && ns == S.sigs.size();
    for (size_t k = 0; ok && k < slots.size(); k++) {
        Instr& in = const_cast<Instr&>(slots[k].first->code[slots[k].second]);
        in.hits += cv[2 * k];
        in.taken += cv[2 * k + 1];
    }
    if (ok) { S.togRise.assign(ns, {}); S.togFall.assign(ns, {}); }
    for (size_t s = 0; ok && s < ns; s++) {
        uint64_t w = 0;
        ok = rd(&w, 1) && w <= ((uint64_t)S.sigs[s].w + 63) / 64;
        if (!ok) break;
        S.togRise[s].resize(w);
        S.togFall[s].resize(w);
        ok = rd(S.togRise[s].data(), w) && rd(S.togFall[s].data(), w);
    }
    // condition counters, then per FSM its states and transitions
    uint64_t nc = 0, nfsm = 0;
    ok = ok && rd(&nc, 1) && nc == g_condHits.size();
    for (size_t k = 0; ok && k < nc; k++) {
        uint64_t c = 0;
        ok = rd(&c, 1);
        g_condHits[k] += c;
    }
    ok = ok && rd(&nfsm, 1) && nfsm == S.fsmSigs.size();
    for (size_t k = 0; ok && k < nfsm; k++) {
        uint64_t a = 0, b = 0, r[3];
        ok = rd(&a, 1);
        for (uint64_t j = 0; ok && j < a; j++)
            if ((ok = rd(r, 2))) S.fsmSeen[k][r[0]] += r[1];
        ok = ok && rd(&b, 1);
        for (uint64_t j = 0; ok && j < b; j++)
            if ((ok = rd(r, 3))) S.fsmTrans[k][{r[0], r[1]}] += r[2];
    }
    std::fclose(f);
    return ok;
}

static int g_cfiles = 0;   // -cfiles: 0 = automatic
// msim -compile: the kernel (minisim.cpp and what it includes) compiled
// once into an object that every simv links. A generated file defines
// MINISIM_CLIENT and only declares the kernel's large functions (MSIM_KDEF),
// so a design's C++ build no longer compiles them again: a small design
// went from 21 s to 8 s. The object is kept in $MSIM_KCACHE (default
// $XDG_CACHE_HOME/msim or ~/.cache/msim), one per compiler, flags and
// kernel sources; parallel builds wait on its lock. Empty on failure.
// MSIM_NOKOBJ=1 compiles the kernel into the design as before.
static bool useKernelObject() { return !std::getenv("MSIM_NOKOBJ"); }
// -pgo-gen / -pgo-use: profile-guided optimization of the design's C++.
// -pgo-gen builds a simv that writes gcc profiles into <dir>/pgo when it
// runs; -pgo-use rebuilds with them, so gcc lays out the hot paths of the
// generated code together (Ibex: a third fewer instruction cache misses).
// The kernel object is shared between builds and is not instrumented.
static int& pgoMode() { static int m = 0; return m; }   // 1 gen, 2 use
static std::string pgoFlags(const std::string& dir, bool link) {
    if (!pgoMode()) return "";
    std::error_code ec;
    std::string d = std::filesystem::absolute(dir + "/pgo", ec).string();
    if (pgoMode() == 1) return link ? " -fprofile-generate" : " -fprofile-generate=" + shq(d) + " -fprofile-update=single";
    if (link) return "";
    return " -fprofile-use=" + shq(d) + " -fprofile-partial-training -Wno-missing-profile -Wno-coverage-mismatch";
}
// msim -compile mixed mode: the loaded library's setup (runCompiled returns -2).
static int (*g_mixSetup)() = nullptr;
// A feature only msim's runtime has (VPI, programs, SDF, ...): -compile builds
// the mixed-mode library, not a simv (runCompiled).
static const char* g_mixForce = nullptr;
static bool mixAllowed() { return !g_cov && !g_upf && !std::getenv("MSIM_NOMIX"); }
static bool needMix(const char* what) {
    if (!mixAllowed()) return false;
    if (!g_mixForce) g_mixForce = what;
    return true;
}
// This process's resident memory in GB (Linux /proc).
static double rssGB() {
    std::ifstream f("/proc/self/status");
    for (std::string k; f >> k;)
        if (k == "VmRSS:") { long kb = 0; f >> kb; return kb / 1048576.0; }
    return 0;
}
// From this size msim -compile hands the C++ build to a fresh msim (runPlan).
static constexpr double kExecGB = 2.0;
// msim has work after simv ends (-saif, -result): it does not hand over.
static bool g_workAfterRun = false;
// The C++ compiles of a split build, each on its own core. The compiler
// takes about 0.6 GB per MB of a large generated file: four of them at once
// ran a 16 GB machine out of memory (16 Ibex cores). Jobs start while their
// estimates fit in the memory free now; one always runs.
static bool runJobs(const std::vector<std::string>& jobs, const std::vector<double>& jobMB) {
    double budget = 0;
    {
        std::ifstream mi("/proc/meminfo");
        std::string k;
        double kb;
        std::string unit;
        while (mi >> k >> kb >> unit)
            if (k == "MemAvailable:") { budget = kb / 1024 * 0.85; break; }
    }
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    std::vector<std::thread> pool;
    std::mutex memMu;
    std::condition_variable memCv;
    double inUse = 0;
    int running = 0;
    auto worker = [&] {
        for (size_t j; (j = next++) < jobs.size();) {
            {
                std::unique_lock<std::mutex> lk(memMu);
                memCv.wait(lk, [&] { return budget <= 0 || running == 0 || inUse + jobMB[j] <= budget; });
                inUse += jobMB[j];
                running++;
            }
            if (std::system(jobs[j].c_str()) != 0) { failed = true; std::cerr << "msim: -compile: C++ build failed: " << jobs[j] << "\n"; }
            {
                std::lock_guard<std::mutex> lk(memMu);
                inUse -= jobMB[j];
                running--;
            }
            memCv.notify_all();
        }
    };
    for (int t = 0; t < std::min<int>(maxThreads(), (int)jobs.size()); t++) {
        try { pool.emplace_back(worker); }
        catch (const std::system_error&) { break; }   // a loaded machine refused a thread
    }
    if (pool.empty()) worker();
    for (auto& t : pool) t.join();
    return !failed;
}
// msim -compile-plan <file>: the end of a large msim -compile in a fresh
// process (runCompiled wrote the plan, then ran this): compile, link,
// record the build, run simv.
static std::string kernelObject(const std::string& cc, const std::string& cflags, const std::string& inc, const std::string& dir);
static int runPlan(const char* path) {
    std::ifstream f(path);
    std::map<std::string, std::string> kv;
    std::vector<std::string> jobs;
    std::vector<double> jobMB;
    for (std::string ln; std::getline(f, ln);) {
        size_t tab = ln.find('\t');
        if (tab == std::string::npos) continue;
        std::string k = ln.substr(0, tab), v = ln.substr(tab + 1);
        if (k == "J") {
            size_t t2 = v.find('\t');
            jobMB.push_back(std::atof(v.substr(0, t2).c_str()));
            jobs.push_back(v.substr(t2 + 1));
        } else kv[k] = v;
    }
    if (!f.eof() || kv["EXE"].empty()) { std::cerr << "msim: cannot read " << path << "\n"; return 1; }
    const std::string dir = kv["DIR"], exe = kv["EXE"];
    std::string kobj = kv["KOBJ"];
    std::error_code ec;
    if (kv.count("KFLAGS")) {   // the kernel object, left to this process (runCompiled)
        kobj = kernelObject(kv["KCC"], kv["KFLAGS"], kv["KINC"], dir);
        if (kobj.empty()) return 1;
    }
    if (!kv["G"].empty() && std::system(kv["G"].c_str()) != 0) std::filesystem::remove(kv["GCH"], ec);
    if (!runJobs(jobs, jobMB)) return 1;
    phaseMark("C++ compile");
    std::string link = kv["LINK"];
    if (!kobj.empty()) link += " " + shq(kobj);
    link += kv["FSTL"] + " -o " + shq(exe);
    if (std::system(link.c_str()) != 0) { std::cerr << "msim: -compile: link failed: " << link << "\n"; return 1; }
    std::ofstream(dir + "/simv.kobj") << kobj;
    std::filesystem::rename(dir + "/simv.stamp.next", dir + "/simv.stamp", ec);
    std::filesystem::remove(path, ec);
    phaseMark("simv built");
    if (int fd = std::atoi(kv["LOCK"].c_str()); fd > 2) ::close(fd);   // the build lock (runCompiled)
    std::cout.flush();
    int st = std::system(kv["RUN"].c_str());
    if (st == -1) return 1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}
static std::string kernelObject(const std::string& cc, const std::string& cflags, const std::string& inc, const std::string& dir) {
    uint64_t h = 1469598103934665603ULL;
    auto mix = [&](const std::string& t) { for (unsigned char c : t) { h ^= c; h *= 1099511628211ULL; } h ^= 0xff; h *= 1099511628211ULL; };
    mix(cc);
    mix(cflags);
    std::error_code ec;
    std::vector<std::string> srcs;
    for (auto it = std::filesystem::recursive_directory_iterator(inc, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::string e = it->path().extension().string();
        if (e == ".hpp" || e == ".inc" || e == ".h" || e == ".cpp" || e == ".c") srcs.push_back(it->path().string());
    }
    std::sort(srcs.begin(), srcs.end());
    for (auto& f : srcs) {
        auto t = std::filesystem::last_write_time(f, ec);
        mix(f + " " + std::to_string(std::filesystem::file_size(f, ec)) + " " + std::to_string((long long)t.time_since_epoch().count()));
    }
    std::string cache;
    if (const char* k = std::getenv("MSIM_KCACHE"); k && *k) cache = k;
    else if (const char* x = std::getenv("XDG_CACHE_HOME"); x && *x) cache = std::string(x) + "/msim";
    else if (const char* home = std::getenv("HOME"); home && *home) cache = std::string(home) + "/.cache/msim";
    std::filesystem::create_directories(cache, ec);
    if (cache.empty() || ec) { cache = dir; ec.clear(); }
    char hx[17];
    std::snprintf(hx, sizeof hx, "%016llx", (unsigned long long)h);
    std::string obj = cache + "/kernel-" + hx + ".o";
    if (std::filesystem::exists(obj, ec)) return obj;
    int fd = ::open((obj + ".lock").c_str(), O_CREAT | O_RDWR, 0644);
    if (fd >= 0) ::flock(fd, LOCK_EX);
    struct Unlock { int fd; ~Unlock() { if (fd >= 0) ::close(fd); } } unlock{fd};
    if (std::filesystem::exists(obj, ec)) return obj;   // built while this one waited
    std::string src = cache + "/kernel-" + hx + ".cpp", tmp = obj + ".tmp" + std::to_string(::getpid());
    {
        std::ofstream f(src);
        f << "// The msim -compile kernel object (msim.cpp kernelObject).\n"
             "#define MINISIM_NO_MAIN\n#define MINISIM_KERNEL_TU\n#include \"minisim.cpp\"\n";
        if (!f) return "";
    }
    std::string cmd = shq(cc) + cflags + " -c " + shq(src) + " -o " + shq(tmp);
    if (std::system(cmd.c_str()) != 0) {
        std::cerr << "msim: -compile: kernel build failed: " << cmd << "\n";
        std::filesystem::remove(tmp, ec);
        return "";
    }
    std::filesystem::rename(tmp, obj, ec);
    if (ec) return "";
    return obj;
}

// A one-bit port connection that passes on a weak strength (23.3.3.7):
// msimMain makes it a switch when its source can be weak. Same test.
static bool weakPorts(const LowerResult& lowered) {
    if (lowered.portStr.empty()) return false;
    std::vector<char> weak(S.sigs.size(), 0);
    for (auto& [s, k] : lowered.netKinds) if (k != NR_WIRE) weak[(size_t)s] = 1;
    for (auto& m : lowered.mos) weak[(size_t)m.out] = 1;
    for (auto& t : lowered.trans) weak[(size_t)t.a] = weak[(size_t)t.b] = 1;
    for (auto& lp : lowered.procs)
        for (auto& i : lp.prog.code)
            if (i.drv >= 0 && i.sig >= 0 && (i.s0 != STR_STRONG || i.s1 != STR_STRONG)) weak[(size_t)i.sig] = 1;
    for (auto& m : lowered.portStr) if (weak[(size_t)m.src]) return true;
    return false;
}
// Is the C++ compiler gcc (precompiled headers found next to the header)?
static bool isGcc(const std::string& cc) {
    static std::map<std::string, bool> known;
    if (auto it = known.find(cc); it != known.end()) return it->second;
    std::string out;
    if (FILE* p = popen((shq(cc) + " --version 2>/dev/null").c_str(), "r")) {
        char b[256];
        while (std::fgets(b, sizeof b, p)) out += b;
        pclose(p);
    }
    return known[cc] = out.find("clang") == std::string::npos && out.find("Free Software Foundation") != std::string::npos;
}

// msim -compile: the registers that only NBAs of one clocked process write,
// at most one of them on each run of it (OpenTitan's `if (!rst_ni) q <= '0;
// else q <= d;`): CodegenSig::soleNba. Its clocked function then leaves an
// NBA out when it would not change the value (Sim::nbaKeep): nothing else can
// queue a different value for the register or change it before the NBA
// region. Every process, final block and subroutine is looked at (a fork
// branch, an action block and a DPI-C export are subroutines too); anything
// else that may write a signal (VPI, -upf, timing check notifiers,
// std::randomize) turns it off. MSIM_NONBASKIP=1: off.
static void soleNbaTargets(const LowerResult& lowered, std::vector<CodegenSig>& sigs) {
    if (std::getenv("MSIM_NONBASKIP") || vpi::st().active || upfrt::rt().on || (timingChecksOn() && !timingChecks().empty())) return;
    const size_t n = sigs.size();
    std::vector<char> bad(n, 0);
    std::vector<const Prog*> owner(n, nullptr);
    std::vector<uint32_t> first(n, 0);
    std::unordered_map<int, std::vector<size_t>> more;   // a register with 2+ NBAs: their pcs
    auto mark = [&](int s) {
        if (s >= 0 && (size_t)s < n) bad[(size_t)s] = 1;
    };
    auto markArr = [&](const ArrShape* a) {
        if (a)
            for (int e = 0; e < a->count; e++) mark(a->base + e);
    };
    bool off = false;
    auto scan = [&](const Prog& p) {
        for (size_t pc = 0; pc < p.code.size(); pc++) {
            const Instr& i = p.code[pc];
            markArr(i.arr.get());
            for (auto& a : i.dact) markArr(a.arr.get());   // a DPI-C call's array actuals
            mark(i.dres);
            mark(i.dkey);
            mark(i.dyn);
            if (i.k == IK::Vpi || (i.k == IK::Randomize && (!i.e || (i.rc && i.rc->objTmp >= 0)))) off = true;
            switch (i.k) {   // `sig` is not a write target in these
                case IK::WaitEdge: case IK::Disable: case IK::Assert: case IK::CycleWait: case IK::Dump:
                case IK::AssertCtl: case IK::Jmp: case IK::JmpIfNot: case IK::Display: case IK::Strobe:
                case IK::Monitor: case IK::Finish: case IK::Exit: case IK::Ret: case IK::Call: case IK::Fork:
                case IK::WaitFork: case IK::DisableFork: case IK::WaitDelay:
                    continue;
                default: break;
            }
            const int s = i.sig;
            if (s < 0 || (size_t)s >= n) continue;
            // A constant part select counts too (q[3:0] <= d, one bit of a
            // register per statement): NBAs on one path must then write
            // disjoint bits (below).
            const bool plain = i.k == IK::Nba && (i.hi < 0 || (i.lo >= 0 && i.hi >= i.lo)) && !i.arr && !i.bidx && i.aidx.empty() &&
                               i.drv < 0 && i.dyn < 0 && !i.nbaLater;
            if (!plain || (owner[(size_t)s] && owner[(size_t)s] != &p)) { bad[(size_t)s] = 1; continue; }
            if (!owner[(size_t)s]) { owner[(size_t)s] = &p; first[(size_t)s] = (uint32_t)pc; continue; }
            auto& v = more[s];
            if (v.empty()) v.push_back(first[(size_t)s]);
            v.push_back(pc);
        }
    };
    for (auto& p : lowered.procs) scan(p.prog);
    for (auto& p : lowered.finals) scan(p.prog);
    for (auto& p : lowered.subs) scan(*p);
    for (auto& f : lowered.dpi) {   // C writes output arguments and results
        mark(f->retSig);
        for (auto& a : f->args) {
            mark(a.sig);
            markArr(a.sarr.get());
        }
    }
    if (off) return;
    // Several NBAs to one register: none may follow another on a path through
    // the process body (code[1 .. size-2] of a clocked process, as codegen
    // emitSeq has it; it must jump forward only).
    std::vector<char> seen;
    for (auto& [s, pcs] : more) {
        if (bad[(size_t)s]) continue;
        const Prog& p = *owner[(size_t)s];
        const size_t end = p.code.size() ? p.code.size() - 1 : 0;
        for (size_t a : pcs) {
            if (a < 1 || a >= end) { bad[(size_t)s] = 1; break; }
            seen.assign(end + 1, 0);
            std::vector<size_t> st{a};
            seen[a] = 1;
            while (!st.empty() && !bad[(size_t)s]) {
                size_t pc = st.back();
                st.pop_back();
                const Instr& i = p.code[pc];
                size_t nx[3];
                int k = 0;
                if (i.k == IK::Jmp) nx[k++] = i.target;
                else if (i.k == IK::JmpIfNot) {
                    nx[k++] = pc + 1, nx[k++] = i.target;
                    if (i.xt != Instr::NOX) nx[k++] = i.xt;
                } else if (i.k != IK::Ret && i.k != IK::Finish && i.k != IK::Exit) nx[k++] = pc + 1;
                for (int q = 0; q < k; q++) {
                    size_t t = nx[q];
                    if (t >= end) continue;   // the end of the body
                    if (t <= pc) { bad[(size_t)s] = 1; break; }   // a jump back
                    if (seen[t]) continue;
                    seen[t] = 1;
                    st.push_back(t);
                }
            }
            // One after another on a path: only into disjoint bits (an
            // update left out cannot then be overridden by an earlier one).
            const Instr& ia = p.code[a];
            for (size_t b : pcs) {
                if (b == a || b >= seen.size() || !seen[b]) continue;
                const Instr& ib = p.code[b];
                if (ia.hi < 0 || ib.hi < 0 || !(ia.hi < ib.lo || ib.hi < ia.lo)) bad[(size_t)s] = 1;
            }
            if (bad[(size_t)s]) break;
        }
    }
    size_t k = 0;
    for (size_t s = 0; s < n; s++)
        if (owner[s] && !bad[s] && !sigs[s].net && sigs[s].drivers == 0 && sigs[s].mirror < 0) sigs[s].soleNba = true, k++;
    if (std::getenv("MSIM_WHYCONST")) std::fprintf(stderr, "sole NBA targets: %zu registers\n", k);
}

// The temporaries of one process each: signals the lowerer made for an
// inlined function's automatic variables ("_tf..."), hidden from waveforms
// and VPI, that no other process, final block or wait touches. A write to
// one is a store (Sim::poke): no other process can see the change, so the
// change event (Sim::set, wakeOn) is work for nothing. prim_keccak's
// theta() wrote its 1600-bit result bit by bit through Sim::set: 7% of an
// OpenTitan run. MSIM_NOQUIETTMP=1: off.
static void quietTemps(const LowerResult& lowered, std::vector<CodegenSig>& sigs) {
    if (std::getenv("MSIM_NOQUIETTMP")) return;
    const size_t ns = S.sigs.size();
    std::vector<int> owner(ns, -1);   // the process, -1 none, -2 several or other
    auto touch = [&](int s, int who) {
        if (s < 0 || (size_t)s >= ns) return;
        int& o = owner[(size_t)s];
        o = (o == -1 || o == who) ? who : -2;
    };
    std::vector<char> waited(ns, 0);
    auto scan = [&](const Prog& top, int who) {
        std::vector<const Prog*> seen, todo{&top};
        while (!todo.empty()) {
            const Prog* p = todo.back(); todo.pop_back();
            if (std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
            seen.push_back(p);
            for (const Instr& i : p->code) {
                touch(i.sig, i.k == IK::Dump ? -2 : who);
                for (auto& [sg, ed] : i.events) { touch(sg, -2); if (sg >= 0 && (size_t)sg < ns) waited[(size_t)sg] = 1; }
                if (i.k == IK::WaitEdge && i.sig >= 0 && (size_t)i.sig < ns) waited[(size_t)i.sig] = 1;
                if (i.arr) for (int k = 0; k < i.arr->count; k++) touch(i.arr->base + k, -2);
                if (i.k == IK::Call && i.callee) todo.push_back(i.callee);
                for (const Prog* b : i.branches) todo.push_back(b);
            }
            std::vector<int> rd;
            std::vector<const Prog*> seen2;
            collectProgRefs(*p, rd, seen2);
            for (int r : rd) touch(r, who);
        }
    };
    for (size_t pi = 0; pi < lowered.procs.size(); pi++) scan(lowered.procs[pi].prog, (int)pi);
    for (auto& f : lowered.finals) scan(f.prog, -2);
    for (auto& sp : lowered.subs) if (sp) scan(*sp, -2);
    size_t k = 0;
    for (size_t s = 0; s < ns && s < sigs.size(); s++) {
        const Sig& g = S.sigs[s];
        if (owner[s] < 0 || waited[s] || g.net || !g.drv.empty() || g.name.rfind("_tf", 0) != 0) continue;
        sigs[s].quiet = true;
        k++;
    }
    if (std::getenv("MSIM_WHYQUIET")) std::fprintf(stderr, "quiet temporaries: %zu signals\n", k);
}

// The nets msim's net-init step set to x (main): -compile starts them so too.
static std::set<int>& netXInit() { static std::set<int> s; return s; }
static int runCompiled(const LowerResult& lowered, const std::string& dir, const std::string& cc,
                       std::string opt, const std::optional<std::string>& vcdPath, uint64_t maxTime,
                       const Plan& pl, int threads, bool staticPart, bool twoState, bool cycle,
                       uint64_t seed, const std::string& covPath) {
    // -upf: the power-aware runtime runs in simv too (codegen.hpp Codegen::upf);
    // the runtime sees every signal, so no private ones.
    const bool upf = upfrt::rt().on;
    const bool optAuto = opt.empty();
    if (optAuto) opt = "-O2";
    std::vector<CodegenSig> sigs;
    for (auto& g : S.sigs) {
        sigs.push_back({g.name, g.w, g.net, (int)g.drv.size()});
        const uint64_t all = g.w >= 64 ? ~0ULL : (1ULL << g.w) - 1;
        if (g.w <= 64 && !g.net && !g.val.real && !g.val.str && (g.val.x & all) != all) {
            auto& c = sigs.back();
            c.init = true;
            c.v = g.val.v;
            c.x = g.val.x;
            c.z = g.val.z;
        } else if (!g.net && g.val.str && !g.val.x && !v_str(g.val).empty()) {
            sigs.back().strInit = true;
            sigs.back().strText = v_str(g.val);
        } else if (g.w > 64 && !g.net && !g.val.real && !g.val.str && !g.val.v && !g.val.x && !g.val.z) {
            bool z = true;
            for (auto& h : g.val.hi) z &= !h.v && !h.x && !h.z;
            sigs.back().zeroWide = z;
        }
    }
    for (int s : netXInit()) {
        auto& g = S.sigs[(size_t)s];
        auto& c = sigs[(size_t)s];
        c.netInit.push_back({-1, g.val});
        for (size_t k = 0; k < g.drv.size(); k++)
            if (!(g.drv[k].v == allz(g.w))) c.netInit.push_back({(int)k, g.drv[k].v});
    }
    for (size_t b = 0; b < S.mirrors.size(); b++)
        for (int a : S.mirrors[b]) sigs[(size_t)a].mirror = (int)b;
    soleNbaTargets(lowered, sigs);
    if (!upf && !vcdPath && !g_cov && !vpi::st().active && !Lowerer::xpropMode() && !std::getenv("MSIM_NOQUIETTMP")) quietTemps(lowered, sigs);
    std::vector<CodegenProc> procs;
    const bool gateDyn = !gateRecs().empty() && (vpi::st().active || !sdfRequests().empty() || sdfAtRunTime());
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        CodegenProc c{&lowered.procs[i].prog, lowered.procs[i].kind, pl.rank[i], pl.ins[i]};
        c.combLevel = pl.level[i];
        c.combOnCycle = !pl.onCycle.empty() && pl.onCycle[i];
        c.seq = pl.seq[i];
        c.seqEv = pl.ev[i];
        c.loops = lowered.procs[i].loops;
        c.interp = lowered.procs[i].program >= 0 || lowered.procs[i].reactive;
        // A gate's delays that SDF (32.4.1) or vpi_put_delays (38.10) may
        // change at run time: the interpreter reads them from its record.
        if (gateDyn)
            for (auto& in : lowered.procs[i].prog.code) c.interp |= in.gate >= 0 || !in.dly.empty() || !in.dlyE.empty();
        procs.push_back(std::move(c));
    }
    CodegenParts parts;
    bool combAssert = false;   // a deferred report is queued by one thread
    for (size_t i = 0; i < lowered.procs.size(); i++)
        if (pl.rank[i] >= 0)
            for (auto& in : lowered.procs[i].prog.code) combAssert |= in.k == IK::Assert;
    parts.on = staticPart && !combAssert && !pl.cyclic;
    // The domain evaluates every comb statement once, in rank order. Not with
    // -upf: every write goes through Sim::set, which keeps the UPF holds.
    if (std::getenv("MSIM_WHYCYCLE") && cycle && (pl.cyclic || upf))
        std::fprintf(stderr, "cycle domain off: %s\n", upf ? "-upf" : "combinational blocks feed each other (MSIM_WHYCYCMERGE=1)");
    cycle = cycle && !pl.cyclic && !upf;
    if (staticPart) partitionInputs(lowered, pl, parts.outs, parts.ins, parts.targets);
    std::string src;
    std::vector<std::pair<const Prog*, size_t>> covSlots;
    // Every signal some process, final block or subroutine reads or waits on.
    std::unordered_set<int> used;
    {
        std::vector<int> refs;
        std::unordered_set<int> have;
        std::unordered_set<const Prog*> seen;
        for (auto& p : lowered.procs) collectProgRefsInto(p.prog, refs, have, seen);
        for (auto& p : lowered.finals) collectProgRefsInto(p.prog, refs, have, seen);
        for (auto& p : lowered.subs) collectProgRefsInto(*p, refs, have, seen);
        used.insert(refs.begin(), refs.end());
        for (const Prog* q : seen)
            for (auto& i : q->code) {
                if (i.k == IK::CycleWait || i.k == IK::CbDrive) used.insert(-2);   // a clocking block in use
                if (i.k == IK::WaitEdge && i.sig >= 0) used.insert(i.sig);
                for (auto& [sg, ed] : i.events) used.insert(sg);
            }
    }
    // A clocking block with no clockvars that nothing waits on or reads (a
    // default clocking only for assertions, say, with -noassert) does
    // nothing the design can see, and neither does a sampled copy of a
    // signal that only such a block reads: both are left out.
    bool liveClocking = used.count(-2) > 0;
    for (auto& c : clockings())
        liveClocking |= !c.ins.empty() || !c.outs.empty() || used.count(c.evSig) || used.count(c.evSig + 1);
    bool liveShadow = !sampleClocks().empty();
    for (auto [src, sh] : shadowPairs()) liveShadow |= used.count(sh) > 0;
    // Not compiled yet: final blocks, and a tick other than 1ns (`timescale).
    const char* why = !lowered.finals.empty() ? "a final block"
                    : !lowered.netDelays.empty() ? "a net delay"
                    : !lowered.netKinds.empty() ? "a wand/wor/tri0/tri1/trireg/supply net"
                    : weakPorts(lowered) ? "a port that passes on a strength other than strong"
                    : std::any_of(asserts().begin(), asserts().end(), [](const AssertInfo& a) {
                          return a.hidden || (a.type & (AT_CONCURRENT | AT_FINAL | AT_EXPECT));
                      }) ? "a concurrent, final or expect assertion"
                    : liveClocking ? "a clocking block"
                    : !cgDefs().empty() ? "a covergroup"
                    : annexDUsed() ? "an Annex D system task"
                    : liveShadow ? "a sampled value function" : nullptr;
    // Mixed mode: what codegen cannot compile of the testbench runs in this
    // process's interpreter, the rest in a library built from the generated
    // code (Codegen::mix). A final block is run by msim after the simulation.
    CodegenMix mix;
    const bool mixOK = mixAllowed() && !upf;
    // So is the rest of msim's runtime (assertions, clocking blocks,
    // covergroups, net kinds, VPI, ...): set up and run by msim around the
    // library's processes. Not compiled into a simv yet.
    std::string mixWhy;
    if ((why || g_mixForce) && mixOK) {
        // The cycle domain stays when nothing is interpreted and msim's runtime
        // only looks on: a final block, or the concurrent assertions it
        // samples at their clocks (OpenTitan's), unless a process waits on a
        // sequence's end point (@(s), s.triggered: 9.4.2.4, the order of the
        // processes that wake then differed). MSIM_NOMIXDOM=1: not for assertions.
        bool seqEnds = false;
        for (auto& c : concAsserts()) seqEnds |= c.endSig >= 0;
        const std::string w = why ? why : "";
        // DPI-C exports (a C model calls back into the design, OpenTitan's
        // memory loaders): msim runs them as subroutines, so the domain stays too.
        const bool forceOk = !g_mixForce || (std::string(g_mixForce) == "DPI-C exports" && !std::getenv("MSIM_NOMIXDOM"));
        mix.domain = forceOk && (w.empty() || w == "a final block" ||
                                     (w == "a concurrent, final or expect assertion" && !seqEnds && !std::getenv("MSIM_NOMIXDOM")));
        mixWhy = g_mixForce ? g_mixForce : why;
        if (std::getenv("MSIM_WHYMIX")) std::fprintf(stderr, "msim: -compile: mixed mode for %s%s\n", mixWhy.c_str(), mix.domain ? " (the cycle domain may stay)" : "");
        why = nullptr;
        mix.on = true;   // force: no simv
    }
    if (why) {
        std::cerr << "msim: -compile: " << why << " is not compiled yet; using the interpreter\n";
        return -1;
    }
    try {
        // With a VCD every signal must live in S.sigs, so no private signals.
        // A large design is built as several files at once, one per core (16 at most).
        src = codegen(sigs, procs, parts, twoState, cycle, !vcdPath && !upf, g_cov ? &covSlots : nullptr,
                      g_cfiles ? -g_cfiles : std::min(16, maxThreads()), lowered.precExp, lowered.timescale(), upf,
                      useKernelObject(), mixOK ? &mix : nullptr);
    } catch (const CodegenUnsupported& ex) {
        std::cerr << "msim: -compile: " << ex.what() << " is not compiled yet; using the interpreter\n";
        return -1;
    }
    phaseMark("codegen");
    if (std::getenv("MSIM_WHYMIX"))
        for (auto& [n, r] : mix.procs) std::fprintf(stderr, "msim: -compile: process %d (%s in %s) interpreted: %s\n", n, lowered.procs[n].kind.c_str(), lowered.procs[n].scope.c_str(), r.c_str());
    std::string inc = kernelIncludeDir();
    if (std::system(("mkdir -p " + shq(dir)).c_str()) != 0) { std::cerr << "msim: cannot create " << dir << "\n"; return 1; }
    std::string cpp = dir + "/design.cpp", exe = dir + (mix.on ? "/design.so" : "/simv");
    // One build at a time per directory: parallel runs of one test (seeds in
    // mregress) share the build, the first one compiles and the rest reuse it.
    int lockFd = ::open((dir + "/.build.lock").c_str(), O_CREAT | O_RDWR, 0644);
    if (lockFd >= 0) ::flock(lockFd, LOCK_EX);
    struct Unlock { int fd; ~Unlock() { if (fd >= 0) ::close(fd); } } unlock{lockFd};
    std::string build = shq(cc) + " -std=c++20 " + opt + " -I" + shq(inc) + " " + shq(cpp) + " -o " + shq(exe);
    build += pgoFlags(dir, false) + pgoFlags(dir, true);
    if (std::error_code pec; pgoMode() == 2 && !std::filesystem::exists(dir + "/pgo", pec))
        std::cerr << "msim: -pgo-use: no profile in " << dir << "/pgo (build with -pgo-gen and run simv first); building without it\n";
    std::string fstC, fstL;   // FST: extra compile and link arguments
    // Mixed mode: a library with msim's own kernel layout (the macros msim is
    // built with), its kernel functions and S resolved to msim's (-rdynamic).
    if (mix.on) {
        std::string m;
#ifdef MINISIM_FST
        m += " -DMINISIM_FST -DMINISIM_FST_PARALLEL -I" + shq(fstSourceDir());
#endif
        build += " -fPIC -shared" + m;
        fstC += m;   // the parts: -fPIC below
    }
    // An FST waveform: build simv with libfst too. Its C sources are compiled
    // once into <dir>/fst/*.o with $CC (default cc).
    if (vcdPath && vcdPath->ends_with(".fst") && !mix.on) {
        std::string fd = fstSourceDir();
        if (fd.empty()) {
            std::cerr << "msim: -compile: no libfst sources for FST output; using the interpreter\n";
            return -1;
        }
        std::string ccC = std::getenv("CC") ? std::getenv("CC") : "cc";
        std::string od = dir + "/fst-par", objs;   // built with the background writer thread
        if (std::system(("mkdir -p " + shq(od)).c_str()) != 0) return 1;
        for (const char* f : {"fstapi", "fastlz", "lz4"}) {
            std::string o = od + "/" + f + ".o";
            objs += " " + shq(o);
            if (std::filesystem::exists(o)) continue;
            std::string c = shq(ccC) + " -O2 -c -D_GNU_SOURCE -DHAVE_FSEEKO -DHAVE_REALPATH"
                            " -DHAVE_LIBPTHREAD -DFST_WRITER_PARALLEL " +
                            shq(fd + "/" + f + ".c") + " -o " + shq(o);
            if (std::system(c.c_str()) != 0) { std::cerr << "msim: -compile: libfst build failed: " << c << "\n"; return 1; }
        }
        build += " -DMINISIM_FST -DMINISIM_FST_PARALLEL -I" + shq(fd) + objs + " -lz -pthread";
        fstC = " -DMINISIM_FST -DMINISIM_FST_PARALLEL -I" + shq(fd);
        fstL = objs + " -lz -pthread";
    }
    // DPI-C imports called from simv: svdpi.h for the svdpi_bits.inc
    // functions in simv, exported (-rdynamic) to the user's libraries.
    if (!compileDpiLibs().empty()) {
        std::string d = " -I" + shq(dpiIncludeDir());
        build += d + (mix.on ? "" : " -rdynamic");
        fstC += d;
        if (!mix.on) fstL += " -rdynamic";
    }
    // Build cache: the same generated source, compiler command and kernel
    // sources as the simv already in `dir` reuse it. A rebuild of a large
    // design takes minutes; a regression runs the same design many times.
    auto slurp = [](const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    // The kernel object: built (once, cached) while the design's files compile.
    std::string kobj;
    std::thread kthread;
    const std::string kflags = " -std=c++20 " + opt + (getenv("MSIM_KCFLAGS") ? std::string(" ") + getenv("MSIM_KCFLAGS") : std::string()) + " -I" + shq(inc) + fstC;
    // A large design hands the build to a fresh msim (runPlan, below): the
    // kernel object, when it is not cached, is built there too. Built here
    // beside codegen's memory (OpenPiton 4x4: 9 GB, the kernel's compiler
    // 5 GB) it ran out of 16 GB.
    const bool execLikely = !mix.on && !g_cov && !upf && !g_workAfterRun && !std::getenv("MSIM_NOEXEC") &&
                            rssGB() >= (std::getenv("MSIM_EXECGB") ? std::atof(std::getenv("MSIM_EXECGB")) : kExecGB);
    bool kDeferred = false;
    if (useKernelObject() && !mix.on) {
        if (execLikely) kDeferred = true;
        else {
            try { kthread = std::thread([&] { kobj = kernelObject(cc, kflags, inc, dir); }); }
            catch (const std::system_error&) { kobj = kernelObject(cc, kflags, inc, dir); }   // no thread to be had: build it now
        }
    }
    auto kernelReady = [&]() -> bool {
        if (kthread.joinable()) kthread.join();
        if (kDeferred && kobj.empty()) kobj = kernelObject(cc, kflags, inc, dir);
        kDeferred = false;
        return !useKernelObject() || mix.on || !kobj.empty();
    };
    struct KJoin { std::thread& t; ~KJoin() { if (t.joinable()) t.join(); } } kjoin{kthread};
    std::string stamp = build + "\n";
    std::vector<const char*> kfiles = {"minisim.cpp", "exec.inc", "expr.hpp", "prog.hpp", "cpu.hpp"};
    if (upf) kfiles.insert(kfiles.end(), {"upf_rt.inc", "upf.hpp", "upf_impl.inc", "upf_vct.hpp", "tcl.hpp"});
    for (const char* k : kfiles) {
        std::error_code ec;
        auto p = std::filesystem::path(inc) / k;
        auto t = std::filesystem::last_write_time(p, ec);
        stamp += std::string(k) + " " + std::to_string(ec ? 0 : std::filesystem::file_size(p, ec)) + " " +
                 std::to_string(ec ? 0 : (long long)t.time_since_epoch().count()) + "\n";
    }
    // simv's command line: run-time inputs go to simv, so one build serves
    // every seed and plusarg.
    auto runCmd = [&] {
        std::string run = shq(exe);
        if (maxTime != ~0ULL) run += " -maxtime " + std::to_string(maxTime);
        if (vcdPath) run += " -vcd " + shq(*vcdPath) + " -vcdtop " + shq(S.vcdTop);
        if (vcdPath && S.dumpArrays) run += " -vcd-arrays " + std::to_string(S.dumpArrays);
        run += " -threads " + std::to_string(threads);
        if (g_pin >= 0) run += g_pin ? " -pin" : " -no-pin";
        if (seed) run += " -seed " + std::to_string(seed);
        for (auto& a : plusArgs()) run += " " + shq("+" + a);
        return run;
    };
    std::error_code ec;
    // Several files (codegen split a large design): each compiles on its own
    // core, and a file the same as last time keeps its object.
    // The files are views into src, freed once they are written: a copy
    // of each held a large design's C++ twice.
    std::vector<std::pair<std::string, std::string_view>> files;
    for (size_t at = src.rfind(kFileMark, 0) == 0 ? 0 : std::string::npos; at != std::string::npos;) {
        size_t nl = src.find('\n', at), next = src.find(std::string("\n") + kFileMark, nl);
        std::string name = src.substr(at + std::strlen(kFileMark), nl - at - std::strlen(kFileMark));
        files.push_back({name, std::string_view(src).substr(nl + 1, next == std::string::npos ? std::string::npos : next + 1 - (nl + 1))});
        at = next == std::string::npos ? next : next + 1;
    }
    if (!files.empty()) {
        // A large design (OpenTitan: 140 MB of C++) builds at -O1 unless -O<n>
        // was given: gcc takes half the time, and its event-driven functions
        // spend their time in the kernel, not in their own code.
        if (optAuto) {
            size_t total = 0;
            for (auto& f : files) total += f.second.size();
            if (total > (48u << 20) && !g_codegenPure2) opt = "-O1";   // -2state-only: for run speed, -O2
        }
        std::string cflags = " -std=c++20 " + opt + " -I" + shq(inc) + fstC;
        cflags += pgoFlags(dir, false);
        // Signal numbers resolved at link time (codegen.hpp relocText): absolute
        // symbols as displacements and immediates, so no PIE.
        const bool reloc = files[0].second.find("#define MSIM_RELOC 1") != std::string::npos;
        if (reloc) cflags += " -fno-pie";
        if (mix.on) cflags += " -fPIC";
        // The parts hold process functions only: no exception passes through
        // them (the kernel's errors print and exit), and without an unwinding
        // cleanup for every Val temporary gcc takes a third less time.
        const std::string partFlags = upf ? "" : " -fno-exceptions";
        stamp = cflags + partFlags + fstL + "\n" + stamp;
        bool sameFlags = slurp(dir + "/simv.stamp") == stamp;
        bool hdrSame = slurp(dir + "/design.hpp") == files[0].second;
        std::filesystem::remove(dir + "/simv.stamp", ec);
        std::vector<std::string> jobs, objs;
        std::vector<double> jobMB;   // the compiler's estimated memory for each job
        int partJobs = 0;
        const size_t hdrSize = files[0].second.size();
        for (auto& [name, text] : files) {
            std::string path = dir + "/" + name;
            bool same = slurp(path) == text;
            if (!same) {
                std::ofstream f(path, std::ios::binary);
                f << text;
                if (!f) { std::cerr << "msim: cannot write " << path << "\n"; return 1; }
            }
            if (!name.ends_with(".cpp")) continue;
            std::string obj = path.substr(0, path.size() - 4) + ".o";
            objs.push_back(obj);
            if (same && hdrSame && sameFlags && std::filesystem::exists(obj, ec)) continue;
            std::filesystem::remove(obj, ec);
            jobs.push_back(shq(cc) + cflags + (name.rfind("part", 0) == 0 ? partFlags : std::string()) + " -c " + shq(path) + " -o " + shq(obj));
            partJobs += name.rfind("part", 0) == 0;
            // design.cpp of a split build is mostly tables: about 60 MB of
            // compiler memory per MB (1024 PicoRV32 cores: 78 MB, 4.6 GB), not
            // the 600 of code. Estimated as code, it ran alone for half an hour
            // while every part waited.
            const bool tables = name == "design.cpp" && files.size() > 2;
            // -O1 (a large design's default): XiangShan's parts took 0.22 GB
            // per MB (2.4 GB for 11 MB), counted here as 0.36.
            const double optF = cflags.find("-O0") != std::string::npos ? 0.5 : cflags.find("-O1") != std::string::npos ? 0.6 : 1;
            jobMB.push_back(300 + (tables ? 80.0 : 600.0) * (text.size() + hdrSize) / 1e6 * optF);
        }
        // Written: the texts are not needed again, and the memory they and
        // codegen's buffers held goes back to the system for the compilers.
        for (auto& f : files) f.second = {};
        std::string().swap(src);
        malloc_trim(0);
        // Remove parts left from an earlier, larger split.
        for (int k = (int)files.size() - 2;; k++) {
            std::string old = dir + "/part" + std::to_string(k);
            if (!std::filesystem::exists(old + ".cpp", ec)) break;
            std::filesystem::remove(old + ".cpp", ec);
            std::filesystem::remove(old + ".o", ec);
        }
        std::string gchCmd;   // design.hpp precompiled, when it must be built
        // Every part starts by compiling design.hpp, the kernel with it (8 s
        // at -O2): gcc reads it precompiled instead (design.hpp.gch next to
        // it, built with the parts' flags) when there are enough parts.
        {
            const std::string gch = dir + "/design.hpp.gch";
            if (partJobs >= 4 && isGcc(cc)) {
                if (!(hdrSame && sameFlags && std::filesystem::exists(gch, ec))) {
                    std::filesystem::remove(gch, ec);
                    gchCmd = shq(cc) + cflags + partFlags + " -x c++-header " + shq(dir + "/design.hpp") + " -o " + shq(gch);
                }
            } else
                std::filesystem::remove(gch, ec);
        }
        std::string linkCmd = shq(cc) + " " + opt + (reloc ? " -no-pie" : "") + (mix.on ? " -shared" : "");
        for (auto& o : objs) linkCmd += " " + shq(o);
        linkCmd += pgoFlags(dir, true);
        // A large design: msim holds what it elaborated (XiangShan: 11 GB)
        // while the compilers need the memory. It writes the rest of the work
        // to a plan and becomes a fresh msim that runs it (runPlan).
        if (!mix.on && !g_cov && !upf && !g_workAfterRun && !jobs.empty() && !std::getenv("MSIM_NOEXEC") &&
            rssGB() >= (std::getenv("MSIM_EXECGB") ? std::atof(std::getenv("MSIM_EXECGB")) : kExecGB)) {   // tests: MSIM_EXECGB=0
            if (!kDeferred && !kernelReady()) return 1;
            std::string plan = dir + "/build.plan";
            {
                std::ofstream f(plan);
                f << "DIR\t" << dir << "\nEXE\t" << exe << "\nKOBJ\t" << kobj << "\nLINK\t" << linkCmd << "\nFSTL\t" << fstL
                  << "\nLOCK\t" << lockFd << "\nRUN\t" << runCmd() << "\n";
                if (kDeferred) f << "KCC\t" << cc << "\nKFLAGS\t" << kflags << "\nKINC\t" << inc << "\n";
                if (!gchCmd.empty()) f << "GCH\t" << dir + "/design.hpp.gch" << "\nG\t" << gchCmd << "\n";
                for (size_t j = 0; j < jobs.size(); j++) f << "J\t" << jobMB[j] << "\t" << jobs[j] << "\n";
                std::ofstream(dir + "/simv.stamp.next") << stamp;
                if (!f) { std::cerr << "msim: cannot write " << plan << "\n"; return 1; }
            }
            std::cout.flush();
            std::cerr.flush();
            std::string self = std::filesystem::read_symlink("/proc/self/exe", ec).string();
            const char* av[] = {"msim", "-compile-plan", plan.c_str(), nullptr};
            ::execv(self.c_str(), const_cast<char* const*>(av));
            std::cerr << "msim: cannot run " << self << ": " << std::strerror(errno) << "\n";   // goes on here
        }
        if (!gchCmd.empty() && std::system(gchCmd.c_str()) != 0) std::filesystem::remove(dir + "/design.hpp.gch", ec);   // the parts build without it
        const bool failed = !runJobs(jobs, jobMB);
        phaseMark("C++ compile");
        if (failed) return 1;
        if (!kernelReady()) return 1;   // a new kernel object relinks (simv.kobj)
        if (!jobs.empty() || !std::filesystem::exists(exe, ec) || slurp(dir + "/simv.kobj") != kobj) {
            std::string link = linkCmd;
            if (!kobj.empty()) link += " " + shq(kobj);
            link += fstL + " -o " + shq(exe);
            if (std::system(link.c_str()) != 0) { std::cerr << "msim: -compile: link failed: " << link << "\n"; return 1; }
            std::ofstream(dir + "/simv.kobj") << kobj;
        }
        std::ofstream(dir + "/simv.stamp") << stamp;
    }
    if (files.empty()) {   // one file: compiled and linked with the kernel object in one command
        if (!kernelReady()) return 1;
        if (!kobj.empty()) { build += " " + shq(kobj); stamp += "kernel " + kobj + "\n"; }
    }
    bool fresh = !files.empty() || (std::filesystem::exists(exe, ec) && slurp(dir + "/simv.stamp") == stamp && slurp(cpp) == src);
    if (!fresh) {
        std::filesystem::remove(dir + "/simv.stamp", ec);
        {
            std::ofstream f(cpp);
            f << src;
            if (!f) { std::cerr << "msim: cannot write " << cpp << "\n"; return 1; }
        }
        if (std::system(build.c_str()) != 0) {
            std::cerr << "msim: -compile: C++ build failed: " << build << "\n";
            return 1;
        }
        std::ofstream(dir + "/simv.stamp") << stamp;
    }
    phaseMark("simv built");
    if (lockFd >= 0) ::flock(lockFd, LOCK_UN);
    if (mix.on) {   // msim runs it: the compiled processes from the library, the rest interpreted
        void* h = dlopen(exe.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!h) { std::cerr << "msim: -compile: cannot load " << exe << ": " << dlerror() << "\n"; return 1; }
        g_mixSetup = (int (*)())dlsym(h, "msim_mix_setup");
        static std::vector<const void*> ins;
        ins.assign(mix.ins.begin(), mix.ins.end());
        g_mixIns = ins.data();
        if (!g_mixSetup) { std::cerr << "msim: -compile: " << exe << " has no msim_mix_setup\n"; return 1; }
        if (std::getenv("MSIM_WHYMIX")) {}   // listed after codegen
        else if (!mix.procs.empty())
            std::cerr << "msim: -compile: " << mix.procs.size() << " of " << lowered.procs.size()
                      << " processes interpreted (" << mix.procs[0].second << "; MSIM_WHYMIX=1 lists them)\n";
        else if (!mixWhy.empty())
            std::cerr << "msim: -compile: mixed mode for " << mixWhy << " (msim runs the simulation)\n";
        return -2;
    }
    std::string run = runCmd();
    // What simv saw (UVM counts, $finish, -maxtime), per run: parallel runs
    // share the build (runscan.hpp).
    std::string stateFile = dir + "/runstate." + std::to_string(::getpid());
    struct RmState { std::string p; ~RmState() { std::filesystem::remove(p); } } rmState{stateFile};
    std::filesystem::remove(stateFile);
    run += " -runstate " + shq(stateFile);
    // -upf: the bound power intent, per run (parallel runs share the build);
    // MSIM_KEEP_SNAP keeps it, to run simv by hand.
    std::string snap = dir + "/upf.snap." + std::to_string(::getpid());
    struct RmSnap { std::string p; ~RmSnap() { if (!p.empty() && !std::getenv("MSIM_KEEP_SNAP")) std::filesystem::remove(p); } } rmSnap{upf ? snap : ""};
    if (upf) {
        std::vector<const Prog*> progs;
        for (auto& lp : lowered.procs) progs.push_back(&lp.prog);
        if (!upfrt::rt().writeSnapshot(snap, progs)) { std::cerr << "msim: cannot write " << snap << "\n"; return 1; }
        run += " -upf_snap " + shq(snap);
    }
    std::string covBin = covPath + ".bin";   // per run: parallel runs share the build directory
    if (g_cov) { std::filesystem::remove(covBin); std::filesystem::remove(covBin + ".fcov"); run += " -cov " + shq(covBin); }
    std::cout.flush();
    int st = std::system(run.c_str());
    if (st == -1) return 1;
    if (runres::readState(stateFile)) {
        runres::R().phase = 2;
        if (runres::R().limitHit) {
            std::cout.flush();
            std::cerr << "msim: stopped by -maxtime at time " << runres::R().endTime << " with events still pending\n";
        }
    }
    if (g_cov && !readCompiledCov(covBin, covSlots)) {
        std::cerr << "msim: -compile: simv wrote no coverage (" << covBin << ")\n";
        return 1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

// Coverage database (msim -cov): JSON with line hits, branch outcomes, and
// toggle masks. mcov merges databases and writes reports.
static std::string jstr(const std::string& x) {
    std::string r = "\"";
    for (char c : x) {
        if (c == '"' || c == '\\') { r += '\\'; r += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); r += b; }
        else r += c;
    }
    return r + "\"";
}
static void collectProgs(const Prog* p, std::vector<const Prog*>& all, std::unordered_set<const Prog*>& seen) {
    if (!p || !seen.insert(p).second) return;
    all.push_back(p);
    for (auto& i : p->code) {
        if (i.callee) collectProgs(i.callee, all, seen);
        for (auto* b : i.branches) collectProgs(b, all, seen);
    }
}
// Coverage access from SystemVerilog (20.13, 40.3.2): $coverage_control,
// $coverage_get_max, $coverage_get, $coverage_save and $coverage_merge.
// Statement, toggle and FSM state coverage exist only with msim -cov;
// assertion coverage (an assertion or cover with at least one success)
// always does. A hierarchy is a list of instance paths below the top.
namespace covapi {
enum { START = 0, STOP = 1, RESET = 2, CHECK = 3, MODULE = 10, HIER = 11,
       ASSERTION = 20, FSM_STATE = 21, STATEMENT = 22, TOGGLE = 23,
       OVERFLOW = -2, ERROR = -1, NOCOV = 0, OK = 1, PARTIAL = 2 };
struct Stmt { std::string scope; uint32_t file, line; std::vector<uint64_t*> hits; };
const LowerResult* lw = nullptr;
std::vector<Stmt> stmts;
bool built = false;
// Stopped items keep the values they had at the stop; START puts them back
// (what ran while stopped is not counted), queries read them meanwhile.
std::map<uint64_t*, uint64_t> stopStmt;
std::map<int, std::pair<std::vector<uint64_t>, std::vector<uint64_t>>> stopTog;
std::map<int, std::array<uint64_t, 3>> stopAssert;
std::map<size_t, std::map<uint64_t, uint64_t>> stopFsm;

void build() {
    if (built) return;
    built = true;
    std::map<std::tuple<std::string, uint32_t, uint32_t>, size_t> at;
    std::function<void(const Prog*, const std::string&, std::unordered_set<const Prog*>&)> walk =
        [&](const Prog* p, const std::string& sc, std::unordered_set<const Prog*>& seen) {
            if (!p || !seen.insert(p).second) return;
            for (auto& i : p->code) {
                if (i.line) {
                    auto key = std::make_tuple(sc, i.file, i.line);
                    auto it = at.find(key);
                    if (it == at.end()) { it = at.emplace(key, stmts.size()).first; stmts.push_back({sc, i.file, i.line, {}}); }
                    stmts[it->second].hits.push_back(const_cast<uint64_t*>(&i.hits));
                }
                for (auto* b : i.branches) walk(b, sc, seen);
            }
        };
    for (auto& p : lw->procs) { std::unordered_set<const Prog*> seen; walk(&p.prog, p.scope, seen); }
    for (auto& p : lw->finals) { std::unordered_set<const Prog*> seen; walk(&p.prog, p.scope, seen); }
}
// "top.u1.x" -> "u1": the instance below the top of a signal or assertion.
std::string instOfSig(const std::string& n) {
    int br = 0;
    size_t cut = std::string::npos;
    for (size_t k = 0; k < n.size(); k++) {
        if (n[k] == '[') br++;
        else if (n[k] == ']') br--;
        else if (n[k] == '.' && !br) cut = k;
    }
    return cut == std::string::npos ? std::string() : n.substr(0, cut);
}
std::string belowTop(const std::string& inst) {
    size_t d = inst.find('.');
    return d == std::string::npos ? std::string() : inst.substr(d + 1);
}
struct Sel {
    std::vector<std::string> paths;
    bool all = false, hier = false, bad = false;
    bool has(const std::string& sc) const {
        if (all) return hier || sc.empty();
        for (const auto& p : paths) {
            if (sc == p) return true;
            if (hier && (p.empty() || (sc.size() > p.size() && sc.compare(0, p.size(), p) == 0 && sc[p.size()] == '.'))) return true;
        }
        return false;
    }
};
Sel selOf(int64_t scopeDef, const std::string& t) {
    Sel s;
    if (scopeDef != MODULE && scopeDef != HIER) { s.bad = true; return s; }
    s.hier = scopeDef == HIER;
    if (t == "\x01") { s.bad = true; return s; }
    if (t == "*") { s.all = true; return s; }
    size_t b = 0;
    for (;;) {
        size_t e = t.find('|', b);
        s.paths.push_back(t.substr(b, e == std::string::npos ? std::string::npos : e - b));
        if (e == std::string::npos) break;
        b = e + 1;
    }
    return s;
}
bool available(int64_t type) {
    if (type == ASSERTION) return true;
    if (type == STATEMENT || type == TOGGLE || type == FSM_STATE) return g_cov;
    return false;
}
bool knownType(int64_t type) { return type >= ASSERTION && type <= TOGGLE; }
// Every coverable item of the type in the selection: f(covered) per item.
// op: 0 count, 1 stop, 2 start, 3 reset.
int64_t visit(int64_t type, const Sel& sel, int op, int64_t* covered) {
    int64_t n = 0;
    if (covered) *covered = 0;
    if (type == STATEMENT) {
        build();
        for (auto& st : stmts) {
            if (!sel.has(st.scope)) continue;
            n++;
            uint64_t h = 0;
            for (uint64_t* c : st.hits) {
                auto sit = stopStmt.find(c);
                uint64_t v = sit != stopStmt.end() ? sit->second : *c;
                h = std::max(h, v);
                if (op == 1 && sit == stopStmt.end()) stopStmt[c] = *c;
                if (op == 2 && sit != stopStmt.end()) { *c = sit->second; stopStmt.erase(sit); }
                if (op == 3) { *c = 0; if (sit != stopStmt.end()) sit->second = 0; }
            }
            if (covered && h) ++*covered;
        }
    } else if (type == TOGGLE) {
        for (size_t s = 0; s < S.sigs.size(); s++) {
            const auto& g = S.sigs[s];
            if (g.hide || g.name.find('$') != std::string::npos || !sel.has(instOfSig(g.name))) continue;
            n += g.w;
            if (S.togRise.size() < S.sigs.size()) { S.togRise.resize(S.sigs.size()); S.togFall.resize(S.sigs.size()); }
            auto& R = S.togRise[s];
            auto& F = S.togFall[s];
            auto st = stopTog.find((int)s);
            if (op == 1 && st == stopTog.end()) st = stopTog.emplace((int)s, std::make_pair(R, F)).first;
            else if (op == 2 && st != stopTog.end()) { R = st->second.first; F = st->second.second; stopTog.erase(st); st = stopTog.end(); }
            else if (op == 3) {
                std::fill(R.begin(), R.end(), 0); std::fill(F.begin(), F.end(), 0);
                if (st != stopTog.end()) { st->second.first.assign(st->second.first.size(), 0); st->second.second.assign(st->second.second.size(), 0); }
            }
            if (covered) {
                const auto& r = st != stopTog.end() ? st->second.first : R;
                const auto& f = st != stopTog.end() ? st->second.second : F;
                for (size_t k = 0; k < r.size() && k < f.size(); k++) *covered += __builtin_popcountll(r[k] & f[k]);
            }
        }
    } else if (type == ASSERTION) {
        for (size_t id = 0; id < asserts().size(); id++) {
            AssertInfo& a = asserts()[id];
            if (a.hidden || a.prot || !sel.has(belowTop(a.inst))) continue;
            n++;
            auto st = stopAssert.find((int)id);
            if (op == 1 && st == stopAssert.end()) st = stopAssert.emplace((int)id, std::array<uint64_t, 3>{a.evals, a.passes, a.fails}).first;
            else if (op == 2 && st != stopAssert.end()) { a.evals = st->second[0]; a.passes = st->second[1]; a.fails = st->second[2]; stopAssert.erase(st); st = stopAssert.end(); }
            else if (op == 3) { a.evals = a.passes = a.fails = 0; if (st != stopAssert.end()) st->second = {0, 0, 0}; }
            if (covered && (st != stopAssert.end() ? st->second[1] : a.passes)) ++*covered;
        }
    } else if (type == FSM_STATE) {
        for (size_t k = 0; k < fsmDefs().size(); k++) {
            const FsmDef& d = fsmDefs()[k];
            if (!sel.has(belowTop(d.inst)) && !sel.has(d.inst)) continue;
            n += (int64_t)d.states.size();
            if (S.fsmSeen.size() <= k) continue;
            auto& seen = S.fsmSeen[k];
            auto st = stopFsm.find(k);
            if (op == 1 && st == stopFsm.end()) st = stopFsm.emplace(k, seen).first;
            else if (op == 2 && st != stopFsm.end()) { seen = st->second; stopFsm.erase(st); st = stopFsm.end(); }
            else if (op == 3) { seen.clear(); if (st != stopFsm.end()) st->second.clear(); }
            if (covered) {
                const auto& m = st != stopFsm.end() ? st->second : seen;
                for (auto& [v, nm] : d.states) if (m.count(v)) ++*covered;
            }
        }
    }
    return n;
}
// Put stopped items back as they were at the stop, before the database is written.
void restoreStopped() {
    for (auto& [c, v] : stopStmt) *c = v;
    for (auto& [s, rf] : stopTog) if ((size_t)s < S.togRise.size()) { S.togRise[(size_t)s] = rf.first; S.togFall[(size_t)s] = rf.second; }
    for (auto& [id, a] : stopAssert) { asserts()[(size_t)id].evals = a[0]; asserts()[(size_t)id].passes = a[1]; asserts()[(size_t)id].fails = a[2]; }
    for (auto& [k, m] : stopFsm) if (k < S.fsmSeen.size()) S.fsmSeen[k] = m;
}
Val ret(int64_t v) {
    if (v > INT32_MAX) v = OVERFLOW;
    return make((uint64_t)v, 0, 32, 0, true);
}
std::string dbPath(const std::string& name) { return name + ".mcovsave"; }
Val hook(int op, const std::vector<Val>& a) {
    auto num = [&](size_t k) -> int64_t { return k < a.size() && !a[k].x ? v_to_i64(a[k]) : -1000; };
    auto str = [&](size_t k) { if (k >= a.size()) return std::string(); Val v = a[k]; v.str = true; return v_str(v); };
    if (op == 0) {   // $coverage_control
        int64_t ctl = num(0), type = num(1);
        Sel sel = selOf(num(2), str(3));
        if (sel.bad || ctl < START || ctl > CHECK || !knownType(type)) return ret(ERROR);
        if (!available(type)) return ret(ctl == STOP || ctl == RESET ? OK : NOCOV);
        int64_t n = visit(type, sel, ctl == STOP ? 1 : ctl == START ? 2 : ctl == RESET ? 3 : 0, nullptr);
        if ((ctl == CHECK || ctl == START) && n == 0) return ret(NOCOV);
        return ret(OK);
    }
    if (op == 1 || op == 2) {   // $coverage_get_max / $coverage_get
        int64_t type = num(0);
        Sel sel = selOf(num(1), str(2));
        if (sel.bad || !knownType(type)) return ret(ERROR);
        if (!available(type)) return ret(NOCOV);
        int64_t cov = 0;
        int64_t n = visit(type, sel, 0, &cov);
        return ret(op == 1 ? n : cov);
    }
    int64_t type = num(0);
    std::string name = str(1);
    if (!knownType(type) || name.empty()) return ret(ERROR);
    Sel everything;
    everything.all = everything.hier = true;
    if (op == 3) {   // $coverage_save: the counts of every item of the type
        if (!available(type)) return ret(NOCOV);
        std::ofstream f(dbPath(name));
        if (!f) return ret(ERROR);
        f << "msim-covsave 1 " << type << "\n";
        if (type == STATEMENT) {
            build();
            for (auto& st : stmts) {
                uint64_t h = 0;
                for (uint64_t* c : st.hits) { auto it = stopStmt.find(c); h = std::max(h, it != stopStmt.end() ? it->second : *c); }
                f << "S " << (st.scope.empty() ? "." : st.scope) << " " << (st.file < g_covFiles.size() ? g_covFiles[st.file] : "?") << " " << st.line << " " << h << "\n";
            }
        } else if (type == TOGGLE) {
            for (size_t s = 0; s < S.sigs.size() && s < S.togRise.size(); s++) {
                auto st = stopTog.find((int)s);
                const auto& r = st != stopTog.end() ? st->second.first : S.togRise[s];
                const auto& fl = st != stopTog.end() ? st->second.second : S.togFall[s];
                if (r.empty()) continue;
                f << "T " << S.sigs[s].name;
                for (size_t k = 0; k < r.size(); k++) f << " " << r[k] << " " << (k < fl.size() ? fl[k] : 0);
                f << "\n";
            }
        } else if (type == ASSERTION) {
            for (size_t id = 0; id < asserts().size(); id++) {
                const AssertInfo& as = asserts()[id];
                if (as.hidden || as.prot) continue;
                auto st = stopAssert.find((int)id);
                f << "A " << as.name << " " << (st != stopAssert.end() ? st->second[1] : as.passes) << "\n";
            }
        } else {
            for (size_t k = 0; k < fsmDefs().size() && k < S.fsmSeen.size(); k++)
                for (auto& [v, c] : S.fsmSeen[k]) f << "F " << fsmDefs()[k].inst << "." << fsmDefs()[k].name << " " << v << " " << c << "\n";
        }
        return ret(f ? OK : ERROR);
    }
    // $coverage_merge: add the saved counts to this run's
    std::ifstream f(dbPath(name));
    std::string magic;
    int ver = 0;
    int64_t savedType = 0;
    if (!f || !(f >> magic >> ver >> savedType) || magic != "msim-covsave") return ret(ERROR);
    if (savedType != type) return ret(NOCOV);
    if (!available(type)) return ret(NOCOV);
    std::string kind, key;
    if (type == STATEMENT) {
        build();
        std::string sc, file;
        uint32_t line;
        uint64_t h;
        while (f >> kind >> sc >> file >> line >> h) {
            if (sc == ".") sc.clear();
            for (auto& st : stmts)
                if (st.scope == sc && st.line == line && st.file < g_covFiles.size() && g_covFiles[st.file] == file && !st.hits.empty())
                    *st.hits[0] += h;
        }
    } else if (type == TOGGLE) {
        std::unordered_map<std::string, size_t> byName;
        for (size_t s = 0; s < S.sigs.size(); s++) byName.emplace(S.sigs[s].name, s);
        std::string line;
        std::getline(f, line);
        while (std::getline(f, line)) {
            std::istringstream ls(line);
            if (!(ls >> kind >> key)) continue;
            auto it = byName.find(key);
            if (it == byName.end()) continue;
            size_t s = it->second;
            if (S.togRise.size() < S.sigs.size()) { S.togRise.resize(S.sigs.size()); S.togFall.resize(S.sigs.size()); }
            auto& R = S.togRise[s];
            auto& F = S.togFall[s];
            size_t words = (size_t)(S.sigs[s].w + 63) / 64;
            if (R.size() < words) { R.resize(words, 0); F.resize(words, 0); }
            uint64_t r, fl;
            for (size_t k = 0; k < words && (ls >> r >> fl); k++) { R[k] |= r; F[k] |= fl; }
        }
    } else if (type == ASSERTION) {
        uint64_t p;
        while (f >> kind >> key >> p)
            for (auto& as : asserts()) if (as.name == key) as.passes += p;
    } else {
        uint64_t v, c;
        while (f >> kind >> key >> v >> c)
            for (size_t k = 0; k < fsmDefs().size() && k < S.fsmSeen.size(); k++)
                if (fsmDefs()[k].inst + "." + fsmDefs()[k].name == key) S.fsmSeen[k][v] += c;
    }
    return ret(OK);
}
}  // namespace covapi

// -cov_metrics / -cov_scope: the code coverage written (src/cov_select.hpp).
static covsel::Selection g_covSel;

// The counts file beside a coverage database (<db>.cnt), read by mcov:
//   "MSIMCNT1", then little-endian u64 words: the JSON file's size, an
//   FNV-1a digest of the layout, the number of count words that end each
//   part (lines, branches, conditions, instances), the number of
//   toggle words, the length of the JSON tail; then the count words of the
//   parts in that order (hits; true and false of a decision; a condition's
//   vector hits); then the toggle words (rise then fall of each signal, 64
//   bits a word, low bits first); then the JSON tail {"fsms", "covergroups",
//   "assertions"}. Runs of one design and selection have the same digest,
//   and their words line up one to one with the rows of the JSON database.
struct CovCounts {
    uint64_t h = 1469598103934665603ull;
    std::vector<uint64_t> sum, tog, ends;
    void byte(uint8_t b) { h = (h ^ b) * 1099511628211ull; }
    void word(uint64_t v) { for (int i = 0; i < 8; i++) byte((uint8_t)(v >> (8 * i))); }
    void str(const std::string& s) { word(s.size()); for (unsigned char c : s) byte(c); }
    template <class... T> void key(T... v) { (word((uint64_t)v), ...); }
    void bits(const std::vector<uint64_t>& m, int w) {
        size_t n = ((size_t)w + 63) / 64;
        for (size_t i = 0; i < n; i++) {
            uint64_t x = i < m.size() ? m[i] : 0;
            if (i == n - 1 && w % 64) x &= (1ull << (w % 64)) - 1;
            tog.push_back(x);
        }
    }
    void mark() { ends.push_back(sum.size()); byte(0xff); }
};

static void writeCovCounts(const std::string& path, const CovCounts& cc, uint64_t jsonSize, const std::string& rest) {
    std::ofstream o(path, std::ios::binary);
    if (!o) return;
    auto put = [&](uint64_t v) {
        unsigned char b[8];
        for (int i = 0; i < 8; i++) b[i] = (unsigned char)(v >> (8 * i));
        o.write((const char*)b, 8);
    };
    o.write("MSIMCNT1", 8);
    put(jsonSize);
    put(cc.h);
    for (size_t i = 0; i < 4; i++) put(i < cc.ends.size() ? cc.ends[i] : cc.sum.size());
    put(cc.tog.size());
    put(rest.size());
    for (uint64_t v : cc.sum) put(v);
    for (uint64_t v : cc.tog) put(v);
    o << rest;
    o.close();
    if (!o) std::filesystem::remove(path);
}

static bool writeCoverage(const std::string& path, const LowerResult& lw, const std::string& top) {
    covapi::restoreStopped();   // a coverage_control STOP still in force (40.3.2.1)
    std::vector<const Prog*> progs;
    std::unordered_set<const Prog*> seen;
    for (auto& p : lw.procs) collectProgs(&p.prog, progs, seen);
    for (auto& p : lw.finals) collectProgs(&p.prog, progs, seen);
    for (auto& p : lw.subs) collectProgs(p.get(), progs, seen);
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> lines;            // (file, line) -> hits
    std::map<std::pair<uint32_t, uint32_t>, std::vector<std::pair<uint64_t, uint64_t>>> branches;
    // The same per module instance (Prog::covInst): its own line hits, and
    // which of the decisions of a line are its own (n as in "branches").
    struct InstCov {
        std::map<std::pair<uint32_t, uint32_t>, uint64_t> lines;
        std::vector<std::array<uint64_t, 5>> branches;       // file, line, n, true, false
        std::map<size_t, std::vector<uint64_t>> conds;       // index in "conditions" -> hits
    };
    std::vector<InstCov> insts(g_covInsts.size());
    // Selection (-cov_metrics, -cov_scope): the instance path and module of a coverage
    // instance, and whether a metric of its code in a file is written.
    auto instPath = [&](uint32_t k) {
        if (!k || k >= g_covInsts.size()) return std::string();
        return g_covInsts[k].path.empty() ? top : top + "." + g_covInsts[k].path;
    };
    const bool selAll = g_covSel.metrics == covsel::ALL && g_covSel.rules.empty();
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, bool> selCache;   // (instance, file, metric)
    auto sel = [&](uint32_t m, uint32_t inst, uint32_t file) {
        if (selAll) return true;
        auto [it, fresh] = selCache.try_emplace({inst, file, m}, false);
        if (fresh)
            it->second = g_covSel.selected(m, instPath(inst), inst < g_covInsts.size() ? g_covInsts[inst].module : "",
                                           file < g_covFiles.size() ? g_covFiles[file] : "");
        return it->second;
    };
    for (const Prog* p : progs) {
        InstCov* ic = p->covInst && p->covInst < insts.size() ? &insts[p->covInst] : nullptr;
        for (auto& i : p->code) {
            if (!i.line) continue;
            auto key = std::make_pair(i.file, i.line);
            if (sel(covsel::LINE, p->covInst, i.file)) {
                auto& h = lines[key];
                h = std::max(h, i.hits);
                if (ic) {
                    auto& ih = ic->lines[key];
                    ih = std::max(ih, i.hits);
                }
            }
            // A JmpIfNot is a two-way decision: true = fell through, false = jumped.
            // n counts every decision of the line, so that it is the same for any selection.
            if (i.k == IK::JmpIfNot) {
                auto& v = branches[key];
                bool on = sel(covsel::BRANCH, p->covInst, i.file);
                if (ic && on) ic->branches.push_back({i.file, i.line, v.size(), i.hits - i.taken, i.taken});
                v.push_back({on ? i.hits - i.taken : UINT64_MAX, i.taken});
            }
        }
    }

    // Beside the database, <path>.cnt holds the same counts as binary words
    // with a digest of the layout (every key: files, lines, decisions,
    // signals, conditions, instances), so that mcov adds up the runs of one
    // design without decoding each run's JSON. See writeCovCounts().
    CovCounts cc;
    std::filesystem::remove(path + ".cnt");
    std::ofstream f(path);
    if (!f) return false;
    cc.str(top);
    for (auto& fl : g_covFiles) cc.str(fl);
    f << "{\n \"format\": \"msim-cov\", \"version\": 1, \"tool\": \"msim " MINISIM_VERSION "\", \"top\": " << jstr(top)
      << ",\n \"files\": [";
    for (size_t k = 0; k < g_covFiles.size(); k++) f << (k ? ", " : "") << jstr(g_covFiles[k]);
    f << "],\n \"lines\": [";
    bool first = true;
    for (auto& [k, h] : lines) {
        f << (first ? "\n  " : ",\n  ") << "[" << k.first << ", " << k.second << ", " << h << "]";
        first = false;
        cc.key(1, k.first, k.second);
        cc.sum.push_back(h);
    }
    cc.mark();
    f << "\n ],\n \"branches\": [";
    first = true;
    for (auto& [k, v] : branches)
        for (size_t n = 0; n < v.size(); n++) {
            if (v[n].first == UINT64_MAX) continue;   // not selected
            f << (first ? "\n  " : ",\n  ") << "[" << k.first << ", " << k.second << ", " << n << ", " << v[n].first << ", " << v[n].second << "]";
            first = false;
            cc.key(2, k.first, k.second, n);
            cc.sum.push_back(v[n].first);
            cc.sum.push_back(v[n].second);
        }
    cc.mark();
    f << "\n ],\n \"toggles\": [";
    first = true;
    auto hex = [](const std::vector<uint64_t>& m, int w) {
        // MSB-first hex of the low w bits.
        std::string r;
        int digits = (w + 3) / 4;
        for (int d = digits - 1; d >= 0; d--) {
            int bit = d * 4;
            uint64_t word = (size_t)bit / 64 < m.size() ? m[(size_t)bit / 64] : 0;
            r += "0123456789abcdef"[(word >> (bit % 64)) & 0xF];
        }
        return r;
    };
    // A signal's instance: the longest prefix of its name that is one.
    std::unordered_map<std::string, uint32_t> instByPath;
    if (!selAll)
        for (uint32_t k = 1; k < g_covInsts.size(); k++) instByPath.emplace(instPath(k), k);
    auto sigSelected = [&](const std::string& full) {
        if (selAll) return true;
        std::string_view n = full;
        while (true) {
            size_t d = n.rfind('.');
            if (d == std::string_view::npos) break;
            n = n.substr(0, d);
            if (auto it = instByPath.find(std::string(n)); it != instByPath.end()) return sel(covsel::TGL, it->second, 0);
        }
        return g_covSel.selected(covsel::TGL, n, "");
    };
    for (size_t sidx = 0; sidx < S.sigs.size(); sidx++) {
        const auto& g = S.sigs[sidx];
        if (g.hide) continue;
        if (!sigSelected(top + "." + g.name)) continue;
        static const std::vector<uint64_t> none;
        const auto& R = sidx < S.togRise.size() ? S.togRise[sidx] : none;
        const auto& F = sidx < S.togFall.size() ? S.togFall[sidx] : none;
        f << (first ? "\n  " : ",\n  ") << "[" << jstr(top + "." + g.name) << ", " << g.w << ", \"" << hex(R, g.w) << "\", \"" << hex(F, g.w) << "\"]";
        first = false;
        cc.str(top + "." + g.name);
        cc.key(3, (uint64_t)g.w);
        cc.bits(R, g.w);
        cc.bits(F, g.w);
    }
    // Conditions (a && b, a || b, the condition of ?:): per source position,
    // the hits of each vector, summed over the instances of the module.
    struct CondSum { const CondDef* d; std::vector<uint64_t> hits; size_t index = 0; };
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, std::string>, CondSum> conds;
    for (auto& d : condDefs()) {
        if (!sel(covsel::COND, d.inst, d.file)) continue;
        auto& c = conds[{d.file, d.line, d.col, d.text}];
        if (!c.d) { c.d = &d; c.hits.assign(d.counters(), 0); }
        if (c.d->counters() != d.counters()) continue;
        for (size_t k = 0; k < d.counters(); k++) c.hits[k] += g_condHits[d.base + k];
    }
    f << "\n ],\n \"conditions\": [";
    first = true;
    for (auto& [key, c] : conds) {
        f << (first ? "\n  " : ",\n  ") << "[" << c.d->file << ", " << c.d->line << ", " << c.d->col << ", "
          << (c.d->terms.size() == 1 ? std::string("\"?:\"")
              : "\"" + std::string(c.d->bitwise ? (c.d->isOr ? "|" : "&") : (c.d->isOr ? "||" : "&&")) +
                    (c.d->lazy ? "s" : c.d->full ? "f" : "") + "\"")
          << ", " << jstr(c.d->text) << ", [";
        for (size_t k = 0; k < c.d->terms.size(); k++) f << (k ? ", " : "") << jstr(c.d->terms[k]);
        f << "], [";
        for (size_t k = 0; k < c.hits.size(); k++) f << (k ? ", " : "") << c.hits[k];
        f << "]]";
        first = false;
        cc.key(4, c.d->file, c.d->line, c.d->col, c.hits.size());
        cc.str(c.d->text);
        cc.str(c.d->terms.size() == 1 ? "?:" : std::string(c.d->bitwise ? "b" : "l") + (c.d->isOr ? "|" : "&") +
                                                    (c.d->lazy ? "s" : c.d->full ? "f" : ""));
        for (auto& t : c.d->terms) cc.str(t);
        cc.sum.insert(cc.sum.end(), c.hits.begin(), c.hits.end());
    }
    cc.mark();
    // FSMs: per state register, its states and transitions with their hits;
    // "extra" lists changes seen that the next-state logic does not show.
    S.fsmFinish();
    f << "\n ],\n \"fsms\": [";
    std::ostringstream fsmOut;
    {
    auto& f = fsmOut;
    first = true;
    for (size_t k = 0; k < fsmDefs().size() && k < S.fsmSeen.size(); k++) {
        const FsmDef& d = fsmDefs()[k];
        if (!selAll && !g_covSel.selected(covsel::FSM, d.inst, d.module, d.file < g_covFiles.size() ? g_covFiles[d.file] : ""))
            continue;
        const auto& seen = S.fsmSeen[k];
        auto trans = S.fsmTrans[k];
        f << (first ? "\n  " : ",\n  ") << "{\"module\": " << jstr(d.module) << ", \"inst\": " << jstr(d.inst) << ", \"name\": "
          << jstr(d.name) << ", \"file\": " << d.file << ", \"line\": " << d.line << ", \"width\": " << d.w << ",\n   \"states\": [";
        for (size_t j = 0; j < d.states.size(); j++) {
            auto it = seen.find(d.states[j].first);
            f << (j ? ", " : "") << "[" << d.states[j].first << ", " << jstr(d.states[j].second) << ", "
              << (it == seen.end() ? 0 : it->second) << "]";
        }
        f << "],\n   \"trans\": [";
        for (size_t j = 0; j < d.trans.size(); j++) {
            auto it = trans.find({d.trans[j].from, d.trans[j].to});
            f << (j ? ", " : "") << "[" << d.trans[j].from << ", " << d.trans[j].to << ", " << (it == trans.end() ? 0 : it->second)
              << ", " << (d.trans[j].reset ? 1 : 0) << "]";
            if (it != trans.end()) trans.erase(it);
        }
        f << "],\n   \"extra\": [";
        bool f2 = true;
        for (auto& [t, c] : trans) {
            f << (f2 ? "" : ", ") << "[" << t.first << ", " << t.second << ", " << c << "]";
            f2 = false;
        }
        f << "]}";
        first = false;
    }
    }
    f << fsmOut.str();
    // Per instance: [path, module, lines [file, line, hits], branches [file,
    // line, n, true, false], conditions [index in "conditions", hits]].
    {
        size_t ci = 0;
        for (auto& [key, c] : conds) c.index = ci++;
        for (auto& d : condDefs()) {
            if (!d.inst || d.inst >= insts.size() || !sel(covsel::COND, d.inst, d.file)) continue;
            const CondSum& c = conds[{d.file, d.line, d.col, d.text}];
            if (d.counters() != c.d->counters()) continue;
            auto& h = insts[d.inst].conds[c.index];
            h.resize(d.counters(), 0);
            for (size_t k = 0; k < d.counters(); k++) h[k] += g_condHits[d.base + k];
        }
    }
    f << "\n ],\n \"instances\": [";
    first = true;
    for (size_t k = 1; k < insts.size(); k++) {
        const InstCov& ic = insts[k];
        f << (first ? "\n  " : ",\n  ") << "[" << jstr(g_covInsts[k].path.empty() ? top : top + "." + g_covInsts[k].path) << ", "
          << jstr(g_covInsts[k].module) << ", [";
        cc.str(g_covInsts[k].path);
        cc.str(g_covInsts[k].module);
        bool f2 = true;
        for (auto& [key, h] : ic.lines) {
            f << (f2 ? "" : ", ") << "[" << key.first << ", " << key.second << ", " << h << "]";
            f2 = false;
            cc.key(5, key.first, key.second);
            cc.sum.push_back(h);
        }
        f << "], [";
        for (size_t j = 0; j < ic.branches.size(); j++) {
            auto& b = ic.branches[j];
            f << (j ? ", " : "") << "[" << b[0] << ", " << b[1] << ", " << b[2] << ", " << b[3] << ", " << b[4] << "]";
            cc.key(6, b[0], b[1], b[2]);
            cc.sum.push_back(b[3]);
            cc.sum.push_back(b[4]);
        }
        f << "], [";
        f2 = true;
        for (auto& [ci, h] : ic.conds) {
            f << (f2 ? "" : ", ") << "[" << ci << ", [";
            for (size_t j = 0; j < h.size(); j++) f << (j ? ", " : "") << h[j];
            f << "]]";
            f2 = false;
            cc.key(7, ci, h.size());
            cc.sum.insert(cc.sum.end(), h.begin(), h.end());
        }
        f << "]]";
        first = false;
    }
    f << "\n ],\n";
    // Functional coverage: covergroup bins and assertion statistics. A
    // compiled run's simv wrote them next to its counters.
    cc.mark();
    std::ostringstream fcOut;
    std::ifstream fc(path + ".bin.fcov");
    if (fc) fcOut << fc.rdbuf();
    else writeFuncCov(fcOut);
    fc.close();
    std::filesystem::remove(path + ".bin.fcov");
    f << fcOut.str() << "\n}\n";
    f.close();
    if (!f) return false;
    // The parts that are not plain counts (FSMs, covergroups, assertions) go
    // into the counts file as JSON; they are small.
    std::string rest = "{\"fsms\": [" + fsmOut.str() + "\n],\n" + fcOut.str() + "\n}";
    std::error_code ec;
    auto jsonSize = std::filesystem::file_size(path, ec);
    if (!ec) writeCovCounts(path + ".cnt", cc, jsonSize, rest);
    return true;
}

// The tops msim picks when -top is not given and slang's own choice does
// not cover the design: every config that no other config binds with
// `use ... :config` (33.5.4); failing that, when slang found no top, every
// module or program in a library (33.3) that nothing instantiates.
// 33.3.1.1: when a package is declared twice (a generated copy of a
// register package after the vendored original, as PULP's bender flows
// produce), the last declaration is the one used, as for cells, and as when
// each file is compiled into the work library in order (vlog, vlogan).
// slang keeps the first package, so the earlier declarations are dropped
// from their syntax trees before elaboration. -Werror=duplicate-definition
// keeps the error instead.
namespace {
struct DropDecls : slang::syntax::SyntaxRewriter<DropDecls> {
    std::unordered_set<const slang::syntax::SyntaxNode*> drop;
    void handle(const slang::syntax::ModuleDeclarationSyntax& n) {
        if (drop.count(&n)) remove(n);
    }
};
}
static void dropEarlierPackages(slang::driver::Driver& driver) {
    using namespace slang::syntax;
    std::map<std::string, std::vector<std::pair<size_t, const ModuleDeclarationSyntax*>>> pk;
    auto& trees = driver.syntaxTrees;
    for (size_t k = 0; k < trees.size(); k++) {
        auto& root = trees[k]->root();
        if (root.kind != SyntaxKind::CompilationUnit) continue;
        for (auto* m : root.as<CompilationUnitSyntax>().members)
            if (m->kind == SyntaxKind::PackageDeclaration) {
                auto& d = m->as<ModuleDeclarationSyntax>();
                std::string nm(d.header->name.valueText());
                if (!nm.empty()) pk[nm].push_back({k, &d});
            }
    }
    std::map<size_t, DropDecls> perTree;
    for (auto& [nm, v] : pk) {
        if (v.size() < 2) continue;
        auto& last = *v.back().second;
        auto& sm = driver.sourceManager;
        for (size_t i = 0; i + 1 < v.size(); i++) {
            perTree[v[i].first].drop.insert(v[i].second);
            auto at = sm.getFullyOriginalLoc(v[i].second->header->name.location());
            auto lt = sm.getFullyOriginalLoc(last.header->name.location());
            std::cerr << "msim: warning: package '" << nm << "' in " << sm.getFileName(at) << ":" << sm.getLineNumber(at)
                      << " is declared again in " << sm.getFileName(lt) << ":" << sm.getLineNumber(lt)
                      << "; the last declaration is used\n";
        }
    }
    for (auto& [k, rw] : perTree) {
        auto old = trees[k];
        auto t = rw.transform(old, old->getSourceLibrary());
        t->isLibraryUnit = old->isLibraryUnit;
        trees[k] = t;
        // The new tree shares tokens (text) with the old one: keep it alive.
        static std::vector<std::shared_ptr<SyntaxTree>> keep;
        keep.push_back(old);
    }
}

static std::vector<std::string> implicitTops(slang::driver::Driver& driver, slang::ast::Compilation& comp) {
    using namespace slang::syntax;
    std::vector<std::pair<std::string, std::string>> cfgs;   // (bare name, name for --top)
    std::set<std::string> bound;
    auto scan = [&](const std::shared_ptr<SyntaxTree>& tree) {
        auto visit = [&](const SyntaxNode& m) {
            if (m.kind != SyntaxKind::ConfigDeclaration) return;
            const auto& c = m.as<ConfigDeclarationSyntax>();
            std::string name(c.name.valueText());
            const auto* lib = tree->getSourceLibrary();
            std::string q = lib && !lib->isDefault ? lib->name + "." + name : name;
            cfgs.push_back({name, q + ":config"});
            for (auto* r : c.rules) {
                std::string t = r->toString();
                for (size_t p = t.find(":config"); p != std::string::npos; p = t.find(":config", p + 1)) {
                    size_t e = p;
                    while (e > 0 && std::isspace((unsigned char)t[e - 1])) e--;
                    size_t b = e;
                    while (b > 0 && (std::isalnum((unsigned char)t[b - 1]) || t[b - 1] == '_' || t[b - 1] == '$')) b--;
                    bound.insert(t.substr(b, e - b));
                }
            }
        };
        const SyntaxNode& root = tree->root();
        if (root.kind == SyntaxKind::CompilationUnit)
            for (auto* m : root.as<CompilationUnitSyntax>().members) visit(*m);
        else if (root.kind == SyntaxKind::LibraryMap)
            for (auto* m : root.as<LibraryMapSyntax>().members) visit(*m);
    };
    for (auto& t : driver.syntaxTrees) scan(t);
    for (auto& t : driver.sourceLoader.getLibraryMaps()) scan(t);
    std::vector<std::string> tops;
    for (auto& [name, q] : cfgs)
        if (!bound.count(name)) tops.push_back(q);
    if (tops.size() > 1) {
        std::cerr << "msim: several configs could be the top:";
        for (auto& t : tops) std::cerr << " " << t.substr(0, t.size() - 7);
        std::cerr << "; choose one with -top <config>\n";
        std::exit(2);
    }
    if (!tops.empty() || !comp.getRoot().topInstances.empty()) return tops;
    struct Inst : SyntaxVisitor<Inst> {
        std::set<std::string> names;
        void handle(const HierarchyInstantiationSyntax& h) {
            names.insert(std::string(h.type.valueText()));
            visitDefault(h);
        }
    } inst;
    for (auto& t : driver.syntaxTrees) t->root().visit(inst);
    std::set<std::string> seen;
    for (const auto* sym : comp.getDefinitions()) {
        using slang::ast::DefinitionKind;
        if (sym->kind != slang::ast::SymbolKind::Definition) continue;
        const auto& def = sym->as<slang::ast::DefinitionSymbol>();
        if (def.sourceLibrary.isDefault || inst.names.count(std::string(def.name))) continue;
        if (def.definitionKind != DefinitionKind::Module && def.definitionKind != DefinitionKind::Program) continue;
        if (!seen.insert(std::string(def.name)).second) continue;   // the first library that has it (33.6.1)
        tops.push_back(def.sourceLibrary.name + "." + std::string(def.name));
    }
    return tops;
}

// -saif with -saif_forward (IEEE 1801-2024 Annex J): an RTL forward file
// keeps only its mapped points (J.5); a library one adds the state- and
// path-dependent activity of each instance of its cells (J.3.6 to J.3.10, J.4).
static void writeForwardSaif(const saif::Db& db, const wave::Reader& wr, const std::vector<std::string>& files,
                             std::ostream& f) {
    saif::Forward lib, rtl;
    lib.lib = true;
    for (auto& p : files) {
        saif::Forward fw = saif::readForward(p);
        if (fw.lib) {
            for (auto& [n, c] : fw.cells) lib.cells[n] = std::move(c);
            lib.path = p;
        } else {
            if (rtl.path.empty()) rtl.path = p;
            for (auto& in : fw.insts) rtl.insts.push_back(std::move(in));
        }
    }
    if (!rtl.path.empty()) {
        if (!lib.cells.empty())
            std::cerr << "msim: -saif_forward: the RTL mapping of " << rtl.path
                      << " is written; library cells are not mapped points, so " << lib.path << " is not used\n";
        std::vector<std::string> warn;
        saif::rtlBackward(db, rtl, f, S.vcdTop, "msim", MINISIM_VERSION, warn);
        for (auto& w : warn) std::cerr << "msim: -saif_forward: " << w << "\n";
        return;
    }
    std::vector<saif::CellInst> insts;
    for (auto& [path, mod] : instCells()) {
        auto it = lib.cells.find(mod);
        if (it == lib.cells.end()) continue;
        saif::CellInst ci;
        ci.path = path;
        ci.cell = &it->second;
        std::string pre = path + ".";
        for (auto pi = portRecs().lower_bound(pre); pi != portRecs().end() && pi->first.compare(0, pre.size(), pre) == 0; ++pi) {
            std::string pin = pi->first.substr(pre.size());
            if (pin.find('.') == std::string::npos) ci.output[pin] = pi->second.dir == 1;
        }
        insts.push_back(std::move(ci));
    }
    std::vector<saif::CellActivity> acts(insts.size());
    uint64_t end = std::max<uint64_t>(wr.end, db.start);
    par::parallelFor(insts.size(), par::defaultThreads(), [&](size_t i) {
        acts[i] = saif::cellActivity(insts[i], wr, db.start, end);
    });
    std::map<std::string, size_t> at;
    for (size_t i = 0; i < insts.size(); i++) at[insts[i].path] = i;
    saif::WriteHooks h;
    h.cell = [&](const std::string& p) {
        auto it = at.find(p);
        return it == at.end() ? std::string() : insts[it->second].cell->name;
    };
    h.isPort = [&](const std::string& p, const std::string& net) {
        auto it = at.find(p);
        if (it == at.end()) return false;
        size_t br = net.find('[');
        return insts[it->second].output.count(br == std::string::npos ? net : net.substr(0, br)) > 0;
    };
    h.pin = [&](const std::string& p, const std::string& pin, std::ostream& os, const std::string& ind) {
        size_t i = at.at(p);
        auto& ports = insts[i].cell->ports;
        auto pd = std::find_if(ports.begin(), ports.end(), [&](auto& x) { return x.first == pin; });
        if (pd != ports.end()) saif::writePortDirectives(os, pd->second, acts[i].ports.at(pin), ind);
    };
    h.extra = [&](const std::string& p, std::ostream& os, const std::string& ind) {
        auto it = at.find(p);
        if (it != at.end()) saif::writeLeakage(os, *insts[it->second].cell, acts[it->second], ind);
    };
    saif::write(db, f, S.vcdTop, "msim", MINISIM_VERSION, &h);
}

static void usage() {
    std::cerr << "usage: msim [options] <files...>\n"
                 "  -top <name>    top-level module (repeatable)\n"
                 "  -vcd [<file>]  write a VCD waveform (default dump.vcd); a .fst name writes FST\n"
                 "  -saif [<file>] write switching activity as SAIF (default dump.saif), for mpower\n"
                 "  -restore <file> go back to a $save checkpoint (first option; also -r)\n"
                 "  -fork-runs <file> run the shared start once, fork one run per line at the first $save\n"
                 "  -fork-jobs <n>  forked runs at a time (default: the physical cores)\n"
#if MINISIM_VENDOR_COMPAT
                 "  -xrun ...      the rest is an xrun / irun command line (also when run as xrun or irun)\n"
#endif
                 "  -elab          stop after elaboration, before the run\n"
                 "  -profile [<file>] write where simulation time goes (default simprofile.txt)\n"
                 "  -saif_forward <file>  forward SAIF for -saif: library (SDPD) or RTL mapping\n"
                 "  +notimingcheck turn off timing checks ($setup, $hold, ...)\n"
                 "  -sdf [min|typ|max:]<inst>:<file>  annotate an SDF file before time 0\n"
                 "  +mindelays / +typdelays / +maxdelays  pick from min:typ:max delays\n"
                 "  -libmap <file>  library map (33.3); -L <lib> library search order\n"
                 "  +neg_tchk      allow negative $setuphold / $recrem limits, with delayed signals\n"
                 "  +pulse_r/<n> +pulse_e/<n>  pulse reject / error limits as n% of path delays\n"
                 "  +pulse_on_event / +pulse_on_detect, +showcancelled / +noshowcancelled  pulse styles\n"
                 "  -fst [<file>]  write an FST waveform (default dump.fst)\n"
                 "  -vcd-arrays [N]  also write unpacked array elements (memories) of up to N\n"
                 "                 elements each (default 1024) to the VCD or FST, as mem[3]\n"
                 "  -vcd-class [N]  also write the properties of the object each class handle\n"
                 "                 variable points to, as h.addr (x while h is null); handle\n"
                 "                 properties are followed N levels (default 1)\n"
                 "  -tr FILE       where $begin_transaction / $fsdbTrans_begin record their\n"
                 "                 transactions (default transactions.log; read with mdebug -tr)\n"
                 "  -vcd-sva       also write how many times each assertion and cover has\n"
                 "                 passed and failed, as a.passes and a.fails\n"
                 "  -vcd-power     with -upf: also write each power domain's simstate and each\n"
                 "                 supply net's state and voltage, as upf.PD.simstate, upf.VDD.mV\n"
                 "  -cov [<file>]  write line / branch / toggle / condition / FSM coverage (default cov.json);\n"
                 "                 see mcov\n"
                 "  -cov_metrics=<m>  the same, with only these code coverage metrics, joined by commas:\n"
                 "                 line, branch, cond, toggle, fsm, or all; covergroups and assertions\n"
                 "                 are always written\n"
                 "  -cov_scope <f> the part of the design whose code coverage is written (docs/COVERAGE.md)\n"
                 "  -cov_cond <m>  condition coverage modes, joined by commas: full (every combination of the\n"
                 "                 term values, up to 8 terms), allops (also & and | of one-bit operands)\n"
                 "  -maxtime <n>   stop after simulation time n (ticks, or with a unit: 3ms)\n"
                 "  -maxtime-status  exit status 4 when -maxtime ends a run with events pending\n"
                 "  -uvm-error-status  exit status 3 when UVM_ERROR or UVM_FATAL is reported\n"
                 "  -result <file> write the run's verdict as JSON\n"                 "  -i             interactive: run, step, stop on a signal, print (signals and class objects),\n"
                 "                 force, release, deposit; commands on the standard input (help lists them)\n"
                 "  -do <file>     the same, with the commands from a file; then the run goes on to its end\n"
                 "  -compile       generate C++, build it (<dir>/simv) and run it; works with -cov,\n"
                 "                 and reuses <dir>/simv while the design is unchanged\n"
                 "  -o <dir>       build directory for -compile (default msim.d)\n"
                 "  -cc <cxx>      C++ compiler for -compile (default $CXX, else c++)\n"
                 "  -cfiles <n>    -compile: build in up to n C++ files at once (default: one per core, 16 at most)\n"
                 "  -threads <n>   worker threads, or all (default: one per physical P core, max 8)\n"
                 "  -pin, -no-pin  pin worker threads to cores (default: yes, not under a VM)\n"
                 "  -cpuinfo       print the detected cores / SMT / P+E topology\n"
              << protfront::Options::help() <<
                 "  -x-assign 0     every X bit of a literal is 0 (not in ===, case patterns, ==?), as Verilator\n"
                 "  -x-initial 0    variables start at 0, not X, and level-sensitive always blocks run\n"
                 "                  once at time 0, as Verilator; with -x-assign 0 a design\n"
                 "                  runs as a 2-state model and -compile stays on its 2-state path\n"
                 "  -xprop[=merge|pessimistic|off]  X-propagation: an unknown if / case condition or clock edge\n"
                 "                 merges the branches instead of picking one (docs/XPROP.md)\n"
                 "  -xprop=<file>, -xprop-config <file>  X-propagation set per instance or module\n"
                 "                 (tree / instance / module {names} {xpropOn|xpropOff}; merge = ...)\n"
                 "  -xprop-report <file>  list every if / case / edge and whether it is merged\n"
                 "  -upf <file>    power-aware simulation with IEEE 1801 (UPF) power intent\n"
                 "  -upf_top <i>   the instance the UPF describes (default: set_design_top, else the top)\n"
                 "  -upf_verbose   print supply, power state and simstate changes\n"
                 "  -upf_cov <file>  low-power coverage report: power states, transitions, isolation, retention\n"
                 "  <file>.c       C or C++ for DPI-C imports; also -sv_lib / -sv_root / -dpi_header\n"
                 "  -mvp           add the virtual prototype layer (mvp_axil_slave and its runtime)\n"
                 "  -uvm           compile the Accellera UVM library from $UVM_HOME, with its C code\n"
                 "                 (-uvm_home <dir>: from <dir>; -uvmnodpi: without C, +define+UVM_NO_DPI)\n"
                 "  -vpi <lib>     load a VPI library before elaboration\n"
                 "  +define+N[=V]  +incdir+<dir>  -f <file>  -I <dir>  -D N[=V]\n"
                 "  -version       print the msim version\n"
                 "  -v <file>      read a library file (33.3.1; -v alone prints the version)\n"
                 "  --single-unit=false  give each file its own compilation unit (default: one unit, 3.12.1)\n"
                 "  --help-slang   list every front-end option\n";
}

static int msimMain(int argc, char** argv);
int main(int argc, char** argv) {
    if (argc == 3 && !std::strcmp(argv[1], "-compile-plan")) return runPlan(argv[2]);
    phaseMark("start");
    return runres::finish(msimMain(argc, argv));
}

static int msimMain(int argc, char** argv) {
    annexStartup(argc, argv);   // $reset / $restart run msim again (Annex D)
    std::atexit([] { g_framesDead = true; });   // before the kernel's waiting processes are destroyed
    { void* fr[1]; (void)backtrace(fr, 1); }   // backtrace() loads libgcc on its first call: not inside the handler
    static uintptr_t mainSp; { int here; mainSp = (uintptr_t)&here; }
    // A design that asks for more memory than there is (new[n] or a queue
    // with a huge n, often an unconstrained random size) is a run-time
    // error at its line, not an internal crash.
    std::set_terminate([] {
        if (auto e = std::current_exception()) {
            try { std::rethrow_exception(e); }
            catch (const std::bad_alloc&) {
                std::cout.flush();
                std::string w = "msim: error: out of memory" + runLocStr() +
                                ": the design asked for more memory than there is (a huge new[] or queue size?)\n";
                (void)!write(2, w.data(), w.size());
                _exit(1);
            } catch (...) {}
        }
        std::abort();
    });
    struct sigaction sa{};
    sa.sa_flags = SA_SIGINFO;
    sa.sa_sigaction = [](int sig, siginfo_t* si, void* uc) {   // say where, then stop
        std::string w = std::string(sig == SIGABRT ? "internal error: abort" : "internal error: crash") + runLocStr() + "\n";
        (void)!write(2, w.data(), w.size());
        // The fault address and key registers: tell a dead or clobbered frame
        // pointer (rbp/rdx garbage) from a stack overflow (addr near rsp) and a
        // worker reading the main thread's stack (rbp near mainsp).
        char b[256];
        int k = snprintf(b, sizeof b, "msim: signal %d addr %p tid %ld mainsp %#lx", sig, sig == SIGSEGV ? si->si_addr : nullptr,
                         (long)gettid(), (unsigned long)mainSp);
#if defined(__linux__) && defined(__x86_64__)
        const greg_t* r = static_cast<ucontext_t*>(uc)->uc_mcontext.gregs;
        k += snprintf(b + k, sizeof b - k, " rip %#llx rsp %#llx rbp %#llx rdx %#llx rax %#llx",
                      (unsigned long long)r[REG_RIP], (unsigned long long)r[REG_RSP], (unsigned long long)r[REG_RBP],
                      (unsigned long long)r[REG_RDX], (unsigned long long)r[REG_RAX]);
#else
        (void)uc;
#endif
        if (k > (int)sizeof b - 2) k = sizeof b - 2;
        b[k++] = '\n';
        (void)!write(2, b, k);
        // The native stack, for a report (addr2line -C -f -e msim <addr>):
        // a crash seen once under load is otherwise lost.
        void* fr[64];
        backtrace_symbols_fd(fr, backtrace(fr, 64), 2);
        _exit(139);
    };
    for (int sg : {SIGSEGV, SIGABRT}) sigaction(sg, &sa, nullptr);
#if MINISIM_VENDOR_COMPAT
    // Siemens vlib / vmap / vlog / vcom / vsim and Synopsys vlogan / vhdlan /
    // vcs / simv (mstep.inc): the analysis steps run there; vsim and simv
    // become an msim command line on the libraries' sources.
    mstep::Opts mo;
    std::vector<char*> margv;
    if (mstep::wanted(argc, argv, mo)) {
        if (mo.exitNow >= 0) return mo.exitNow;
        for (auto& s : mo.out) margv.push_back(s.data());
        margv.push_back(nullptr);
        argc = (int)margv.size() - 1;
        argv = margv.data();
        if (!mo.log.empty()) {
            xrun::Opts lo;
            lo.tool = mo.name;
            lo.log = mo.log;
            lo.appendLog = mo.appendLog;
            xrun::teeLog(lo);
        }
    }
    // xrun / irun command line (xrun.inc): translated to msim's options.
    xrun::Opts xo;
    std::vector<char*> xargv;
    if (xrun::wanted(argc, argv, xo)) {
        for (auto& s : xo.out) xargv.push_back(s.data());
        if (!xo.tclIn.empty()) {   // -input run.tcl: msim -do runs Tcl with the xrun commands (interactive.inc)
            if (!std::ifstream(xo.tclIn)) { std::cerr << xo.tool << ": cannot read " << xo.tclIn << "\n"; return 2; }
            static std::string doOpt = "-do";
            xargv.push_back(doOpt.data());
            xargv.push_back(xo.tclIn.data());
        }
        xargv.push_back(nullptr);
        argc = (int)xargv.size() - 1;
        argv = xargv.data();
        xrun::teeLog(xo);
    }
#endif
    // Pass 1: take msim's own options out; translate VCS spellings for slang.
    std::vector<std::string> fwd{argv[0]};
    std::vector<std::string> plusargs;
    uint64_t seed = 0;
    std::optional<std::string> vcdPath;
    int vcdClass = 0;   // -vcd-class [N]
    bool vcdSva = false, vcdPower = false;   // -vcd-sva, -vcd-power
    std::string saifPath;   // -saif: the waveform is summed into a SAIF file after the run
    bool saifTmp = false;   // ...and the waveform was only written for that
    std::vector<std::string> saifForward;   // -saif_forward (IEEE 1801-2024 Annex J)
    std::string covPath = "cov.json";
    uint64_t maxTime = ~0ULL;
    double maxTimeVal = 0;   // -maxtime with a unit: converted once the time precision is known
    std::optional<int> maxTimeExp;
    bool interactiveMode = false;   // -i / -do FILE
    std::string doPath;
    bool elabOnly = false;   // -elab: stop after elaboration (xrun -elaborate)
    bool strictDrivers = false;   // -strict-drivers: illegal variable drivers are errors
    bool parseOnly = false;  // -parse: stop after parsing (the analysis steps of mstep.inc)
    bool compiled = false, staticComb = true, staticSeq = true, staticPart = true, twoState = true, cycle = true;
    bool xAssign0 = false, xInitial0 = false;   // -x-assign 0, -x-initial 0
    int threads = defaultThreads();
    bool threadsGiven = false;
    std::string buildDir = "msim.d", opt;   // -O<n>; none: runCompiled picks
    std::string cc = std::getenv("CXX") ? std::getenv("CXX") : "c++";
    protfront::Options prot;
    std::string upfPath, powerTop;
    std::string xpropReport;
    bool powerTopSet = false, upfVerbose = false;
    std::string upfCov;   // -upf_cov: the low-power coverage report
    std::vector<std::string> svLibs, cFiles, soFiles;
    std::vector<std::string> vhdlFiles;
    std::string vhdlSv;
    bool vhdl4 = false;   // -vhdl4: VHDL std_logic with four values (faster; see vhdl::Translator::nine)
    std::vector<std::pair<std::string, std::string>> vpiLibs;   // -vpi lib:boot
    std::string svRoot, dpiHeader, cflags, ldflags;
    std::string uvmHome;    // -uvm / -uvm_home: a uvm-core checkout
    bool uvmWanted = false, uvmNoDpi = false;
    bool buildDirGiven = false;
#if MINISIM_VENDOR_COMPAT
    // Other simulators' spellings of msim's options (src/compat/msim_flags.inc).
    std::vector<std::string> nativeArgs = vendorflags::toNative(argc, argv);
    std::vector<char*> nativeArgv;
    for (auto& s : nativeArgs) nativeArgv.push_back(s.data());
    nativeArgv.push_back(nullptr);
    argc = (int)nativeArgs.size();
    argv = nativeArgv.data();
#endif
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) { std::cerr << "msim: " << a << " needs " << what << "\n"; std::exit(2); }
            return argv[++i];
        };
        if (a == "-h" || a == "--help" || a == "-help") { usage(); return 0; }
        // -v <file> names a library file (33.3.1, as in VCS and Xcelium);
        // -v alone prints the version.
        if (a == "-v" && i + 1 < argc && argv[i + 1][0] != '-') { fwd.push_back("-v"); fwd.push_back(argv[++i]); continue; }
        if (a == "-version" || a == "--version" || a == "-v") { version(); return 0; }
        if (a == "--help-slang") { fwd.push_back("--help"); continue; }
        if (a == "-top") { fwd.push_back("--top"); fwd.push_back(next("a module name")); continue; }
        if (a == "-sv") continue;
        if (a == "-compile") { compiled = true; continue; }
        if (a == "-elab") { elabOnly = true; continue; }
        if (a == "-strict-drivers") { strictDrivers = true; continue; }
        if (a == "-parse") { parseOnly = true; continue; }
        if (a == "-i") { interactiveMode = true; continue; }
        if (a == "-do") { doPath = next("a command file"); interactiveMode = true; continue; }
        if (a == "-no-static-comb") { staticComb = false; continue; }
        if (a == "-no-static-seq") { staticSeq = false; continue; }
        if (a == "-no-partition") { staticPart = false; continue; }
        if (a == "-no-2state") { twoState = false; continue; }
        if (a == "-2state-only") { g_codegenPure2 = true; continue; }
        if (a == "-x-assign" || a == "-x-initial" || a == "-x-assign=0" || a == "-x-initial=0") {   // Verilator's names
            bool init = a.rfind("-x-initial", 0) == 0;
            std::string v = a.find('=') != std::string::npos ? "0" : next("0 or keep");
            if (v != "0" && v != "keep") { std::cerr << "msim: " << a << " takes 0 or keep\n"; return 2; }
            (init ? xInitial0 : xAssign0) = v == "0";
            continue;
        }
        if (a == "-no-cycle") { cycle = false; continue; }
        if (a == "-noassert" || a == "-nosva") { Lowerer::noConcAssert() = true; continue; }
        if (a == "-xprop" || a == "-xprop=merge") { Lowerer::xpropMode() = 1; continue; }
        if (a == "-xprop=pessimistic") { Lowerer::xpropMode() = 2; continue; }
        if (a == "-xprop=off") { Lowerer::xpropMode() = 0; continue; }
        if (a.rfind("-xprop=", 0) == 0 || a == "-xprop-config") {   // a configuration file (docs/XPROP.md)
            std::string cfg = a == "-xprop-config" ? next("a file name") : a.substr(7);
            if (a != "-xprop-config" && !std::ifstream(cfg)) { std::cerr << "msim: bad " << a << " (merge, pessimistic, off or a configuration file)\n"; return 2; }
            std::string err = Lowerer::xpReadConfig(cfg);
            if (!err.empty()) { std::cerr << "msim: -xprop configuration " << cfg << ": " << err << "\n"; return 2; }
            continue;
        }
        if (a == "-xprop-report") { xpropReport = next("a file name"); continue; }
        if (a == "-no-pin") { g_pin = 0; continue; }
        if (a == "-pin") { g_pin = 1; continue; }
        if (a == "-cpuinfo") {
            const CpuTopo& t = cpuTopo();
            std::cout << t.describe() << "\ndefault -threads " << defaultThreads() << "\nplacement:";
            for (int c : t.order) std::cout << ' ' << c;
            std::cout << "\n";
            return 0;
        }
        if (a == "-threads") {
            threadsGiven = true;
            std::string n = next("a thread count");
            if (n == "all") { threads = maxThreads(); continue; }
            try { threads = std::stoi(n); }
            catch (...) { std::cerr << "msim: bad -threads " << n << "\n"; return 2; }
            if (threads < 1) { std::cerr << "msim: -threads must be at least 1\n"; return 2; }
            // More threads than hardware threads only adds waiting: a batch
            // cannot finish until a descheduled worker runs again.
            int hw = maxThreads();
            if (hw > 0 && threads > hw) {
                std::cerr << "msim: -threads " << threads << " is more than the " << hw
                          << " hardware threads; using " << hw << "\n";
                threads = hw;
            }
            continue;
        }
        if (a == "-o") { buildDir = next("a directory"); buildDirGiven = true; continue; }
        if (a == "-upf") { upfPath = next("a UPF file"); continue; }
        if (a == "-upf_top") { powerTop = next("an instance path"); powerTopSet = true; continue; }
        if (a == "-upf_verbose" || a == "+upf_verbose") { upfVerbose = true; continue; }
        if (a == "-upf_cov") { upfCov = next("a coverage report file"); continue; }
        if (a == "-cc") { cc = next("a compiler"); continue; }
        if (a == "-pgo-gen") { pgoMode() = 1; compiled = true; continue; }
        if (a == "-pgo-use") { pgoMode() = 2; compiled = true; continue; }
        if (a == "-cfiles") { g_cfiles = std::max(1, std::atoi(next("a file count").c_str())); continue; }
        if (a.size() == 3 && a[0] == '-' && a[1] == 'O' && std::isdigit((unsigned char)a[2])) { opt = a; continue; }
        if (prot.take(argc, argv, i)) continue;
        if (a == "+vcd") { vcdPath = "dump.vcd"; continue; }
        if (a == "+notimingcheck" || a == "+notimingchecks") { timingChecksOn() = false; continue; }
        if (a == "+mindelays" || a == "+typdelays" || a == "+maxdelays") {
            mtmSelect() = a[1] == 'm' && a[2] == 'i' ? 0 : a[1] == 't' ? 1 : 2;
            fwd.push_back("-T");
            fwd.push_back(mtmSelect() == 0 ? "min" : mtmSelect() == 1 ? "typ" : "max");
            continue;
        }
        if (a == "-sdf") {   // VCS: -sdf min|typ|max:instance:file
            std::string v = next("[min|typ|max:]instance:file");
            SdfRequest r;
            r.where = "-sdf " + v + ": ";
            r.cli = true;
            auto c1 = v.find(':');
            if (c1 != std::string::npos) {
                std::string m = v.substr(0, c1);
                if (m == "min" || m == "typ" || m == "max") {
                    r.mtm = m == "min" ? "MINIMUM" : m == "typ" ? "TYPICAL" : "MAXIMUM";
                    v = v.substr(c1 + 1);
                }
            }
            auto c2 = v.find(':');
            if (c2 == std::string::npos) { std::cerr << "msim: -sdf needs instance:file\n"; return 2; }
            r.scope = v.substr(0, c2);
            r.file = v.substr(c2 + 1);
            sdfRequests().push_back(r);
            continue;
        }
        if (a == "-libmap") { fwd.push_back("--libmap"); fwd.push_back(next("a library map file")); continue; }
        if (a == "+neg_tchk") { negTimingChecks() = true; continue; }
        if (a.rfind("+pulse_r/", 0) == 0 || a.rfind("+pulse_e/", 0) == 0) {   // 30.7.2
            std::string n = a.substr(9);
            char* end = nullptr;
            long p = std::strtol(n.c_str(), &end, 10);
            if (n.empty() || *end || p < 0 || p > 100) { std::cerr << "msim: " << a << ": the percentage is an integer from 0 to 100\n"; return 2; }
            (a[7] == 'r' ? pulseOpts().rejectPct : pulseOpts().errorPct) = (int)p;
            continue;
        }
        if (a == "+pulse_on_event" || a == "+pulse_on_detect") { pulseOpts().detect = a == "+pulse_on_detect"; continue; }   // 30.7.4.1
        if (a == "+showcancelled" || a == "+show_cancelled") { pulseOpts().showCancelled = 1; continue; }                   // 30.7.4.2
        if (a == "+noshowcancelled" || a == "+noshow_cancelled") { pulseOpts().showCancelled = 0; continue; }
        if (a == "+fst") { vcdPath = "dump.fst"; continue; }
        // Switching activity for power analysis (mpower): SAIF, T0/T1/TX/TC per bit.
        if (a == "-saif") {
            std::string_view nx = i + 1 < argc ? std::string_view(argv[i + 1]) : std::string_view();
            saifPath = nx.ends_with(".saif") ? argv[++i] : "dump.saif";
            continue;
        }
        if (a == "-saif_forward" && i + 1 < argc) {
            saifForward.push_back(argv[++i]);
            continue;
        }
        if (a == "-profile") {   // profile.hpp
            prof::P().on = true;
            if (i + 1 < argc && std::string_view(argv[i + 1]).ends_with(".txt")) prof::P().path = argv[++i];
            continue;
        }
        if (a == "-cov") {
            g_cov = true;
            if (i + 1 < argc && std::string_view(argv[i + 1]).ends_with(".json")) covPath = argv[++i];
            continue;
        }
        // -cov_metrics=line,branch,cond,toggle,fsm (or all): the code coverage
        // metrics written (src/cov_select.hpp). Covergroups and assertions are
        // always written.
        if (a.starts_with("-cov_metrics=")) {
            g_cov = true;
            uint32_t m = 0;
            std::string_view v = std::string_view(a).substr(13);
            for (size_t p = 0; p <= v.size();) {
                size_t q = std::min(v.find(',', p), v.size());
                std::string_view w = v.substr(p, q - p);
                if (w == "line") m |= covsel::LINE;
                else if (w == "branch") m |= covsel::BRANCH;
                else if (w == "cond") m |= covsel::COND;
                else if (w == "toggle") m |= covsel::TGL;
                else if (w == "fsm") m |= covsel::FSM;
                else if (w == "all") m |= covsel::ALL;
                else if (w == "none") {}
                else {
                    std::cerr << "msim: -cov_metrics: unknown metric '" << w << "' (line, branch, cond, toggle, fsm, all, none)\n";
                    return 2;
                }
                p = q + 1;
            }
            g_covSel.metrics = m;
            continue;
        }
        // -cov_scope <file>: the part of the design whose code coverage is written
        // (docs/COVERAGE.md).
        if (a == "-cov_scope" && i + 1 < argc) {
            std::string err;
            if (!g_covSel.read(argv[++i], err)) {
                std::cerr << "msim: -cov_scope: " << err << "\n";
                return 2;
            }
            for (auto& n : g_covSel.notes) std::cerr << "msim: " << n << "\n";
            g_covSel.notes.clear();
            if (g_covSel.allops) g_condAllops = true;
            continue;
        }
        if (a == "-cov_cond" && i + 1 < argc) {   // -cov_cond full,allops (std: the default)
            std::string_view v = argv[++i];
            while (!v.empty()) {
                size_t p = v.find(',');
                std::string_view w = v.substr(0, p);
                if (w == "full") g_condFull = true;
                else if (w == "allops") g_condAllops = true;
                else if (w != "std" && w != "basic") {
                    std::cerr << "msim: -cov_cond: unknown mode '" << w << "' (full, allops, std)\n";
                    return 2;
                }
                v = p == std::string_view::npos ? std::string_view() : v.substr(p + 1);
            }
            continue;
        }
        // -vcd-class [N]: class objects through handle variables, N levels deep (default 1).
        if (a == "-vcd-class" || a == "-fst-class") {
            vcdClass = 1;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9')
                vcdClass = std::max(1, std::atoi(argv[++i]));
            continue;
        }
        // -tr FILE: where $begin_transaction / $fsdbTrans_begin record (default transactions.log).
        if (a == "-tr" && i + 1 < argc) { trrec::path() = argv[++i]; setenv("MSIM_TR", argv[i], 1); continue; }
        // -vcd-sva / -vcd-power: assertion counts, power states and supplies as signals (statview.inc).
        if (a == "-vcd-sva" || a == "-fst-sva") { vcdSva = true; continue; }
        if (a == "-vcd-power" || a == "-fst-power") { vcdPower = true; continue; }
        // -vcd-arrays [N]: memories of up to N elements (default 1024) in the waveform.
        if (a == "-vcd-arrays" || a == "-fst-arrays") {
            S.dumpArrays = 1024;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9')
                S.dumpArrays = std::strtoull(argv[++i], nullptr, 10);
            continue;
        }
        // -vcd x.fst writes FST too: the file name picks the format.
        if (a == "-vcd" || a == "-fst") {
            std::string_view nx = i + 1 < argc ? std::string_view(argv[i + 1]) : std::string_view();
            if (nx.ends_with(".vcd") || nx.ends_with(".fst")) vcdPath = argv[++i];
            else vcdPath = a == "-fst" ? "dump.fst" : "dump.vcd";
            continue;
        }
        if (a == "-maxtime") {
            std::string n = next("a time");
            // a number of time-precision ticks, or with a unit: 3ms, 500ns, 1.5us
            try {
                size_t used = 0;
                double val = std::stod(n, &used);
                std::string u = n.substr(used);
                static const std::pair<const char*, int> units[] = {{"fs", -15}, {"ps", -12}, {"ns", -9}, {"us", -6}, {"ms", -3}, {"s", 0}};
                if (u.empty()) maxTime = std::stoull(n);
                else {
                    auto it = std::find_if(std::begin(units), std::end(units), [&](auto& x) { return u == x.first; });
                    if (it == std::end(units) || val < 0) throw std::invalid_argument(n);
                    maxTimeVal = val;
                    maxTimeExp = it->second;
                }
            }
            catch (...) { std::cerr << "msim: bad -maxtime " << n << " (a number, or with fs, ps, ns, us, ms or s)\n"; return 2; }
            continue;
        }
        if (a == "-result") { runres::R().path = next("a file name"); continue; }   // the run's verdict as JSON
        if (a == "-uvm-error-status") { runres::R().uvmStatus = true; continue; }   // exit 3 on UVM_ERROR / UVM_FATAL
        if (a == "-maxtime-status") { runres::R().limitStatus = true; continue; }   // exit 4 when -maxtime ends the run
        if (a == "-fork-runs") {   // fork one run per line at the first $save (docs/CHECKPOINT.md)
            annexd::forkRunsFile = next("a file of runs");
            std::atexit(forkRunsEnd);
            continue;
        }
        if (a == "-fork-jobs") {
            std::string n = next("a number of runs");
            char* e = nullptr;
            long v = strtol(n.c_str(), &e, 10);
            if (!e || *e || v < 1) { std::cerr << "msim: bad -fork-jobs " << n << "\n"; return 2; }
            annexd::forkJobs = (int)v;
            continue;
        }
        if (a == "-seed") {
            std::string n = next("a seed");
            try { seed = std::stoull(n); }
            catch (...) { std::cerr << "msim: bad -seed " << n << "\n"; return 2; }
            continue;
        }
        if (a.size() > 1 && a[0] == '+' && !slangPlus(a)) { plusargs.push_back(a.substr(1)); continue; }
        if (a == "-sv_lib") { svLibs.push_back(next("a library name")); continue; }
        if (a == "-sv_root") { svRoot = next("a directory"); continue; }
        if (a == "-sv_liblist") {   // J.4: "#!SV_LIBRARIES" then one library per line
            std::string f = next("a bootstrap file");
            std::ifstream in(f);
            if (!in) { std::cerr << "msim: cannot read " << f << "\n"; return 2; }
            std::string line;
            while (std::getline(in, line)) {
                size_t b = line.find_first_not_of(" \t\r"), e = line.find_last_not_of(" \t\r");
                if (b == std::string::npos || line[b] == '#') continue;
                svLibs.push_back(line.substr(b, e - b + 1));
            }
            continue;
        }
        if (a == "-dpi_header") { dpiHeader = next("a file name"); continue; }
        if (a == "-vpi") {   // a VPI library[:bootstrap] (36.9.1)
            std::string l = next("a VPI library");
            size_t c = l.rfind(':');
            std::string lib = c == std::string::npos ? l : l.substr(0, c), boot = c == std::string::npos ? "" : l.substr(c + 1);
            if (lib.find('/') == std::string::npos) lib = "./" + lib;
            vpiLibs.push_back({lib, boot});
            continue;
        }
        if (a == "-mvp") {   // the virtual prototype layer: mvp.sv and its runtime
            std::string d = mvpDir();
            std::error_code ec;
            if (!std::filesystem::exists(d + "/mvp.c", ec)) {
                std::cerr << "msim: -mvp cannot find the mvp runtime in " << d
                          << " (set $MINISIM_MVP)\n";
                return 2;
            }
            fwd.push_back(d + "/sv/mvp.sv");
            cFiles.push_back(d + "/mvp.c");
            continue;
        }
        if (a == "-uvm") { uvmHome = uvmHome.empty() && std::getenv("UVM_HOME") ? std::getenv("UVM_HOME") : uvmHome; uvmWanted = true; continue; }
        if (a == "-uvm_home") { uvmHome = next("a uvm-core directory"); uvmWanted = true; continue; }
        if (a == "-uvmnodpi") { uvmNoDpi = uvmWanted = true; continue; }
        if (a == "-CFLAGS") { cflags += " " + next("flags"); continue; }
        if (a == "-LDFLAGS") { ldflags += " " + next("flags"); continue; }
        if (a.size() && a[0] != '-' && hasExt(a, {".c", ".cc", ".cpp", ".cxx", ".C", ".o", ".a"})) { cFiles.push_back(a); continue; }
        if (a.size() && a[0] != '-' && hasExt(a, {".so"})) { soFiles.push_back(a); continue; }
        // VHDL sources (docs/VHDL.md): translated for the same engine after slang reads the SV files
        if (a.size() && a[0] != '-' && vhdl::isVhdlFile(a)) { vhdlFiles.push_back(a); continue; }
        if (a == "-vhdl-sv") { vhdlSv = next("a file name"); continue; }
        if (a == "-vhdl4") { vhdl4 = true; continue; }
        if (a == "-v93" || a == "-v2008" || a == "-vhdl2008" || a == "-v200x" || a == "-vhdl93" || a == "-vhdl87") continue;
        fwd.push_back(a);
    }
    if (uvmWanted) {   // -uvm: the package first, then its C code (regex, command line, HDL backdoor)
        if (uvmHome.empty() && std::getenv("UVM_HOME")) uvmHome = std::getenv("UVM_HOME");
        if (uvmHome.empty()) { std::cerr << "msim: -uvm needs $UVM_HOME or -uvm_home <dir>\n"; return 2; }
        std::string uvmSrc = uvmHome + "/src";
        std::error_code ec0;
        if (!std::filesystem::exists(uvmSrc + "/uvm_pkg.sv", ec0)) {
            std::cerr << "msim: no " << uvmSrc << "/uvm_pkg.sv (is " << uvmHome << " a uvm-core checkout?)\n";
            return 2;
        }
        fwd.insert(fwd.begin() + 1, {"+incdir+" + uvmSrc, uvmSrc + "/uvm_pkg.sv"});
        if (uvmNoDpi) fwd.push_back("+define+UVM_NO_DPI");
        else {
            std::string d = uvmDpiDir();
            std::error_code ec;
            if (!std::filesystem::exists(d + "/uvm_dpi_minisim.cc", ec)) {
                std::cerr << "msim: -uvm cannot find uvm_dpi_minisim.cc in " << d << " (set $MINISIM_UVM, or use -uvmnodpi)\n";
                return 2;
            }
            cFiles.push_back(d + "/uvm_dpi_minisim.cc");
            cflags += " -I" + shq(uvmSrc + "/dpi") + " -w";
        }
    }
    for (auto& l : svLibs) soFiles.push_back(svLibPath(svRoot, l));
    plusArgs() = plusargs;
    // -upf: package UPF (IEEE 1801-2024 11.2.4) goes in as one more source.
    std::string upfPkgFile;
    if (!upfPath.empty()) {
        char tmpl[] = "/tmp/msim_upf_pkgXXXXXX.sv";
        int fd = mkstemps(tmpl, 3);
        if (fd < 0) { std::cerr << "msim: cannot write the UPF package\n"; return 1; }
        std::string pkg = upf::svPackage();
        if (write(fd, pkg.data(), pkg.size()) != (ssize_t)pkg.size()) { std::cerr << "msim: cannot write the UPF package\n"; return 1; }
        close(fd);
        upfPkgFile = tmpl;
        fwd.insert(fwd.begin() + 1, upfPkgFile);
    }
    struct RmPkg { std::string f; ~RmPkg() { if (!f.empty()) std::remove(f.c_str()); } } rmPkg{upfPkgFile};
    // VHDL only: slang wants at least one SystemVerilog source; an empty one stands in
    std::string vhdlStub;
    if (!vhdlFiles.empty()) {
        char tmpl[] = "/tmp/msim_vhdlXXXXXX.sv";
        int fd = mkstemps(tmpl, 3);
        if (fd < 0) { std::cerr << "msim: cannot write a temporary file\n"; return 1; }
        close(fd);
        vhdlStub = tmpl;
        fwd.push_back(vhdlStub);
    }
    struct RmStub { std::string f; ~RmStub() { if (!f.empty()) std::remove(f.c_str()); } } rmStub{vhdlStub};
    // The language is IEEE 1800-2023 unless --std says otherwise (slang's
    // default is 1800-2017, which rejects e.g. weak_reference, 8.30).
    if (!saifForward.empty() && saifPath.empty()) saifPath = "dump.saif";   // -saif_forward implies -saif
    if (!saifPath.empty() && !vcdPath) {
#ifdef MINISIM_FST
        vcdPath = saifPath + ".tmp.fst";
#else
        vcdPath = saifPath + ".tmp.vcd";
#endif
        saifTmp = true;
    }
    // After the run: every value change of the waveform, summed per bit.
    auto writeSaif = [&]() -> bool {
        if (saifPath.empty()) return true;
        S.closeWaves();
        try {
            saif::Db db;
            wave::Reader wr;
            saif::load(*vcdPath, db, par::defaultThreads(), saifForward.empty() ? nullptr : &wr);
            std::ofstream f(saifPath);
            if (!f) throw saif::Error("cannot write " + saifPath);
            if (saifForward.empty()) {
                saif::write(db, f, S.vcdTop, "msim", MINISIM_VERSION);
            } else {
                writeForwardSaif(db, wr, saifForward, f);
            }
        } catch (const std::exception& e) {
            std::cerr << "msim: -saif: " << e.what() << "\n";
            return false;
        }
        if (saifTmp) std::remove(vcdPath->c_str());
        return true;
    };
    if (std::none_of(fwd.begin(), fwd.end(), [](const std::string& s) { return startsWith(s, "--std"); }))
        fwd.push_back("--std=1800-2023");
    if (seed) {   // the $urandom stream (18.13); $random keeps its own seed (Annex N)
        uint64_t st = (seed + 1) * 0x9E3779B97F4A7C15ull;
        urandomState() = st ? st : 1;
    }

    // Pass 2: slang parses, elaborates and reports diagnostics.
    slang::driver::Driver driver;
    driver.addStandardArgs();
    std::vector<const char*> cargv;
    for (auto& s : fwd) cargv.push_back(s.c_str());
    if (!driver.parseCommandLine((int)cargv.size(), cargv.data())) return 2;
    for (auto& s : fwd) if (s == "--help") { std::cout << driver.cmdLine.getHelpText("msim front end") << "\n"; return 0; }
    // Like VCS and Xcelium, a name may be used before its declaration
    // (--allow-use-before-declare=false turns this off).
    if (auto& f = driver.options.compilationFlags[slang::ast::CompilationFlags::AllowUseBeforeDeclare]; !f)
        f = true;
    // 3.12.1: the files of one command line make one compilation unit, as
    // in VCS, Xcelium and Verilator, so a `define or a $unit declaration in
    // one file is seen in the files after it, library files (-v, -y)
    // included. --single-unit=false gives each file its own unit.
    if (!driver.options.singleUnit) driver.options.singleUnit = true;
    if (!driver.options.librariesInheritMacros) driver.options.librariesInheritMacros = *driver.options.singleUnit;
    if (!driver.processOptions()) return 2;
    // 33.3.1.1: two cells with one name in one library are a warning, and
    // the last one encountered is the one used (slang keeps the later
    // definition first in its list). -Werror=duplicate-definition keeps
    // the error.
    {
        bool userSet = false;
        for (auto& s : fwd) userSet |= s.find("duplicate-definition") != std::string::npos;
        if (!userSet) driver.diagEngine.setSeverity(slang::diag::DuplicateDefinition, slang::DiagnosticSeverity::Warning);
    }
    // 7.4.6, 11.5.1: a select outside the declared range reads x and a write
    // to it does nothing (only the bits in range of a part select are
    // written). A constant one is legal code, so a warning, as other
    // simulators give; -Werror=range-oob / index-oob / range-width-oob keep
    // the error. An indexed part select wider than its vector is the same.
    {
        bool rangeSet = false, indexSet = false;
        for (auto& s : fwd) { rangeSet |= s.find("range-oob") != std::string::npos; indexSet |= s.find("index-oob") != std::string::npos; }
        if (!rangeSet) driver.diagEngine.setSeverity(slang::diag::RangeOOB, slang::DiagnosticSeverity::Warning);
        if (!indexSet) driver.diagEngine.setSeverity(slang::diag::IndexOOB, slang::DiagnosticSeverity::Warning);
        bool widthSet = false;
        for (auto& s : fwd) widthSet |= s.find("range-width-oob") != std::string::npos;
        if (!widthSet) driver.diagEngine.setSeverity(slang::diag::RangeWidthOOB, slang::DiagnosticSeverity::Warning);
        // A reversed constant part select (11.5.1: illegal) reads x; real
        // designs have one in a branch a parameter disables (`IS64 && v[31:34]`
        // with IS64 = 0). -Werror=range-select-reversed keeps the error.
        bool revSet = false;
        for (auto& s : fwd) revSet |= s.find("range-select-reversed") != std::string::npos;
        if (!revSet) driver.diagEngine.setSeverity(slang::diag::RangeSelectReversed, slang::DiagnosticSeverity::Warning);
    }

    // Protected envelopes (34): decrypt before slang reads the files, and
    // route diagnostics through the redacting client.
    protfront::ProtectedCode pc;
    if (!protfront::preload(driver, prot, pc, "msim")) return 1;
    if (pc.any()) {
        protfront::redact(driver, pc);
        hideSigIf() = [&pc](const slang::ast::Symbol& s) { return !pc.visible(s); };
        hideLocIf() = [&pc](slang::SourceLocation l) { return !pc.coverable(l); };
        hideMsgIf() = [&pc](slang::SourceLocation l) { return pc.hidden(l); };
    }
    // slang parses on a pool of one thread per CPU, and a pool that cannot
    // start all its threads ends the run (std::terminate). On a loaded
    // machine (many simulators at once, a container's thread limit) check
    // first that the threads can be had; if not, parse on this one.
    if (!driver.options.numThreads) {
        std::vector<std::thread> probe;
        bool ok = true;
        for (unsigned i = 1; ok && i < std::max(1u, std::thread::hardware_concurrency()); i++) {
            try { probe.emplace_back([] {}); }
            catch (const std::system_error&) { ok = false; }
        }
        for (auto& t : probe) t.join();
        if (!ok) driver.options.numThreads = 1;
    }
    if (!driver.parseAllSources()) return 1;
    // Library files (-v, -y; 33.3.1) in one compilation unit with the
    // sources, as VCS and Xcelium read them: after the sources, so they see
    // the sources' $unit declarations (a DPI import) as well as their macros,
    // and only for the modules the design instantiates: a library module
    // nothing uses is not elaborated or checked. The tops are those of the
    // sources alone.
    if (driver.options.singleUnit.value_or(false)) {
        auto& trees = driver.syntaxTrees;
        int mainK = -1, nMain = 0;
        std::vector<size_t> libK;
        for (size_t k = 0; k < trees.size(); k++) {
            const auto* lib = trees[k]->getSourceLibrary();
            if (lib && !lib->isDefault) continue;
            if (trees[k]->isLibraryUnit) libK.push_back(k);
            else { mainK = (int)k; nMain++; }
        }
        if (!libK.empty() && nMain == 1) {
            if (driver.options.topModules.empty()) {
                auto c0 = driver.createCompilation();
                for (const auto* inst : c0->getRoot().topInstances) driver.options.topModules.push_back(std::string(inst->name));
            }
            auto& sm = driver.sourceManager;
            std::vector<slang::SourceBuffer> bufs;
            auto add = [&](const std::shared_ptr<slang::syntax::SyntaxTree>& t) {
                // The ids are in the order the preprocessor took the buffers
                // up, which is the reverse of the files' order (a stack).
                auto ids = t->getSourceBufferIds();
                for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
                    if (sm.getIncludedFrom(*it).valid() || sm.getFullPath(*it).empty()) continue;   // an `include, a predefine
                    bufs.push_back(slang::SourceBuffer{sm.getSourceText(*it), trees[(size_t)mainK]->getSourceLibrary(), *it});   // one tree: one library
                }
            };
            add(trees[(size_t)mainK]);
            for (size_t k : libK) add(trees[k]);
            auto merged = slang::syntax::SyntaxTree::fromBuffers(bufs, sm, driver.createOptionBag());
            std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> keep;
            for (size_t k = 0; k < trees.size(); k++)
                if ((int)k == mainK) keep.push_back(merged);
                else if (std::find(libK.begin(), libK.end(), k) == libK.end()) keep.push_back(trees[k]);
            trees = std::move(keep);
            driver.options.compilationFlags[slang::ast::CompilationFlags::IgnoreUninstantiatedModules] = true;
        }
    }
    if (!vhdlFiles.empty()) {
        vhdl::Translator vtr;
        vtr.nine = !vhdl4;
        // Power-aware simulation replays and holds processes per domain, and
        // runs nothing in the static schedule: each process keeps its own #0.
        vtr.goStart = upfPath.empty();
        if (!vhdl::addVhdl(driver, vhdlFiles, vhdlSv, "msim", vtr)) return 1;
    }
    if (parseOnly) return driver.reportParseDiags() ? 0 : 1;
    {
        bool dupErr = false;
        for (auto& a : fwd) dupErr |= a.find("Werror=duplicate-definition") != std::string::npos;
        if (!dupErr) dropEarlierPackages(driver);
    }
    // A design element with no `timescale or timeunit, in a design where
    // others have one, gets 1ns/1ps instead of an error (--timescale sets
    // another default). A design with no timescale at all keeps 1ns/1ns.
    if (!driver.options.timeScale) {
        for (auto b : driver.sourceManager.getAllBuffers()) {
            std::string_view t = driver.sourceManager.getSourceText(b);
            if (t.find("`timescale") != t.npos || t.find("timeunit") != t.npos ||
                t.find("timeprecision") != t.npos) {
                driver.options.timeScale = "1ns/1ps";
                break;
            }
        }
    }

    // VPI (36.9.1): libraries load before elaboration, so the system tasks
    // and functions they register are known to it. The C files are built now
    // for that, unless -dpi_header asks for prototypes they may include.
    std::string userSo, earlyDir;
    bool earlyTmp = false, keepEarly = false;   // keepEarly: simv (-compile) loads the library from there
    if (!cFiles.empty() && dpiHeader.empty()) {
        earlyDir = buildDir;
        if (!buildDirGiven) {
            std::string t = (std::filesystem::temp_directory_path() / "msim-dpi-XXXXXX").string();
            if (!mkdtemp(t.data())) { std::cerr << "msim: cannot create a temporary directory\n"; return 1; }
            earlyDir = t;
            earlyTmp = true;
        }
        if (std::system(("mkdir -p " + shq(earlyDir)).c_str()) != 0) {
            std::cerr << "msim: cannot create " << earlyDir << "\n";
            return 1;
        }
        userSo = std::filesystem::absolute(earlyDir + "/dpi_user.so").string();
        if (!buildShared(cFiles, userSo, cflags, ldflags)) return 1;
    }
    vpi::st().argv.assign(argv, argv + argc);
    {
        std::vector<std::pair<std::string, std::string>> all = vpiLibs;
        if (!userSo.empty()) all.push_back({userSo, ""});
        for (auto& s : soFiles) all.push_back({s.find('/') == std::string::npos ? "./" + s : s, ""});
        for (auto& [lib, boot] : all) {
            std::string err;
            if (!vpi::load(lib, boot, err)) { std::cerr << "msim: VPI: " << err << "\n"; return 1; }
        }
    }

    auto comp = driver.createCompilation();
    // Without -top: a config on the command line names the top (33.5.4),
    // and with library maps a module in any library that nothing
    // instantiates is a top (23.3.1, 33.6.1); slang only looks in work.
    if (driver.options.topModules.empty()) {
        std::vector<std::string> tops = implicitTops(driver, *comp);
        if (!tops.empty()) {
            driver.options.topModules = tops;
            comp = driver.createCompilation();
        }
    }
    if (vpi::st().active) vpi::declare(*comp);
    vendor::declare(*comp);   // $fsdbDumpvars, $vcdpluson, $shm_probe, ... (after VPI: a real PLI library wins)
    driver.reportCompilation(*comp, /*quiet*/ true);
    if (!driver.reportDiagnostics(/*quiet*/ true)) return 1;
    // Illegal drivers, from slang's data-flow analysis. Of a net: a uwire
    // with several drivers (6.6.2), a net of a user-defined nettype without
    // a resolution function with several (6.6.7): errors. Of a variable:
    // continuous and procedural assignments (6.5), a variable an
    // always_comb / always_ff / always_latch writes written by another
    // process too (9.2.2.2, 9.2.2.3, 9.2.2.4): warnings, since much existing
    // code does it (an initial reset of an always_ff register) and other
    // simulators run it; -strict-drivers makes them errors, and adds several
    // continuous assignments to one variable (6.5). The slices of a variable that the instances of an instance
    // array drive are one driver each (23.3.3.5), not several.
    {
        using namespace slang;
        comp->freeze();
        analysis::AnalysisOptions ao;
        analysis::AnalysisManager am(ao);
        am.analyze(*comp);
        comp->unfreeze();
        // Where the instances of instance arrays connect their ports.
        struct ArrConns : ast::ASTVisitor<ArrConns, ast::VisitFlags::Symbols> {
            std::vector<SourceRange> r;
            void add(const ast::InstanceArraySymbol& a) {
                if (const auto* sx = a.getSyntax()) r.push_back(sx->sourceRange());
                for (const ast::Symbol* e : a.elements) {
                    if (e->kind == ast::SymbolKind::InstanceArray) add(e->as<ast::InstanceArraySymbol>());
                    if (e->kind != ast::SymbolKind::Instance) continue;
                    for (const ast::PortConnection* c : e->as<ast::InstanceSymbol>().getPortConnections())
                        if (c) if (const ast::Expression* x = c->getExpression()) r.push_back(x->sourceRange);
                }
            }
            void handle(const ast::InstanceArraySymbol& a) { add(a); visitDefault(a); }
        } arr;
        bool anyVar = false;
        for (const Diagnostic& d : am.getDiagnostics())
            if (d.code == diag::MultipleContAssigns) { anyVar = true; break; }
        if (anyVar) comp->getRoot().visit(arr);
        auto inArr = [&](SourceLocation l) {
            for (auto& sr : arr.r)
                if (sr.start().buffer() == l.buffer() && sr.start() <= l && l <= sr.end()) return true;
            return false;
        };
        bool bad = false;
        for (const Diagnostic& d : am.getDiagnostics()) {
            bool net = d.code == diag::MultipleUWireDrivers || d.code == diag::MultipleUDNTDrivers;
            bool var = d.code == diag::MultipleContAssigns || d.code == diag::MixedVarAssigns || d.code == diag::MultipleAlwaysAssigns;
            if (!net && !var) continue;
            // Several continuous assignments to a variable are common for a
            // tristate bus declared logic, which msim resolves like a wire:
            // reported only with -strict-drivers.
            if (d.code == diag::MultipleContAssigns && !strictDrivers) continue;
            if (d.code == diag::MultipleContAssigns && inArr(d.location)) {
                bool all = true;   // every other driver an instance of an array, too
                for (auto& n : d.notes) if (n.location != SourceLocation::NoLocation && !inArr(n.location)) all = false;
                if (all) continue;
            }
            if (var) driver.diagEngine.setSeverity(d.code, strictDrivers ? DiagnosticSeverity::Error : DiagnosticSeverity::Warning);
            driver.diagEngine.issue(d);
            if (net || strictDrivers) bad = true;
        }
        if (!driver.reportDiagnostics(/*quiet*/ true) || bad) return 1;
    }

    // The VCD's root scope is the top module (several tops: "top").
    if (auto tops = comp->getRoot().topInstances; tops.size() == 1) S.vcdTop = std::string(tops[0]->name);

    // -upf: the power intent is read now; its bind_checker commands (IEEE
    // 1801-2024 6.12) become bind directives, and the design is elaborated
    // again with them.
    if (!upfPath.empty()) {
        auto& rt = upfrt::rt();
        try {
            upf::DesignView dv = upf::designView(*comp);
            upf::loadWithDesign(rt.m, upfPath, *comp, dv, powerTop, powerTopSet);
            rt.lrec.attrs = upfHdlAttrs(*comp);
            rt.m.addHdlAttrs(rt.lrec.attrs);   // (* UPF_... *) in the HDL (5.6)
            rt.lrec.path = upfPath;   // msim -compile: simv reads the file again (Rt::readSnapshot)
            rt.lrec.topFixed = powerTopSet;
            rt.lrec.dv = dv;
            // the simulation top: a checker module nothing instantiates yet is a top too
            std::string simTop = S.vcdTop;
            {
                std::set<std::string> checkers;
                for (auto& b : rt.m.bindCheckers) checkers.insert(b.module);
                for (auto& [n, v] : rt.m.vcms)   // and so is a model VCM's module (6.30.9)
                    if (v.kind == upf::Vcm::Model) checkers.insert(v.model.substr(v.model.rfind('.') == std::string::npos ? 0 : v.model.rfind('.') + 1));
                for (auto& rm : rt.m.retModels)   // and a retention model (6.39)
                    checkers.insert(rm.model.substr(rm.model.rfind('.') == std::string::npos ? 0 : rm.model.rfind('.') + 1));
                for (auto& im : rt.m.ifcModels)   // and an isolation model (6.62)
                    checkers.insert(im.model.substr(im.model.rfind('.') == std::string::npos ? 0 : im.model.rfind('.') + 1));
                std::vector<std::string> real;
                for (auto* t : comp->getRoot().topInstances)
                    if (!checkers.count(std::string(t->getDefinition().name))) real.push_back(std::string(t->name));
                if (real.size() == 1) simTop = real[0];
            }
            // function and model VCMs (6.30.8, 6.30.9) are placed in the design too
            std::string vcmText = rt.m.connectVcm.empty() ? std::string() : rt.vcmSource(*comp, simTop);
            vcmText += rt.m.retModels.empty() ? std::string() : rt.retModelSource(*comp, simTop);   // map_retention_cell -lib_model_name (6.39)
            vcmText += rt.m.ifcModels.empty() ? std::string() : rt.ifcModelSource(*comp, simTop);   // use_interface_cell -force_function (6.62)
            if (!rt.m.bindCheckers.empty() || !vcmText.empty()) {
                static std::string bindText;
                bindText = (rt.m.bindCheckers.empty() ? std::string() : rt.m.bindSource(simTop)) + vcmText;
                if (upfVerbose) std::cout << "UPF: " << bindText;
                driver.syntaxTrees.push_back(slang::syntax::SyntaxTree::fromText(bindText, driver.sourceManager, "upf_bind_checker.sv", "",
                                                                                 driver.createOptionBag()));
                comp = driver.createCompilation();
                if (vpi::st().active) vpi::declare(*comp);
                vendor::declare(*comp);
                driver.reportCompilation(*comp, /*quiet*/ true);
                if (!driver.reportDiagnostics(/*quiet*/ true)) return 1;
                if (auto tops = comp->getRoot().topInstances; tops.size() == 1) S.vcdTop = std::string(tops[0]->name);
            }
        } catch (const std::exception& ex) {
            std::cerr << "msim: UPF: " << ex.what() << "\n";
            return 1;
        }
    }

    // Pass 3: lower to the process IR and run on the kernel.
    LowerResult lowered;
    try {
        lowered = lower(*comp,
                        [](const std::string& n, int w, bool net) { return S.sig(n, w, net); },
                        [](int s) { return S.newDriver(s); });
    } catch (const std::exception& ex) {
        // The message may name something declared in protected code.
        if (pc.any()) std::cerr << "msim: the design (which has protected code) uses a construct msim cannot simulate yet; details hidden\n";
        else std::cerr << "msim: " << ex.what() << "\n";
        return 1;
    }
    timeFmt().tickExp = timeFmt().units = lowered.precExp;   // %t defaults (20.4.3)
    if (maxTimeExp) maxTime = (uint64_t)std::llround(maxTimeVal * std::pow(10.0, *maxTimeExp - lowered.precExp));
    if (elabOnly) { std::cout << "msim: elaborated " << lowered.procs.size() << " processes; not run (-elab)\n"; return 0; }
    if (g_cov) {   // FSM coverage: the kernel records the state registers' values
        std::vector<int> watch;
        std::vector<char> hot;
        for (auto& d : fsmDefs()) { watch.push_back(d.sig); hot.push_back(d.onehot); }
        S.fsmWatch(watch, hot);
    }
    if (!xpropReport.empty()) {   // -xprop-report: what is merged, what is not and why
        std::ofstream f(xpropReport);
        if (!f) { std::cerr << "msim: cannot write " << xpropReport << "\n"; return 1; }
        size_t ok = 0;
        for (auto& r : Lowerer::xpReport()) ok += r.ok;
        f << "xprop " << (Lowerer::xpropMode() == 2 ? "pessimistic" : Lowerer::xpropMode() == 1 ? "merge" : "off") << ": "
          << ok << " of " << Lowerer::xpReport().size() << " if / case / edge constructs merged\n";
        for (auto& r : Lowerer::xpReport())
            f << r.where << r.what << (r.ok ? ": merged" : ": not merged, it holds " + r.why) << "\n";
    }
    if (!upfPath.empty()) {   // power-aware simulation (IEEE 1801-2024 9)
        auto& rt = upfrt::rt();
        rt.verbose = upfVerbose;
        rt.covPath = upfCov;
        try {
            rt.m.resolveApplies([](const std::string& mod) {   // apply_power_model without -elements (6.9)
                std::vector<std::string> r;
                std::string pre = S.vcdTop.empty() ? "" : S.vcdTop + ".";
                for (auto& [full, m] : instCells())
                    if (m == mod && full.compare(0, pre.size(), pre) == 0) r.push_back(full.substr(pre.size()));
                upfrt::rt().lrec.applies[mod] = r;
                return r;
            });
            rt.bind(lowered);
        } catch (const std::exception& ex) {
            std::cerr << "msim: UPF: " << ex.what() << "\n";
            return 1;
        }
        // Power gating keeps the processes it can gate, and those that run
        // UPF code, on the interpreter (upfPinned); the rest is planned and
        // runs on several threads. MSIM_UPF_SERIAL=1 runs it all serially.
        if (std::getenv("MSIM_UPF_SERIAL")) {
            staticComb = staticSeq = staticPart = false;
            threads = 1;
        }
        // -compile: simv runs the same runtime from a snapshot of it (upf_rt.inc).
        if (std::string gap = rt.simvGap(); compiled && !gap.empty()) {
            std::cerr << "msim: -compile: " << gap << " in the power intent is not compiled yet; using the interpreter\n";
            compiled = false;
        }
    }
    if (usesForce()) staticPart = false;   // a forced signal must see every write (10.6)
    if (lowered.procs.empty()) {
        // Nothing to schedule: the simulation ends at time 0 (4.4.1).
        std::cerr << "msim: note: design has no processes; simulation ends at time 0\n";
        return 0;
    }

    for (int id : hiddenSigs()) S.sigs[(size_t)id].hide = true;
    // With protected IP in the design, the lowering's temporaries (_tf...)
    // stay out of the waveform: one may hold a value computed inside the IP
    // (an argument of the IP's own system task call).
    if (hideSigIf())
        for (auto& g : S.sigs) {
            size_t dot = g.name.rfind('.');
            if (g.name.compare(dot == std::string::npos ? 0 : dot + 1, 3, "_tf") == 0) g.hide = true;
        }

    // DPI-C (35): write the header, build the C code and the export stubs,
    // load the libraries, and resolve the imports.
    if (!lowered.dpi.empty() || !cFiles.empty() || !soFiles.empty()) {
        dpi::collectExports(lowered);
        if (!dpiHeader.empty()) {
            std::ofstream h(dpiHeader);
            h << dpi::header(lowered.dpi);
            if (!h) { std::cerr << "msim: cannot write " << dpiHeader << "\n"; return 1; }
        }
        std::vector<std::string> libs;
        bool needDir = !dpi::st().exports.empty() || !cFiles.empty();
        // Without -o the C build goes to a private temporary directory, so
        // runs in the same directory do not share (or race on) one library.
        std::string dpiDir = buildDir;
        bool tmpDir = false;
        if (needDir && !buildDirGiven) {
            std::string t = (std::filesystem::temp_directory_path() / "msim-dpi-XXXXXX").string();
            if (!mkdtemp(t.data())) { std::cerr << "msim: cannot create a temporary directory\n"; return 1; }
            dpiDir = t;
            tmpDir = true;
        }
        const std::string& buildDir = dpiDir;
        if (needDir && std::system(("mkdir -p " + shq(buildDir)).c_str()) != 0) {
            std::cerr << "msim: cannot create " << buildDir << "\n";
            return 1;
        }
        if (!dpi::st().exports.empty()) {   // C calls these, so they load first
            std::string c = buildDir + "/dpi_exports.c", so = buildDir + "/dpi_exports.so";
            std::ofstream f(c);
            f << dpi::exportStubs(dpi::st().exports);
            f.close();
            if (!buildShared({c}, so, "", "")) return 1;
            libs.push_back(std::filesystem::absolute(so).string());
        }
        if (!userSo.empty()) {
            libs.push_back(userSo);
        } else if (!cFiles.empty()) {
            std::string so = buildDir + "/dpi_user.so";
            if (!buildShared(cFiles, so, cflags, ldflags)) return 1;
            libs.push_back(std::filesystem::absolute(so).string());
        }
        for (auto& s : soFiles) libs.push_back(s.find('/') == std::string::npos ? "./" + s : s);
        std::string err;
        bool ok = dpi::setup(lowered, libs, err);
        // -compile: simv calls the import functions itself (codegen.hpp
        // dpiCall) and loads these libraries, so they stay on disk.
        // Exports (C calling SV) are not compiled yet.
        if (compiled && !dpi::st().exports.empty() && !needMix("DPI-C exports")) {
            std::cerr << "msim: -compile: DPI-C exports are not compiled yet; using the interpreter\n";
            compiled = false;
        }
        if (compiled) {
            for (auto& l : libs) compileDpiLibs().push_back(std::filesystem::absolute(l).string());
            keepEarly = true;
        }
        if (tmpDir && !compiled) { std::error_code ec; std::filesystem::remove_all(dpiDir, ec); }   // the libraries stay mapped
        if (!ok) { std::cerr << "msim: DPI: " << err << "\n"; return 1; }
    }
    if (compiled && interactiveMode) {
        std::cerr << "msim: -compile: the interactive mode is not compiled yet; using the interpreter\n";
        compiled = false;
    }
    if (compiled && (!pathRecs().empty() || !sdfRequests().empty() || sdfAtRunTime()) && !needMix("specify paths, SDF")) {
        std::cerr << "msim: -compile: specify path delays and SDF annotation are not compiled yet; using the interpreter\n";
        compiled = false;
    }
    if (earlyTmp && !keepEarly) { std::error_code ec; std::filesystem::remove_all(earlyDir, ec); }   // the library stays mapped

    // A context import may call VPI (35.5.3), as UVM's HDL backdoor does:
    // VPI's object model is then set up as for a VPI library.
    for (const auto& f : lowered.dpi)
        if (f->context) vpi::st().active = true;
    // VPI: callbacks and calltf routines may touch any signal at any time,
    // so the design runs on one thread in the interpreter, every process
    // scheduled the plain way.
    if (vpi::st().active) {
        if (compiled && !needMix("VPI")) {
            std::cerr << "msim: -compile: VPI is not compiled yet; using the interpreter\n";
            compiled = false;
        }
        staticComb = staticSeq = staticPart = false;
        threads = 1;
    }
    // SDF DEVICE may give gates new delays (32.4.1): their drivers then
    // run the plain way.
    if ((!sdfRequests().empty() || sdfAtRunTime()) && !gateRecs().empty()) staticComb = staticSeq = false;
    // Paths, SDF and gate delays (30-32) act on drivers; tran and net kinds
    // resolve them: those designs keep every driver.
    // $dumpports (21.7.4.3) tells which side of a port drives it: every
    // continuous driver keeps its slot, and its instance is recorded.
    bool dumpPorts = false;
    {
        auto scan = [&](const Prog& p) {
            for (const Instr& i : p.code) if (i.k == IK::Dump && i.dcmd == DC_PORTS) dumpPorts = true;
        };
        for (auto& lp : lowered.procs) scan(lp.prog);
        for (auto& sp : lowered.subs) if (sp) scan(*sp);
        if (dumpPorts)
            for (auto& lp : lowered.procs)
                for (const Instr& i : lp.prog.code) {
                    if (i.k != IK::Assign || i.drv < 0 || i.sig < 0 || (size_t)i.sig >= S.sigs.size()) continue;
                    auto& v = S.drvScope[i.sig];
                    if (v.size() <= (size_t)i.drv) v.resize((size_t)i.drv + 1);
                    v[(size_t)i.drv] = lp.scope;
                }
    }
    phaseMark("elaborated");
    if (xAssign0) { xAssignZero(lowered); g_oobZero = true; }
    if (xInitial0) { xInitialZero(lowered); g_xInit0 = true; }
    if (staticComb && !vpi::st().active && !g_upf && pathRecs().empty() && sdfRequests().empty() && !sdfAtRunTime() &&
        !dumpPorts && !annexDUsed())   // $countdrivers counts the drivers themselves (D.2)
        mergePartialDrivers(lowered);   // a gate or delayed assign keeps only its own net's drivers (i.gate)
    phaseMark(" partial drivers merged");
    if (!vpi::st().active && !g_upf && !g_cov && !std::getenv("MSIM_NOEMPTYCALL")) dropEmptyCalls(lowered);
    if (staticComb && !vpi::st().active && !g_upf && !g_cov && !std::getenv("MSIM_NOATSTAR")) rotateAtStar(lowered, compiled);
    if (xInitial0) levelBlocksAtZero(lowered);
    phaseMark(" empty calls, @*");
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOUNROLL") &&
        !std::getenv("MSIM_NOSUBUNROLL"))
        unrollSeqLoops(lowered, true, true);
    if (staticComb && !vpi::st().active && !g_upf && !g_cov && !std::getenv("MSIM_NOINLINE")) inlineCombCalls(lowered);
    phaseMark(" comb calls inlined");
    if (staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOUNROLL"))
        unrollSeqLoops(lowered, true);
    phaseMark("inline/unroll");
    if (staticComb && !vpi::st().active && !g_upf && !g_cov) splitCombBlocks(lowered);
    phaseMark("split comb");
    if (staticSeq && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOUNROLL")) unrollSeqLoops(lowered);
    if (staticSeq && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOARRFIX")) fixArrayNbas(lowered);
    if (staticSeq && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !vcdPath && !std::getenv("MSIM_NOSEQTMP")) localizeSeqBlocking(lowered);   // -cov counts each branch once   // -no-static-comb keeps them, as the reference
    // Fallbacks to the interpreter, before the rewrites only -compile makes.
    // Generated C++ would hold the protected design in the clear.
    if (compiled && pc.any()) {
        std::cerr << "msim: -compile: the design has protected code; using the interpreter\n";
        compiled = false;
    }
    if (compiled && timingChecksOn() && !timingChecks().empty() && !needMix("timing checks")) {
        std::cerr << "msim: -compile: timing checks are not compiled yet; using the interpreter\n";
        compiled = false;
    }
    if (compiled && prof::P().on) {
        std::cerr << "msim: -compile: -profile times the interpreter; using it\n";
        compiled = false;
    }
    bool anyReactive = false;
    for (auto& lp : lowered.procs) anyReactive |= lp.reactive;
    if (compiled && (lowered.programs || anyReactive) && !needMix("programs")) {
        std::cerr << "msim: -compile: programs and checkers are not compiled yet; using the interpreter\n";
        compiled = false;
    }
    if (compiled && vcdClass) {
        std::cerr << "msim: -compile: -vcd-class needs the interpreter; using it\n";
        compiled = false;
    }
    if (g_vendorWave() & 1) vcdSva = true;   // $fsdbDumpSVA, "+sva"
    if (g_vendorWave() & 2) vcdPower = true;   // $fsdbDumpvars(..., "+power")
    if (compiled && (vcdSva || vcdPower)) {
        std::cerr << "msim: -compile: " << (vcdSva ? "assertions" : "power states") << " in the waveform need the interpreter; using it\n";
        compiled = false;
    }
    // A net a continuous assignment drives starts at x, not z: that it
    // takes its driver's value is no event when the value is x, so a
    // process waiting on the net (an always @(a or b) whose inputs are all
    // still x) does not run at time 0, as other simulators have it. A
    // driver that gives a constant or z still changes it then. Undriven
    // nets stay z.
    // Not in a design with timing (module paths, timing checks, SDF) or VPI:
    // there a net keeps its z until its drivers run, as the clause 30 to 32
    // and 38 tests have it.
    if (!getenv("MSIM_NETZ0") && pathRecs().empty() && timingChecks().empty() && sdfRequests().empty() && !sdfAtRunTime() &&
        !vpi::st().active) {
        std::set<int> touched, changed;
        auto xbits = [](Val r, int hi, int lo) {   // the z bits of [hi:lo] become x
            if (hi >= r.w) hi = r.w - 1;
            if (r.w <= 64 && r.hi.empty()) {
                uint64_t m = (hi - lo + 1 >= 64 ? ~0ULL : ((1ULL << (hi - lo + 1)) - 1)) << lo;
                r.z &= ~m;
                return r;
            }
            for (int b = lo; b <= hi; b++) {
                Val k = v_slice(r, b, b);
                if (k.z & 1) { k.z = 0; r = v_insert(r, k, b, b); }
            }
            return r;
        };
        for (auto& lp : lowered.procs) {
            if (lp.kind != "assign") continue;
            for (auto& i : lp.prog.code) {
                if (i.k != IK::Assign || i.sig < 0 || (size_t)i.sig >= S.sigs.size() || i.bidx || i.arr || i.dyn >= 0 || !i.dly.empty()) continue;
                auto& g = S.sigs[(size_t)i.sig];
                if (!g.net || g.kind != NR_WIRE || g.val.real) continue;
                int hi = i.hi >= 0 ? i.hi : g.w - 1, lo = i.hi >= 0 ? i.lo : 0;
                if (i.drv >= 0 && (size_t)i.drv < g.drv.size()) { g.drv[i.drv].v = xbits(g.drv[i.drv].v, hi, lo); touched.insert(i.sig); }
                else if (i.drv < 0) g.val = xbits(g.val, hi, lo);
                changed.insert(i.sig);
            }
        }
        for (int s : touched) { auto& g = S.sigs[s]; g.val = resolveDrives(g.drv.data(), g.drv.size(), g.w); }
        netXInit() = std::move(changed);
    }
    netXInit().insert(openZero().begin(), openZero().end());
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOWIRESUB"))
        substituteWires(lowered);
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOCYCMERGE"))
        mergeCombCycles(lowered);
    phaseMark("seq rewrites/cycles");
    Plan pl = plan(lowered, staticComb, staticSeq);
    phaseMark("plan");
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOCONST")) {
        size_t nk = propagateConstants(lowered, pl);
        if (std::getenv("MSIM_WHYCONST")) std::fprintf(stderr, "constants: %zu signals\n", nk);
    }
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOSIMP")) {
        exprsimp::Stats st = simplifyExprs(lowered, pl);
        if (std::getenv("MSIM_WHYSIMP")) std::fprintf(stderr, "simplified: %zu rewrites\n", st.rewrites);
    }
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOCONSTSEL")) {
        size_t n = constSelects(lowered, pl);
        if (std::getenv("MSIM_WHYCONST")) std::fprintf(stderr, "constant selects: %zu writes\n", n);
    }
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOFULLPART")) {
        size_t n = fullParts(lowered, pl);
        if (std::getenv("MSIM_WHYCONST")) std::fprintf(stderr, "full-width part NBAs: %zu\n", n);
    }
    if (compiled && staticComb && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOBITRUNS")) {
        size_t n = mergeBitRuns(lowered, pl);
        if (std::getenv("MSIM_WHYCONST")) std::fprintf(stderr, "bit runs: %zu one-bit copies merged\n", n);
    }
    phaseMark("constants/simplify");
    // A testbench's clocked block with $display / $finish: a clocked
    // process of the compiled model too (the interpreter keeps it a coroutine).
    Plan plC = pl;
    if (compiled && staticSeq && !vpi::st().active && !g_upf && !g_cov && !Lowerer::xpropMode() && !std::getenv("MSIM_NOSEQSYS"))
        for (size_t i = 0; i < lowered.procs.size(); i++)
            if (plC.rank[i] < 0 && !plC.seq[i] && lowered.procs[i].program < 0 && !lowered.procs[i].reactive && !upfPinned(lowered.procs[i].prog) &&
                seqShape(lowered.procs[i].prog, plC.ev[i], true))
                plC.seq[i] = 1;
    // A large design: the elaborated slang AST (XiangShan: 3.6 GB) is not
    // read again by codegen or the compiled run, only by VPI, -vcd-class and
    // msim -i. Freed before codegen, whose text needs the memory.
    if (compiled && comp && !vpi::st().active && !vcdClass && !interactiveMode && !std::getenv("MSIM_KEEPAST") &&
        (rssGB() > 4 || std::getenv("MSIM_FREEAST"))) {
        comp.reset();
        driver.syntaxTrees.clear();
        malloc_trim(0);
        phaseMark("slang AST freed");
    }
    if (compiled) {
        runres::R().phase = 1;   // simv reports its UVM counts and -maxtime back (-runstate)
        runres::R().compiledMode = true;
        g_workAfterRun = !saifPath.empty() || !runres::R().path.empty();
        int st = runCompiled(lowered, buildDir, cc, opt, vcdPath, maxTime, plC, threads, staticPart, twoState, cycle,
                             seed, covPath);
        if (st >= 0) {
            if (g_cov && !writeCoverage(covPath, lowered, S.vcdTop)) {
                std::cerr << "msim: cannot write " << covPath << "\n";
                return 1;
            }
            if (!writeSaif()) return 1;
            return st;
        }
        runres::R().phase = 0;   // run here: interpreted, or mixed (-2)
        runres::R().compiledMode = false;
    }

    S.vcdPath = vcdPath.value_or("");
    S.timescale = lowered.timescale();
    for (auto& [s, d] : lowered.netDelays) S.netDelay[s] = d;
    for (auto& t : lowered.trireg) {   // 28.16.2, Annex E
        if (t.charge != STR_MEDIUM) S.charge[t.sig] = t.charge;
        if (t.decays) S.decay[t.sig] = Sim::Decay{t.decay, 0, true};
    }
    for (auto& t : lowered.trans) S.addTran(t.a, t.b, t.resist, t.aLo, t.bLo, t.w);
    for (auto& m : lowered.mos) S.addMos(m.out, m.drv, m.src, m.bit, m.resist, m.part);   // 28.13
    if (!lowered.portStr.empty()) {   // one-bit port connections that pass on a strength other than strong (23.3.3.7)
        std::vector<char> weak(S.sigs.size(), 0);
        for (auto& [s, k] : lowered.netKinds) if (k != NR_WIRE) weak[(size_t)s] = 1;
        for (auto& m : lowered.mos) weak[(size_t)m.out] = 1;
        for (auto& t : lowered.trans) weak[(size_t)t.a] = weak[(size_t)t.b] = 1;
        for (auto& lp : lowered.procs)
            for (auto& i : lp.prog.code)
                if (i.drv >= 0 && i.sig >= 0 && (i.s0 != STR_STRONG || i.s1 != STR_STRONG)) weak[(size_t)i.sig] = 1;
        std::vector<char> used(lowered.portStr.size(), 0);
        for (bool more = true; more;) {
            more = false;
            for (size_t k = 0; k < lowered.portStr.size(); k++) {
                auto& m = lowered.portStr[k];
                if (used[k] || !weak[(size_t)m.src]) continue;
                used[k] = 1;
                more = true;
                weak[(size_t)m.out] = 1;
                S.addMos(m.out, m.drv, m.src, m.bit, false, false, true);
            }
        }
    }
    for (auto& [s, k] : lowered.netKinds) {   // tri0 starts at 0, supply1 at 1, trireg at x (6.6)
        auto& g = S.sigs[s];
        g.kind = k;
        g.val = resolveNet(k, g.drv.data(), g.drv.size(), g.w, allx(g.w));
    }
    // A delayed driver is x until its first update arrives (10.3.3, 28.16),
    // and so is a net with a net delay that has drivers.
    {
        std::set<int> touched;
        for (auto& lp : lowered.procs)
            for (auto& i : lp.prog.code)
                if (!i.dly.empty() && i.drv >= 0) {
                    int w = S.sigs[i.sig].w;
                    auto& dr = S.sigs[i.sig].drv[i.drv];
                    dr.v = i.hi >= 0 ? v_insert(allz(w), allx(i.hi - i.lo + 1), i.hi, i.lo) : allx(w);
                    // with the driver's own strengths: a (strong0, pull1) gate's
                    // x is St0..Pu1, not StX (28.12)
                    dr.s0 = i.s0; dr.s1 = i.s1;
                    touched.insert(i.sig);
                }
        for (int s : touched) {
            auto& g = S.sigs[s];
            g.val = resolveDrives(g.drv.data(), g.drv.size(), g.w);
        }
        for (auto& [s, d] : lowered.netDelays)
            if (!S.sigs[s].drv.empty()) S.sigs[s].val = allx(S.sigs[s].w);
    }
    // An FST file is compressed on libfst's own writer thread: leave it a
    // core, unless -threads was given.
    if (!threadsGiven && threads > 1 && vcdPath && vcdPath->ends_with(".fst")) threads--;
    S.threads = threads;
    // msim -profile: one thread, so that the times add up, and one entry per process.
    auto profEnt = [&](const LoweredProc& lp) {
        std::string loc;
        for (const Instr& in : lp.prog.code)
            if (in.line) {
                loc = (in.file < g_covFiles.size() ? g_covFiles[in.file] : std::string("?")) + ":" + std::to_string(in.line);
                break;
            }

        // The kinds as they are written in the source.
        static const std::map<std::string, std::string> kinds = {
            {"Always", "always"}, {"AlwaysFF", "always_ff"}, {"AlwaysComb", "always_comb"},
            {"AlwaysLatch", "always_latch"}, {"Initial", "initial"}, {"Final", "final"},
            {"init", "initializers"}, {"assign", "assign"}};
        auto k = kinds.find(lp.kind);
        std::string top = S.vcdTop.empty() ? std::string("top") : S.vcdTop;
        if (!lp.port.empty()) {   // a port connection: counted in the instance whose port it is
            size_t dot = lp.port.rfind('.');
            return prof::P().add("port " + lp.port.substr(dot + 1), top + "." + lp.port.substr(0, dot), "");
        }
        return prof::P().add(k == kinds.end() ? lp.kind : k->second, lp.scope.empty() ? top : top + "." + lp.scope, loc);
    };
    if (prof::P().on) { S.threads = 1; staticPart = false; prof::P().t0 = std::chrono::steady_clock::now(); }
    if (interactiveMode) { S.threads = 1; snap::off = true; }   // a stop at a line pauses inside a process: one thread; no failure snapshots
    if (g_mixSetup) {   // msim -compile mixed mode: the library registers every process
        installCovergroupHooks();
        // Each process takes its generator seed in start order (18.14.2), as
        // below, whether compiled or not: an interpreted one draws the same
        // $urandom values as without -compile.
        static std::vector<uint64_t> seeds;
        static const LowerResult* mlw = &lowered;
        for (size_t i = 0; i < lowered.procs.size(); i++) { ProcCtl c; seedProc(c); seeds.push_back(c.rng); }
        g_mixInterp = [](int n) {
            const LoweredProc& lp = mlw->procs[(size_t)n];
            if (lp.program >= 0 || lp.reactive) return programProc(&lp.prog, lp.program, lp.kind == "Initial", &seeds[(size_t)n]);
            auto c = std::make_shared<ProcCtl>();
            c->rng = seeds[(size_t)n];
            topProcs().push_back(c);
            return startProc(&lp.prog, std::move(c), nullptr);
        };
        if (g_mixSetup() != 0) return 1;
        staticPart = false;   // the library built the partitions, if any
    } else {
    std::vector<int> byRank(lowered.procs.size(), -1);
    for (size_t i = 0; i < pl.rank.size(); i++)
        if (pl.rank[i] >= 0) byRank[pl.rank[i]] = (int)i;
    for (int i : byRank) {
        if (i < 0) continue;
        const Prog* pr = &lowered.procs[i].prog;
        for (auto& in : pr->code)
            if (in.k == IK::Assert && !pr->combCtl) pr->combCtl = std::make_shared<ProcCtl>();
        if (prof::P().on) prof::P().combEnt.push_back(profEnt(lowered.procs[i]));
        if (pl.body[i] == 1 && pr->code[0].k == IK::Assign) S.addComb(execComb, pr, pl.ins[i], pl.level[i], combValue, combCommit);
        else S.addComb(execComb, pr, pl.ins[i], pl.level[i]);
        if (!pl.onCycle.empty() && pl.onCycle[(size_t)i]) S.combs.back().onCycle = true;
    }
    installCovergroupHooks();   // the init process below may run now, and may create covergroups
    std::vector<Task> lateConst, lateComb;
    bool constsOut = false;   // the constant assigns have started
    for (size_t i = 0; i < lowered.procs.size(); i++) {
        // A process run as a function (static comb or clocked) still takes
        // its generator seed in start order (18.14.2), so every later
        // process draws the same $urandom values as with -no-static-comb
        // -no-static-seq: which blocks the static schedule takes over never
        // changes a test's random stimulus.
        if (pl.rank[i] >= 0 || pl.seq[i]) { ProcCtl unused; seedProc(unused); }
        if (pl.rank[i] >= 0) continue;
        if (lowered.procs[i].kind == "init") {
            // Declaration initializers take effect before the simulation
            // starts (6.8): not value changes VPI callbacks see, and not
            // edges a clocked process registered below could wake on
            // (logic clk = 0 is no negedge).
            Task t = process(&lowered.procs[i].prog);
            S.all.push_back(t.h);
            t.h.resume();
            continue;
        }
        int pe = prof::P().on ? profEnt(lowered.procs[i]) : -1;
        if (pl.seq[i]) {
            if (pe >= 0) prof::P().seqEnt.push_back(pe);
            S.addSeq(execSeq, &lowered.procs[i].prog, pl.ev[i]);
            continue;
        }
        Task t = lowered.procs[i].program >= 0 || lowered.procs[i].reactive
                     ? programProc(&lowered.procs[i].prog, lowered.procs[i].program, lowered.procs[i].kind == "Initial")
                     : process(&lowered.procs[i].prog);
        if (pe >= 0) prof::P().byHandle[t.h.address()] = pe;
        // Time 0 order: declaration order, except that constant continuous
        // assignments (assign tie = 1'b0) start just before the first
        // initial block. So an always @(tie) or always @* declared before it
        // is already waiting and sees the change, and an initial block
        // already reads the constant, as in other simulators. Each Task is
        // still made in declaration order, which keeps the random seeds (18.14.2).
        if (lowered.procs[i].kind == "assign" && !lowered.procs[i].loops && !constsOut) { lateConst.push_back(t); continue; }
        // always_comb and always_latch run once at time zero after every
        // initial and always procedure has started (9.2.2.2.1), so an
        // event they trigger then reaches an always @(e) declared later.
        if (lowered.procs[i].kind == "AlwaysComb" || lowered.procs[i].kind == "AlwaysLatch") { lateComb.push_back(t); continue; }
        if (lowered.procs[i].kind == "Initial" && !constsOut) {
            constsOut = true;
            for (auto& c : lateConst) S.spawn(c);
            lateConst.clear();
        }
        S.spawn(t);
    }
    for (auto& t : lateConst) S.spawn(t);
    for (auto& t : lateComb) S.spawn(t);
    }
    // Sampled values (16.5.1) and $past clocks. Shadows read every signal at
    // the start of a slot, which the static partitions do not keep current.
    S.freeVars = lowered.freeVars;   // free checker variables start random (17.7.2)
    for (auto [s, every] : S.freeVars) S.sigs[s].val = S.freeValue(s);
    S.shadows = shadowPairs();
    S.sclocks = sampleClocks();
    for (size_t c = 0; c < S.sclocks.size(); c++) S.spawn(sampleClockProc((int)c));
    if (upfrt::rt().on) upfrt::rt().start();
    startConcAsserts();
    startClockings();
    startCovergroups();
    if (startSdf()) return 1;   // SDF timing first, so the checks start with the annotated limits
    startTimingChecks();
    if (!pathRecs().empty() || !S.icDelay.empty() || !S.shadowOf.empty() || sdfAtRunTime()) staticPart = false;   // path inputs' change times (30.5.3)
    if (!S.shadows.empty() || !asserts().empty() || !clockings().empty() || pl.cyclic) staticPart = false;
    if (vpi::st().active && g_cov) {   // vpi_control(vpiCoverageSave, ...) writes the database now (40.5.1)
        static const LowerResult* lw = &lowered;
        covSaveHook() = [](const std::string& path) { return writeCoverage(path, *lw, S.vcdTop); };
    }
    if (vpi::st().active) vpi::setup(*comp, lowered);   // compiletf, cbEndOfCompile, cbStartOfSimulation
    if (staticPart) {
        std::vector<std::vector<int>> po, pi;
        std::vector<int> pt;
        partitionInputs(lowered, pl, po, pi, pt);
        S.buildPartitions(po, pi, pt);
    }
    covapi::lw = &lowered;
    g_covApiHook = covapi::hook;   // 20.13
    if (vcdClass && comp) objview::build(*comp, vcdClass);   // before the waveform header
    if (vcdSva) statview::sva();
    if (vcdPower) statview::power();
    {   // class objects nothing refers to any more are reclaimed (8.7, gc.inc)
        gc::on = true;
        g_gcStep = gc::step;
        gc::extraRoots = [](gc::Marker& m) {   // what VPI handles name: class objects and their properties
            auto& st = vpi::st();
            for (auto& [h, o] : st.classObjs) m.word((uint64_t)h);
            for (auto& o : st.objs) { if (o->sig >= 0) m.word((uint64_t)o->sig); m.val(o->cval); }
        };
        if (const char* t = std::getenv("MSIM_GC_THRESHOLD")) gc::threshold = gc::minThreshold = std::strtoull(t, nullptr, 10);   // tests: 0 = every time slot
        gc::verbose = std::getenv("MSIM_GC_VERBOSE") != nullptr;
    }
        if (interactiveMode) {   // msim -i: commands drive the run (interactive.inc)
        interactive::Session ses;
        ses.comp = comp.get();
        ses.maxTime = maxTime;
        ses.lr = &lowered;
        ses.doPath = doPath;
        if (doPath.empty()) { ses.prompt = isatty(0); ses.loop(std::cin); }
        else {
            std::ifstream df(doPath);
            if (!df) { std::cerr << "msim: cannot read " << doPath << "\n"; return 2; }
            ses.loop(df);
        }
    } else {
        runres::scanStdout();
        runres::R().phase = 1;
        S.run(maxTime);
        if (maxTime != ~0ULL && !S.finished && !S.wheel.empty()) {   // the limit, not the design, ended the run
            runres::R().limitHit = true;
            std::cout.flush();
            std::cerr << "msim: stopped by -maxtime at time " << runres::timeText(S.now, S.timescale)
                      << " with events still pending\n";
        }
    }
    std::vector<Task> finals = concEnd();   // strong obligations still pending fail (16.12.21)
    for (auto& pr : lowered.finals) finals.push_back(process(&pr.prog));
    S.runFinal(finals);
    if (vpi::st().active) vpi::end();   // cbEndOfSimulation
    {
        auto& rr = runres::R();
        rr.phase = 2;
        rr.fatalStatus = S.exitCode;
        rr.finishCalled = S.finished;
        rr.endTime = runres::timeText(S.now, S.timescale);
    }
    std::cout.flush();
    if (g_cov && !writeCoverage(covPath, lowered, S.vcdTop)) {
        std::cerr << "msim: cannot write " << covPath << "\n";
        return 1;
    }
    if (!writeSaif()) return 1;
    if (upfrt::rt().on && !upfrt::rt().covPath.empty() && !upfrt::rt().writeCoverage()) {
        std::cerr << "msim: cannot write " << upfrt::rt().covPath << "\n";
        return 1;
    }
    if (prof::P().on && !prof::P().write(S.now, S.timescale)) {
        std::cerr << "msim: cannot write " << prof::P().path << "\n";
        return 1;
    }
    // The process exits next: leave the elaborated design, the slang
    // compilation and the kernel's process frames to the OS instead of
    // freeing them one by one (seconds on a large design).
    // MSIM_FREEATEXIT=1 frees them, for leak checkers.
    if (!std::getenv("MSIM_FREEATEXIT")) {
        (void)new LowerResult(std::move(lowered));
        (void)new Plan(std::move(pl));
        (void)comp.release();
        S.leakAtExit = true;
    }
    // A forked msim (a -fork-runs run, a failure replay) ends here without
    // unwinding: the threads of the parent's slang driver (destroyed on the
    // way out) are not in this copy.
    if (snap::forked) std::exit(runres::finish(S.exitCode));
    return S.exitCode;
}
