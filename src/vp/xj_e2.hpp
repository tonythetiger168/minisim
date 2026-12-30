// xj_e2.hpp - a cycle-accurate timing model of the Xianji-E2 core cluster
// (up to 4 RV64GC cores, 6-stage in-order dual issue, private L1 I and D,
// a shared inclusive L2 with a directory) for mvplat's RISC-V harts
// (mvplat -cpumodel xj-e2, docs/VPLAT.md).
//
// mvplat's interpreter still does what each instruction does; this model
// decides the cycle it issues in (the cycle it reaches EX), from the
// pipeline, the branch predictor, the TLBs, the caches and the L2 the cores
// share. The hart's cycle counter (mcycle, and mtime through the CLINT)
// follows. The rules here are the E2 micro-architecture's timing
// specification: the RTL is compared with it instruction by instruction.
//
// Pipeline: IF1 IF2 ID EX MEM WB. An instruction "issues" when it enters EX.
//  - Two instructions issue in one cycle when the second does not read or
//    write the first's destination, they are not both memory accesses, not
//    both control transfers, not both multiply/divide, not both floating
//    point, and neither is serialising (CSR, FENCE, AMO, LR/SC, system). Two
//    memory ports; a fetch queue lets an instruction issue with a correctly
//    predicted taken branch before it.
//  - Results: ALU 1 cycle (full forwarding), load 2 (one bubble on load
//    use), MUL 3, DIV 20 (W forms 12, not pipelined), FP add/mul/FMA 4,
//    other FP 2, FDIV.S 12, FDIV.D 19, FSQRT.S 14, FSQRT.D 26 (not
//    pipelined).
//  - Branches: gshare (4096 x 2 bits, 12 bits of history) and a 256-entry
//    direct-mapped BTB in IF1, an 8-entry return stack. A wrong prediction
//    resolved in EX costs 3 bubbles; a JAL the BTB missed is redirected in
//    ID, 2 bubbles. Traps, xRET, FENCE.I, SFENCE.VMA and CSR writes that
//    change machine state refetch: 3 bubbles after EX (4 for a trap).
//  - Memory: L1 hits give data in MEM. One miss may be outstanding; loads
//    and stores that hit go on under it, a second miss waits for it (and
//    the pipeline with it). Stores retire into the store buffer; a store
//    miss holds the miss slot but not the pipeline.
//  - TLBs: 8-entry ITLB, 16-entry DTLB, fully associative, LRU; a miss walks
//    the page table through the L2 (one L2 access per level).
//  - L2: banks interleaved by line, each busy l2Busy cycles per access, hit
//    latency l2Lat; a miss goes to memory over one AXI4 port busy memBusy
//    cycles per line, memLat to the data. Another core's L1 giving up a line
//    adds snoopLat (dirtyLat when it was dirty).
//
// The cores share the L2 in the order of their cycles: Machine::runTimed
// always runs the hart that is furthest behind.
#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "rv32.hpp"  // rvc::expand

namespace vp {

struct XjE2Config {
    unsigned l1KiB = 32, l1Ways = 4;
    unsigned l2KiB = 512, l2Ways = 8, l2Banks = 4;
    unsigned l2Lat = 12, l2Busy = 2;
    unsigned memLat = 120, memBusy = 8;
    unsigned snoopLat = 4, dirtyLat = 8;
    unsigned mmioLat = 20;
    unsigned mispredict = 3;
    unsigned bht = 4096, btb = 256, ras = 8;
    unsigned itlb = 8, dtlb = 16;
    unsigned mulLat = 3, divLat = 20, divwLat = 12;
    unsigned fpLat = 4, fmiscLat = 2, fdivS = 12, fdivD = 19, fsqrtS = 14, fsqrtD = 26;
    // What-if settings for sizing the core (the E2 specification is the
    // default): instructions issued a cycle, memory accesses a cycle, load
    // to use on a hit, a late ALU (an ALU instruction may also run one
    // stage later, in MEM: it takes a load's or a same-cycle ALU result
    // with no bubble, and its own result is then a cycle later), and issue
    // past a correctly predicted taken branch in the same cycle.
    unsigned issue = 2, memPorts = 2, loadUse = 2, lateAlu = 0, pairTaken = 1;
    // An L1 D prefetcher: 0 none, 1 next line (on a miss, and on the first
    // use of a prefetched line), 2 stride (a 16-entry table by pc: two equal
    // strides in a row start it). pfDegree lines ahead, at most pfQueue
    // prefetches in flight, never across a 4 KiB page.
    unsigned prefetch = 0, pfDegree = 2, pfQueue = 4;
    // The direction predictor for conditional branches: 0 bimodal (bht
    // 2-bit counters by pc), 1 gshare (by pc xor global history), 2
    // tournament (bimodal and gshare, bht entries each, and a chooser of bht
    // entries by pc), 3 TAGE (a bimodal base of bht entries and 4 tagged
    // tables of tage entries, 8-bit tags, histories 5, 11, 22 and 44). loop:
    // a 16-entry loop predictor that overrides on a confident trip count.
    unsigned bp = 1, tage = 512, loop = 0;
    // An indirect target cache for JALR that is not a return: itc entries
    // by pc xor the global history (0: none, the BTB's last target only).
    unsigned itc = 0;
    // cascade: an ALU instruction or a branch may issue in the same cycle
    // as the ALU instruction it depends on (two ALUs in series in EX, as
    // in the cascaded ALUs of some dual-issue cores).
    unsigned cascade = 0;
    // brpair: two control transfers in one cycle (a second branch unit).
    unsigned brPair = 0;
    // stlate: a store reads its data register in MEM, a cycle after issue
    // (it may issue with, or a cycle before, the instruction that makes it).
    // agucascade: a load's or store's base may come from an ALU
    // instruction in the same cycle (ALU then AGU in series).
    // fuse: macro-op fusion in ID of common pairs into one issue slot:
    // LUI+ADDI(W), AUIPC+ADDI/load/JALR, SLLI+SRLI (zero-extend), SLLI+ADD
    // (scaled index), ADD/ADDI+load (indexed load), all through one rd.
    unsigned stLate = 0, aguCascade = 0, fuse = 0;
    // sfb: a short forward branch, over one ALU instruction, becomes a
    // predicated operation in ID (as SiFive's 7 series does): never
    // mispredicted, and the next instruction can pair after it.
    unsigned sfb = 0;

    // "key=value": one setting by its name (lower case, as above).
    void set(const std::string& kv) {
        size_t e = kv.find('=');
        if (e == std::string::npos) throw std::runtime_error("xj-e2: '" + kv + "' is not key=value");
        std::string k = kv.substr(0, e), v = kv.substr(e + 1);
        for (auto& c : k) c = (char)tolower((unsigned char)c);
        struct F { const char* n; unsigned* p; };
        const F fs[] = {{"l1kib", &l1KiB}, {"l1ways", &l1Ways}, {"l2kib", &l2KiB}, {"l2ways", &l2Ways},
                        {"l2banks", &l2Banks}, {"l2lat", &l2Lat}, {"l2busy", &l2Busy}, {"memlat", &memLat},
                        {"membusy", &memBusy}, {"snooplat", &snoopLat}, {"dirtylat", &dirtyLat},
                        {"mmiolat", &mmioLat}, {"mispredict", &mispredict}, {"bht", &bht}, {"btb", &btb},
                        {"ras", &ras}, {"itlb", &itlb}, {"dtlb", &dtlb}, {"mullat", &mulLat}, {"divlat", &divLat},
                        {"divwlat", &divwLat}, {"fplat", &fpLat}, {"fmisclat", &fmiscLat}, {"fdivs", &fdivS},
                        {"fdivd", &fdivD}, {"fsqrts", &fsqrtS}, {"fsqrtd", &fsqrtD},
                        {"issue", &issue}, {"memports", &memPorts}, {"loaduse", &loadUse}, {"latealu", &lateAlu},
                        {"pairtaken", &pairTaken}, {"prefetch", &prefetch}, {"pfdegree", &pfDegree}, {"pfqueue", &pfQueue},
                        {"bp", &bp}, {"tage", &tage}, {"loop", &loop}, {"itc", &itc}, {"cascade", &cascade}, {"brpair", &brPair}, {"stlate", &stLate}, {"agucascade", &aguCascade}, {"fuse", &fuse}, {"sfb", &sfb}};
        for (const F& f : fs)
            if (k == f.n) {
                char* end = nullptr;
                unsigned long n = strtoul(v.c_str(), &end, 0);
                if (v.empty() || *end) throw std::runtime_error("xj-e2: " + k + " wants a number, not '" + v + "'");
                *f.p = (unsigned)n;
                return;
            }
        throw std::runtime_error("xj-e2: no setting '" + k + "'");
    }
    void check() const {
        auto pow2 = [](unsigned v) { return v && !(v & (v - 1)); };
        if (!pow2(l1Ways) || !pow2(l1KiB) || l1KiB * 1024 / 64 < l1Ways) throw std::runtime_error("xj-e2: l1kib and l1ways must be powers of two");
        if (!pow2(l2Ways) || !pow2(l2KiB) || l2KiB * 1024 / 64 < l2Ways) throw std::runtime_error("xj-e2: l2kib and l2ways must be powers of two");
        if (!pow2(l2Banks) || !pow2(bht) || !pow2(btb)) throw std::runtime_error("xj-e2: l2banks, bht and btb must be powers of two");
        if (issue < 1 || issue > 8 || !memPorts || loadUse < 1) throw std::runtime_error("xj-e2: issue must be 1 to 8, memports and loaduse at least 1");
        if (itc && !pow2(itc)) throw std::runtime_error("xj-e2: itc must be 0 or a power of two");
        if (bp > 3 || !pow2(tage)) throw std::runtime_error("xj-e2: bp is 0 to 3 and tage a power of two");
        if (!itlb || !dtlb || !l2Busy || !memBusy) throw std::runtime_error("xj-e2: ras, itlb, dtlb, l2busy and membusy must be at least 1");
    }
};

class XjE2 {
public:
    // Before an instruction runs: what the model needs that running it may
    // change (the base register, the privilege, mstatus, satp).
    struct Pre {
        uint64_t pc = 0, base = 0, mstatus = 0, satp = 0, now = 0;
        uint32_t insn = 0;
        uint8_t len = 4, priv = 3;
    };
    struct Stats {
        uint64_t start = 0, last = 0, insts = 0, pairs = 0, traps = 0;
        uint64_t branches = 0, mispredicts = 0;
        uint64_t icAcc = 0, icMiss = 0, dcAcc = 0, dcMiss = 0, l2Acc = 0, l2Miss = 0;
        uint64_t tlbMiss = 0, snoops = 0;
        uint64_t pfIssued = 0, pfUseful = 0, pfLate = 0, fused = 0, sfbs = 0;
        uint64_t cond = 0, condMiss = 0, rets = 0, retMiss = 0, ind = 0, indMiss = 0;
        // Cycles in which nothing issued, by what the next instruction
        // waited for; and instructions that were ready in a cycle that had
        // room but could not join it, by the rule that kept them out.
        enum { W_FETCH, W_LOAD, W_DEP, W_UNIT, W_SERIAL, W_MEM, W_N };
        enum { P_DEP, P_MEM, P_CTL, P_MUL, P_FP, P_TAKEN, P_SERIAL, P_N };
        uint64_t wait[W_N] = {}, nopair[P_N] = {};
    };

    XjE2Config cfg;
    // Plain memory at a physical address (n bytes), or null: a device.
    std::function<const uint8_t*(uint64_t pa, unsigned n)> phys;

    void init(unsigned harts) {
        cfg.check();
        if (harts > 8) throw std::runtime_error("xj-e2: a cluster has at most 8 cores (the platform has " + std::to_string(harts) + " harts)");
        cores_.assign(harts, Core{});
        for (Core& c : cores_) {
            c.ic.init(cfg.l1KiB * 1024, cfg.l1Ways);
            c.dc.init(cfg.l1KiB * 1024, cfg.l1Ways);
            c.pht.assign(cfg.bht, 1);
            c.bim.assign(cfg.bht, 1);
            c.itc.assign(cfg.itc ? cfg.itc : 1, Btb{});
            c.chooser.assign(cfg.bht, 1);
            for (auto& tb : c.tg) tb.assign(cfg.tage, TageE{});
            c.ras.assign(cfg.ras ? cfg.ras : 1, 0);
            c.btb.assign(cfg.btb, Btb{});
            c.itlb.assign(cfg.itlb, Tlb{});
            c.dtlb.assign(cfg.dtlb, Tlb{});
        }
        l2_.init(cfg.l2KiB * 1024, cfg.l2Ways);
        bankRes_.assign(cfg.l2Banks, std::vector<uint64_t>(RES, ~0ull));
        memRes_.assign(RES, ~0ull);
    }
    // The hart starts being timed at cycle `now`.
    void attach(unsigned id, uint64_t now) {
        Core& c = cores_[id];
        c.last = c.fetchReady = now;
        c.slot = 0;
        c.started = true;
        c.st.start = c.st.last = now;
    }
    bool attached(unsigned id) const { return id < cores_.size() && cores_[id].started; }
    const Stats& stats(unsigned id) const { return cores_[id].st; }
    unsigned cores() const { return (unsigned)cores_.size(); }

    // An instruction ran to completion: the cycle it issued in.
    uint64_t retire(unsigned id, const Pre& p, uint64_t npc) {
        Core& c = cores_[id];
        const Dec d = decode(p.insn);
        uint64_t base = c.last > p.now ? c.last : p.now;
        const bool fresh = p.now > c.last;  // time moved on outside the model (WFI)
        if (fresh && c.fetchReady < p.now) c.fetchReady = p.now;

        // Fetch: the ITLB and the I-cache, for each new line the pc enters.
        fetch(c, id, p, base);

        // Issue.
        uint64_t t = base > c.fetchReady ? base : c.fetchReady;
        int why = Stats::W_FETCH;
        const bool alu = d.k == K_ALU;
        const bool fusedTail = cfg.fuse && !fresh && c.slot && c.prevT == c.last && !c.prevFused &&
                               fusible(c.prevInsn, p.insn);
        if (fusedTail) t = c.last;
        bool late = false;  // the late ALU took an operand
        for (int r : d.rs) {
            if (r <= 0) continue;
            uint64_t v = c.ready[r];
            if (cfg.lateAlu && alu && c.fromFast[r] && v > 0) { v--; }
            if (cfg.cascade && (alu || d.k == K_BR) && v == c.last + 1 && c.slot && c.inGroupAlu(r)) v = c.last;
            if (cfg.aguCascade && mem(d.k) && r == d.rs[0] && v == c.last + 1 && c.slot && c.inGroupAlu(r)) v = c.last;
            if (cfg.stLate && d.k == K_STORE && r == d.rs[1] && v > 0) v--;
            if (fusedTail) continue;
            if (v > t) { t = v; why = c.fromLoad[r] ? Stats::W_LOAD : Stats::W_DEP; }
        }
        if (cfg.lateAlu && alu)
            for (int r : d.rs) if (r > 0 && c.fromFast[r] && c.ready[r] > t) late = true;
        const unsigned lat = latency(d);
        if (d.rd > 0 && c.ready[d.rd] > t + lat) { t = c.ready[d.rd] - lat; why = Stats::W_DEP; }  // writes in order
        if (d.k == K_DIV && c.divFree > t) { t = c.divFree; why = Stats::W_UNIT; }
        if (d.k == K_FDIV && c.fdivFree > t) { t = c.fdivFree; why = Stats::W_UNIT; }
        if (serial(d.k)) {
            uint64_t drain = c.missDone;
            for (uint64_t v : c.ready) if (v > drain) drain = v;
            if (drain > 0 && drain - 1 > t) { t = drain - 1; why = Stats::W_SERIAL; }
        }
        if (t == c.last && !fresh && c.slot && !fusedTail) {
            int no = -1;
            if (c.slot >= cfg.issue) no = Stats::P_N;  // full
            else if (c.gSerial || serial(d.k)) no = Stats::P_SERIAL;
            else if (c.gTaken) no = Stats::P_TAKEN;
            else if (d.rd > 0 && c.inGroup(d.rd) && !(cfg.cascade && (alu || d.k == K_BR) && c.inGroupAlu(d.rd))) no = Stats::P_DEP;
            else {
                for (int r : d.rs)
                    if (r > 0 && c.inGroup(r) && !(cfg.lateAlu && alu && c.fromFast[r]) &&
                        !(cfg.cascade && (alu || d.k == K_BR) && c.inGroupAlu(r)) &&
                        !(cfg.aguCascade && mem(d.k) && r == d.rs[0] && c.inGroupAlu(r)) &&
                        !(cfg.stLate && d.k == K_STORE && r == d.rs[1] && c.ready[r] <= c.last + 1))
                        no = Stats::P_DEP;
                if (no < 0 && mem(d.k) && c.gMem >= cfg.memPorts) no = Stats::P_MEM;
                else if (no < 0 && ctl(d.k) && c.gCtl >= (cfg.brPair ? 2u : 1u)) no = Stats::P_CTL;
                else if (no < 0 && mulc(d.k) && c.gMul) no = Stats::P_MUL;
                else if (no < 0 && fpc(d.k) && c.gFp) no = Stats::P_FP;
            }
            if (no >= 0) {
                if (no < Stats::P_N) c.st.nopair[no]++;
                t = c.last + 1;
            } else if (cfg.lateAlu && alu) {
                for (int r : d.rs) if (r > 0 && c.inGroup(r)) late = true;
            }
        }
        if (t > c.last + 1 && !fresh) c.st.wait[why] += t - c.last - 1;
        else if (t == c.last + 1 && !fresh && c.slot && c.slot < cfg.issue && (why == Stats::W_LOAD || why == Stats::W_DEP) &&
                 c.fetchReady <= c.last)
            c.st.nopair[Stats::P_DEP]++;  // its operand came from this cycle's group
        const uint64_t tIssue = t;

        bool takenCtl = false;
        switch (d.k) {
            case K_ALU: setReady(c, d.rd, t + lat + (late ? 1 : 0)); break;
            case K_MUL: case K_FPU: setReady(c, d.rd, t + lat); break;
            case K_DIV: setReady(c, d.rd, t + lat); c.divFree = t + lat; break;
            case K_FDIV: setReady(c, d.rd, t + lat); c.fdivFree = t + lat; break;
            case K_LOAD: case K_STORE: case K_AMO: t = memory(c, id, p, d, t); break;
            case K_BR: {
                const bool taken = npc != p.pc + p.len;
                c.st.branches++;
                c.st.cond++;
                Btb& b = c.btb[(p.pc >> 1) & (cfg.btb - 1)];
                const bool btbHit = b.valid && b.pc == p.pc;
                // A short forward branch over one ALU instruction: predicated.
                if (cfg.sfb) {
                    const int64_t off = (int32_t)(((p.insn >> 31) << 12) | (((p.insn >> 7) & 1) << 11) |
                                                  (((p.insn >> 25) & 0x3f) << 5) | (((p.insn >> 8) & 15) << 1)) << 19 >> 19;
                    const uint64_t npa = c.pcPa + p.len;
                    const uint8_t* m = phys && (npa & 0xfff) <= 0xffc ? phys(npa, 4) : nullptr;
                    if (m && off > 0) {
                        uint32_t nx;
                        memcpy(&nx, m, 4);
                        const unsigned nlen = (nx & 3) == 3 ? 4 : 2;
                        uint32_t ni = nlen == 4 ? nx : rvc::expand((uint16_t)nx, true);
                        const unsigned nop = ni & 0x7f;
                        const bool nalu = (nop == 0x13 || nop == 0x1b || nop == 0x37 || nop == 0x17 ||
                                           ((nop == 0x33 || nop == 0x3b) && (ni >> 25) != 1)) && ni;
                        if ((uint64_t)off == p.len + nlen && nalu) {
                            c.st.sfbs++;
                            c.ghr = (c.ghr << 1) | (taken ? 1u : 0u);
                            c.sfbShadow = p.pc + p.len;
                            break;  // no prediction, no redirect; pairs like an ALU instruction
                        }
                    }
                }
                const bool dir = predictCond(c, p.pc, taken);
                const bool predTaken = btbHit && dir;
                const bool right = taken ? predTaken && b.target == npc : !predTaken;
                c.ghr = (c.ghr << 1) | (taken ? 1u : 0u);
                if (taken) b = Btb{p.pc, npc, true};
                if (!right) { c.st.condMiss++; mispredict(c, t); }
                takenCtl = taken;
                break;
            }
            case K_JAL: {
                setReady(c, d.rd, t + 1);
                c.st.branches++;
                Btb& b = c.btb[(p.pc >> 1) & (cfg.btb - 1)];
                if (!(b.valid && b.pc == p.pc && b.target == npc)) {
                    b = Btb{p.pc, npc, true};
                    // ID redirects: 2 bubbles
                    if (c.fetchReady < t + 3) c.fetchReady = t + 3;
                }
                if (d.rd == 1 || d.rd == 5) push(c, p.pc + p.len);
                takenCtl = true;
                break;
            }
            case K_JALR: {
                setReady(c, d.rd, t + 1);
                c.st.branches++;
                const int rs1 = d.rs[0];
                const bool link = d.rd == 1 || d.rd == 5, rlink = rs1 == 1 || rs1 == 5;
                bool right;
                if (rlink && (!link || d.rd != rs1) && cfg.ras) {  // a return
                    c.st.rets++;
                    right = c.rasN && c.ras[(c.rasTop + cfg.ras - 1) % cfg.ras] == npc;
                    if (c.rasN) { c.rasTop = (c.rasTop + cfg.ras - 1) % cfg.ras; c.rasN--; }
                    if (!right) c.st.retMiss++;
                } else {
                    c.st.ind++;
                    Btb& b = c.btb[(p.pc >> 1) & (cfg.btb - 1)];
                    right = b.valid && b.pc == p.pc && b.target == npc;
                    if (cfg.itc) {
                        Btb& e = c.itc[((p.pc >> 1) ^ (c.ghr * 0x9e37u) ^ (c.ghr >> 7)) & (cfg.itc - 1)];
                        if (e.valid && e.pc == p.pc) right = e.target == npc;
                        e = Btb{p.pc, npc, true};
                        c.ghr = (c.ghr << 2) ^ (npc >> 2 & 3);  // the target joins the history
                    }
                    b = Btb{p.pc, npc, true};
                    if (!right) c.st.indMiss++;
                }
                if (link) push(c, p.pc + p.len);
                if (!right) mispredict(c, t);
                takenCtl = true;
                break;
            }
            case K_CSR: {
                setReady(c, d.rd, t + 1);
                const unsigned csr = p.insn >> 20, f3 = (p.insn >> 12) & 7, rs1 = (p.insn >> 15) & 31;
                const bool wr = (f3 & 3) == 1 || rs1 != 0;
                const bool quiet = csr <= 3 || csr == 0x340 || csr == 0x140;  // fflags, frm, fcsr, the scratches
                if (wr && csr == 0x180) flushTlbs(c);
                if (wr && !quiet) refetch(c, t, cfg.mispredict);
                break;
            }
            case K_FENCE: break;
            case K_FENCEI: c.ic.clear(); c.curLine = ~0ull; refetch(c, t, cfg.mispredict); break;
            case K_SFENCE: flushTlbs(c); refetch(c, t, cfg.mispredict); break;
            case K_XRET: refetch(c, t, cfg.mispredict); takenCtl = true; break;
            case K_SYS: break;
        }
        if (t > tIssue && !fresh) c.st.wait[Stats::W_MEM] += t - tIssue;
        if (fusedTail && t == c.last) { c.st.fused++; }
        else if (t == c.last && !fresh && c.slot) { c.slot++; c.st.pairs++; }
        else { c.last = t; c.slot = 1; c.gN = 0; c.gAluN = 0; c.gMem = c.gCtl = c.gMul = c.gFp = 0; c.gSerial = c.gTaken = false; }
        if (d.rd > 0 && c.gN < 8) c.gRd[c.gN++] = (int8_t)d.rd;
        // A cascaded result is not cascaded again.
        if (d.rd > 0 && d.k == K_ALU && !late && c.gAluN < 8 && c.ready[d.rd] == t + 1) {
            bool chained = false;
            for (int r : d.rs) if (r > 0 && c.inGroupAlu(r)) chained = true;
            if (!chained) c.gAluRd[c.gAluN++] = (int8_t)d.rd;
        }
        c.gMem += mem(d.k);
        c.gCtl += ctl(d.k);
        c.gMul += mulc(d.k);
        c.gFp += fpc(d.k);
        c.gSerial |= serial(d.k);
        c.gTaken |= takenCtl && !(cfg.pairTaken && !c.lastMiss);
        if (d.rd > 0) {
            c.fromLoad[d.rd] = d.k == K_LOAD;
            c.fromFast[d.rd] = (d.k == K_LOAD && !c.lastMiss) || (d.k == K_ALU && !late);
        }
        c.lastMiss = false;
        c.prevFused = fusedTail && t == c.last;
        c.prevInsn = p.insn;
        c.prevT = t;
        c.st.insts++;
        c.st.last = t;
        return t;
    }

    // An exception (the instruction at p) or an interrupt (p.insn 0) was
    // taken: the cycle it was taken in. The handler's first instruction
    // issues 4 cycles later.
    uint64_t trap(unsigned id, uint64_t now) {
        Core& c = cores_[id];
        uint64_t t = c.last + 1;
        if (now > t) t = now;
        if (c.fetchReady > t) t = c.fetchReady;
        refetch(c, t, cfg.mispredict + 1);
        c.last = t;
        c.slot = 2;  // nothing pairs with a trap
        c.gSerial = true;  // nothing joins a trap's cycle
        c.st.traps++;
        c.st.last = t;
        return t;
    }

    std::string report(unsigned id) const {
        const Stats& s = cores_[id].st;
        const uint64_t cyc = s.last > s.start ? s.last - s.start : 0;
        char b[512];
        auto pct = [](uint64_t a, uint64_t n) { return n ? 100.0 * (double)a / (double)n : 0.0; };
        snprintf(b, sizeof b,
                 "xj-e2 core %u: %llu cycles, %llu instructions, IPC %.3f (%llu pairs); branches %llu, mispredicted %llu (%.2f%%); "
                 "I$ %llu misses in %llu, D$ %llu misses in %llu (%.2f%%), L2 %llu misses in %llu, TLB misses %llu, snoops %llu, traps %llu\n",
                 id, (unsigned long long)cyc, (unsigned long long)s.insts, cyc ? (double)s.insts / (double)cyc : 0.0,
                 (unsigned long long)s.pairs, (unsigned long long)s.branches, (unsigned long long)s.mispredicts,
                 pct(s.mispredicts, s.branches), (unsigned long long)s.icMiss, (unsigned long long)s.icAcc,
                 (unsigned long long)s.dcMiss, (unsigned long long)s.dcAcc, pct(s.dcMiss, s.dcAcc),
                 (unsigned long long)s.l2Miss, (unsigned long long)s.l2Acc, (unsigned long long)s.tlbMiss,
                 (unsigned long long)s.snoops, (unsigned long long)s.traps);
        std::string r = b;
        uint64_t idle = 0;
        for (uint64_t w : s.wait) idle += w;
        snprintf(b, sizeof b,
                 "xj-e2 core %u: no issue %llu cycles: fetch %llu, load use %llu, dependence %llu, busy unit %llu, serialising %llu, memory %llu; "
                 "not paired: dependence %llu, memory port %llu, branch %llu, mul/div %llu, FP %llu, after taken %llu, serialising %llu\n",
                 id, (unsigned long long)idle, (unsigned long long)s.wait[Stats::W_FETCH], (unsigned long long)s.wait[Stats::W_LOAD],
                 (unsigned long long)s.wait[Stats::W_DEP], (unsigned long long)s.wait[Stats::W_UNIT],
                 (unsigned long long)s.wait[Stats::W_SERIAL], (unsigned long long)s.wait[Stats::W_MEM],
                 (unsigned long long)s.nopair[Stats::P_DEP], (unsigned long long)s.nopair[Stats::P_MEM],
                 (unsigned long long)s.nopair[Stats::P_CTL], (unsigned long long)s.nopair[Stats::P_MUL],
                 (unsigned long long)s.nopair[Stats::P_FP], (unsigned long long)s.nopair[Stats::P_TAKEN],
                 (unsigned long long)s.nopair[Stats::P_SERIAL]);
        r += b;
        snprintf(b, sizeof b, "xj-e2 core %u: conditional %llu, mispredicted %llu (%.2f%%); returns %llu, mispredicted %llu; indirect %llu, mispredicted %llu\n",
                 id, (unsigned long long)s.cond, (unsigned long long)s.condMiss, s.cond ? 100.0 * (double)s.condMiss / (double)s.cond : 0.0,
                 (unsigned long long)s.rets, (unsigned long long)s.retMiss, (unsigned long long)s.ind, (unsigned long long)s.indMiss);
        r += b;
        if (cfg.fuse || cfg.sfb) {
            snprintf(b, sizeof b, "xj-e2 core %u: fused pairs %llu, predicated short branches %llu\n", id,
                     (unsigned long long)s.fused, (unsigned long long)s.sfbs);
            r += b;
        }
        if (cfg.prefetch) {
            snprintf(b, sizeof b, "xj-e2 core %u: prefetches %llu, used %llu (%.1f%%), late %llu\n", id,
                     (unsigned long long)s.pfIssued, (unsigned long long)s.pfUseful,
                     s.pfIssued ? 100.0 * (double)s.pfUseful / (double)s.pfIssued : 0.0, (unsigned long long)s.pfLate);
            r += b;
        }
        return r;
    }

private:
    enum Kind : uint8_t { K_ALU, K_MUL, K_DIV, K_FPU, K_FDIV, K_LOAD, K_STORE, K_AMO, K_BR, K_JAL, K_JALR,
                          K_CSR, K_FENCE, K_FENCEI, K_SFENCE, K_XRET, K_SYS };
    struct Dec {
        int8_t rs[3] = {-1, -1, -1};  // 1..31 x, 32..63 f; -1 none (x0 too)
        int8_t rd = -1;
        Kind k = K_ALU;
        uint8_t lat = 1;
        bool st = false;  // a store (K_STORE; an AMO is both)
    };
    static bool serial(Kind k) { return k == K_AMO || k >= K_CSR; }
    static bool mem(Kind k) { return k == K_LOAD || k == K_STORE || k == K_AMO; }
    static bool ctl(Kind k) { return k == K_BR || k == K_JAL || k == K_JALR; }
    static bool mulc(Kind k) { return k == K_MUL || k == K_DIV; }
    static bool fpc(Kind k) { return k == K_FPU || k == K_FDIV; }

    Dec decode(uint32_t i) const {
        Dec d;
        const unsigned op = i & 0x7f, rd = (i >> 7) & 31, f3 = (i >> 12) & 7, rs1 = (i >> 15) & 31,
                       rs2 = (i >> 20) & 31, rs3 = i >> 27, f7 = i >> 25;
        auto X = [](unsigned r) { return (int8_t)(r ? (int)r : -1); };
        auto F = [](unsigned r) { return (int8_t)(32 + r); };
        switch (op) {
            case 0x37: case 0x17: d.rd = X(rd); break;
            case 0x6f: d.k = K_JAL; d.rd = X(rd); break;
            case 0x67: d.k = K_JALR; d.rd = X(rd); d.rs[0] = X(rs1); break;
            case 0x63: d.k = K_BR; d.rs[0] = X(rs1); d.rs[1] = X(rs2); break;
            case 0x03: d.k = K_LOAD; d.rd = X(rd); d.rs[0] = X(rs1); break;
            case 0x07: d.k = K_LOAD; d.rd = F(rd); d.rs[0] = X(rs1); break;
            case 0x23: d.k = K_STORE; d.st = true; d.rs[0] = X(rs1); d.rs[1] = X(rs2); break;
            case 0x27: d.k = K_STORE; d.st = true; d.rs[0] = X(rs1); d.rs[1] = F(rs2); break;
            case 0x13: case 0x1b: d.rd = X(rd); d.rs[0] = X(rs1); break;
            case 0x33: case 0x3b:
                d.rd = X(rd); d.rs[0] = X(rs1); d.rs[1] = X(rs2);
                if (f7 == 1) {
                    if (f3 < 4) { d.k = K_MUL; d.lat = (uint8_t)cfg.mulLat; }
                    else { d.k = K_DIV; d.lat = (uint8_t)(op == 0x3b ? cfg.divwLat : cfg.divLat); }
                }
                break;
            case 0x2f: {
                d.k = K_AMO; d.st = true; d.rd = X(rd); d.rs[0] = X(rs1);
                if ((i >> 27) != 2) d.rs[1] = X(rs2);  // LR reads no rs2
                break;
            }
            case 0x43: case 0x47: case 0x4b: case 0x4f:
                d.k = K_FPU; d.lat = (uint8_t)cfg.fpLat; d.rd = F(rd); d.rs[0] = F(rs1); d.rs[1] = F(rs2); d.rs[2] = F(rs3);
                break;
            case 0x53: {
                const unsigned f5 = f7 >> 2;
                const bool dbl = (f7 & 3) == 1;
                d.k = K_FPU; d.lat = (uint8_t)cfg.fmiscLat; d.rd = F(rd); d.rs[0] = F(rs1); d.rs[1] = F(rs2);
                switch (f5) {
                    case 0x00: case 0x01: case 0x02: d.lat = (uint8_t)cfg.fpLat; break;
                    case 0x03: d.k = K_FDIV; d.lat = (uint8_t)(dbl ? cfg.fdivD : cfg.fdivS); break;
                    case 0x0b: d.k = K_FDIV; d.lat = (uint8_t)(dbl ? cfg.fsqrtD : cfg.fsqrtS); d.rs[1] = -1; break;
                    case 0x08: d.rs[1] = -1; break;                      // FCVT between S and D
                    case 0x14: d.rd = X(rd); break;                      // FEQ, FLT, FLE
                    case 0x18: case 0x1c: d.rd = X(rd); d.rs[1] = -1; break;  // FCVT to integer, FMV.X, FCLASS
                    case 0x1a: case 0x1e: d.rs[0] = X(rs1); d.rs[1] = -1; break;  // FCVT from integer, FMV to F
                    default: break;
                }
                break;
            }
            case 0x0f: d.k = f3 == 1 ? K_FENCEI : K_FENCE; break;
            case 0x73:
                if (f3 == 0) {
                    if (i == 0x30200073 || i == 0x10200073) d.k = K_XRET;
                    else if ((i & 0xfe007fff) == 0x12000073) { d.k = K_SFENCE; d.rs[0] = X(rs1); d.rs[1] = X(rs2); }
                    else d.k = K_SYS;
                } else {
                    d.k = K_CSR; d.rd = X(rd);
                    if (!(f3 & 4)) d.rs[0] = X(rs1);
                }
                break;
            default: break;  // others (V): one cycle, no operands tracked
        }
        return d;
    }
    unsigned latency(const Dec& d) const {
        switch (d.k) {
            case K_MUL: case K_DIV: case K_FPU: case K_FDIV: return d.lat;
            case K_LOAD: case K_AMO: return 2;
            default: return 1;
        }
    }

    // A set-associative cache with true LRU. For L1 D, st is MESI less the
    // E/M split the directory needs (1 S, 2 E, 3 M); for L1 I, 1 valid; for
    // the L2, 1 valid, with its directory: which L1s hold the line and which
    // core owns it (E or M).
    struct Cache {
        struct Line { uint64_t tag = ~0ull, fillAt = 0; uint32_t lru = 0; uint8_t st = 0, shI = 0, shD = 0; int8_t owner = -1; bool dirty = false, pf = false; };
        unsigned sets = 1, ways = 1;
        uint32_t clock = 0;
        std::vector<Line> l;
        void init(unsigned bytes, unsigned w) { ways = w; sets = bytes / 64 / w; l.assign((size_t)sets * ways, Line{}); }
        void clear() { for (Line& x : l) x = Line{}; }
        Line* find(uint64_t pa) {
            const uint64_t t = pa >> 6;
            Line* s = &l[(size_t)(t & (sets - 1)) * ways];
            for (unsigned w = 0; w < ways; w++) if (s[w].st && s[w].tag == t) return &s[w];
            return nullptr;
        }
        Line* victim(uint64_t pa) {
            Line* s = &l[(size_t)((pa >> 6) & (sets - 1)) * ways];
            Line* v = &s[0];
            for (unsigned w = 0; w < ways; w++) {
                if (!s[w].st) return &s[w];
                if (s[w].lru < v->lru) v = &s[w];
            }
            return v;
        }
        void touch(Line* x) { x->lru = ++clock; }
    };
    struct Btb { uint64_t pc = ~0ull, target = 0; bool valid = false; };
    struct TageE { int8_t ctr = 0; uint8_t tag = 0, u = 0; bool valid = false; };
    struct Tlb { uint64_t vpn = 0, base = 0; uint32_t lru = 0; uint8_t sh = 0; bool valid = false; };
    struct Core {
        Cache ic, dc;
        uint64_t ready[64] = {};
        bool fromLoad[64] = {}, fromFast[64] = {};  // who wrote each register last
        // The instructions issued in cycle `last`.
        uint64_t pcPa = 0;
        uint64_t sfbShadow = ~0ull;  // pc of the instruction a predicated branch covers
        uint32_t prevInsn = 0;
        uint64_t prevT = ~0ull;
        bool prevFused = false;
        int8_t gRd[8] = {}, gAluRd[8] = {};
        unsigned gAluN = 0;
        bool inGroupAlu(int r) const { for (unsigned i = 0; i < gAluN; i++) if (gAluRd[i] == r) return true; return false; }
        unsigned gN = 0, gMem = 0, gCtl = 0, gMul = 0, gFp = 0;
        bool gSerial = false, gTaken = false, lastMiss = false;
        struct Stride { uint64_t pc = ~0ull, last = 0; int64_t stride = 0; uint8_t conf = 0; };
        Stride stride[16];
        std::vector<uint64_t> pfDone;  // when each prefetch in flight lands
        bool inGroup(int r) const { for (unsigned i = 0; i < gN; i++) if (gRd[i] == r) return true; return false; }
        uint64_t last = 0, fetchReady = 0, missDone = 0, divFree = 0, fdivFree = 0;
        uint64_t curLine = ~0ull;
        unsigned slot = 0;
        std::vector<uint8_t> pht, bim, chooser;
        uint64_t ghr = 0;  // global history, newest in bit 0
        std::vector<TageE> tg[4];
        std::vector<Btb> itc;
        uint64_t tageTick = 0;
        struct LoopE { uint64_t pc = ~0ull; uint16_t trip = 0, iter = 0; uint8_t conf = 0; };
        LoopE loops[16];
        std::vector<Btb> btb;
        std::vector<uint64_t> ras;
        unsigned rasTop = 0, rasN = 0;
        std::vector<Tlb> itlb, dtlb;
        uint32_t tclock = 0;
        bool started = false;
        Stats st;
    };

    static void setReady(Core& c, int r, uint64_t t) { if (r > 0) c.ready[r] = t; }
    void mispredict(Core& c, uint64_t t) {
        c.st.mispredicts++;
        c.lastMiss = true;
        refetch(c, t, cfg.mispredict);
    }
    static void refetch(Core& c, uint64_t t, unsigned bubbles) {
        const uint64_t f = t + 1 + bubbles;
        if (c.fetchReady < f) c.fetchReady = f;
        c.curLine = ~0ull;  // the refetch reads the line again
    }
    void push(Core& c, uint64_t ret) {
        if (!cfg.ras) return;
        c.ras[c.rasTop] = ret;
        c.rasTop = (c.rasTop + 1) % cfg.ras;
        if (c.rasN < cfg.ras) c.rasN++;
    }
    // A conditional branch at pc: the predicted direction; the tables then
    // learn the outcome.
    // Macro-op fusion: is (a, b) a pair ID turns into one operation?
    static bool fusible(uint32_t a, uint32_t b) {
        const unsigned oa = a & 0x7f, ob = b & 0x7f, rda = (a >> 7) & 31, rdb = (b >> 7) & 31,
                       r1b = (b >> 15) & 31, r2b = (b >> 20) & 31, f3a = (a >> 12) & 7, f3b = (b >> 12) & 7;
        if (!rda) return false;
        const bool addiB = (ob == 0x13 || ob == 0x1b) && f3b == 0;
        const bool loadB = ob == 0x03;
        if (oa == 0x37) return addiB && rdb == rda && r1b == rda;                              // LUI + ADDI(W)
        if (oa == 0x17) return rdb == rda && r1b == rda && (addiB || loadB) ||                 // AUIPC + ADDI / load
                               (ob == 0x67 && r1b == rda);                                      // AUIPC + JALR
        if (oa == 0x13 && f3a == 1) {                                                           // SLLI
            if (ob == 0x13 && f3b == 5 && (b >> 26) == 0 && rdb == rda && r1b == rda) return true;  // + SRLI
            if (ob == 0x33 && f3b == 0 && (b >> 25) == 0 && rdb == rda && (r1b == rda || r2b == rda)) return true;  // + ADD
        }
        if (((oa == 0x33 && f3a == 0 && (a >> 25) == 0) || (oa == 0x13 && f3a == 0)) && loadB && rdb == rda && r1b == rda)
            return true;                                                                        // ADD/ADDI + load
        return false;
    }
    static void bump(uint8_t& v, bool up) { if (up ? v < 3 : v > 0) v += up ? 1 : -1; }
    static unsigned fold(uint64_t h, unsigned len, unsigned bits) {
        if (len < 64) h &= (1ull << len) - 1;
        unsigned r = 0;
        for (unsigned i = 0; i < len; i += bits) r ^= (unsigned)(h >> i);
        return r & ((1u << bits) - 1);
    }
    bool predictCond(Core& c, uint64_t pc, bool taken) {
        const uint64_t a = pc >> 1;
        const unsigned m = cfg.bht - 1;
        bool pred;
        if (cfg.bp == 0) {
            uint8_t& v = c.bim[a & m];
            pred = v >= 2;
            bump(v, taken);
        } else if (cfg.bp == 1) {
            uint8_t& v = c.pht[(a ^ c.ghr) & m];
            pred = v >= 2;
            bump(v, taken);
        } else if (cfg.bp == 2) {
            uint8_t& bi = c.bim[a & m];
            uint8_t& gs = c.pht[(a ^ c.ghr) & m];
            uint8_t& ch = c.chooser[a & m];
            const bool pb = bi >= 2, pg = gs >= 2;
            pred = ch >= 2 ? pg : pb;
            if (pb != pg) bump(ch, pg == taken);
            bump(bi, taken);
            bump(gs, taken);
        } else {
            pred = tage(c, a, taken);
        }
        if (cfg.loop) pred = loopPredict(c, pc, taken, pred);
        return pred;
    }
    bool tage(Core& c, uint64_t a, bool taken) {
        static const unsigned hl[4] = {5, 11, 22, 44};
        unsigned bits = 0;
        while ((1u << bits) < cfg.tage) bits++;
        unsigned idx[4];
        uint8_t tag[4];
        int prov = -1, alt = -1;
        for (int i = 3; i >= 0; i--) {
            idx[i] = (unsigned)((a ^ (a >> bits) ^ fold(c.ghr, hl[i], bits)) & (cfg.tage - 1));
            tag[i] = (uint8_t)((a ^ fold(c.ghr, hl[i], 8) ^ (fold(c.ghr, hl[i], 7) << 1)) & 0xff);
            const TageE& e = c.tg[i][idx[i]];
            if (e.valid && e.tag == tag[i]) { if (prov < 0) prov = i; else if (alt < 0) alt = i; }
        }
        uint8_t& base = c.bim[a & (cfg.bht - 1)];
        const bool basePred = base >= 2;
        const bool altPred = alt >= 0 ? c.tg[alt][idx[alt]].ctr >= 0 : basePred;
        bool pred = altPred;
        if (prov >= 0) {
            TageE& e = c.tg[prov][idx[prov]];
            const bool weakNew = (e.ctr == 0 || e.ctr == -1) && e.u == 0;
            pred = weakNew ? altPred : e.ctr >= 0;
            const bool provPred = e.ctr >= 0;
            if (provPred != altPred) { if (provPred == taken) { if (e.u < 3) e.u++; } else if (e.u) e.u--; }
            if (taken ? e.ctr < 3 : e.ctr > -4) e.ctr += taken ? 1 : -1;
        } else {
            bump(base, taken);
        }
        if (pred != taken && prov < 3) {  // take an entry in a longer table
            bool done = false;
            for (int i = prov + 1; i < 4 && !done; i++) {
                TageE& e = c.tg[i][idx[i]];
                if (!e.valid || e.u == 0) { e = TageE{(int8_t)(taken ? 0 : -1), tag[i], 0, true}; done = true; }
            }
            if (!done) for (int i = prov + 1; i < 4; i++) { TageE& e = c.tg[i][idx[i]]; if (e.u) e.u--; }
        }
        if (++c.tageTick % 262144 == 0)  // age the useful bits
            for (auto& tb : c.tg) for (auto& e : tb) e.u >>= 1;
        return pred;
    }
    bool loopPredict(Core& c, uint64_t pc, bool taken, bool pred) {
        Core::LoopE& e = c.loops[(pc >> 1) & 15];
        if (e.pc != pc) {
            if (e.conf == 0) { e = Core::LoopE{}; e.pc = pc; e.iter = taken; }
            else e.conf--;
            return pred;
        }
        bool out = pred;
        if (e.conf >= 2 && e.trip) out = e.iter + 1 < e.trip;  // taken until the last trip
        if (taken) { if (e.iter < 0xffff) e.iter++; }
        else {
            const uint16_t trip = (uint16_t)(e.iter + 1);
            if (trip == e.trip) { if (e.conf < 3) e.conf++; }
            else { e.trip = trip; e.conf = 0; }
            e.iter = 0;
        }
        return out;
    }

    static void flushTlbs(Core& c) {
        for (Tlb& e : c.itlb) e.valid = false;
        for (Tlb& e : c.dtlb) e.valid = false;
    }

    // Translation: the physical address of va, and when it is known (t
    // moves on by the walk on a TLB miss).
    uint64_t xlat(Core& c, unsigned id, std::vector<Tlb>& tlb, uint64_t va, unsigned priv, uint64_t satp, uint64_t& t) {
        const unsigned mode = (unsigned)(satp >> 60);
        if (priv == 3 || mode < 8 || mode > 10) return va;
        const unsigned levels = mode - 5;
        const uint64_t vpn = (va >> 12) & ((1ull << (9 * levels)) - 1);
        for (Tlb& e : tlb)
            if (e.valid && (vpn >> e.sh) == e.vpn) {
                e.lru = ++c.tclock;
                return e.base + (va & ((1ull << (12 + e.sh)) - 1));
            }
        c.st.tlbMiss++;
        uint64_t a = (satp & ((1ull << 44) - 1)) << 12;
        for (int lv = (int)levels - 1; lv >= 0; lv--) {
            const uint64_t pteA = a + ((vpn >> (9 * lv)) & 511) * 8;
            t = l2(id, pteA, A_WALK, t);
            const uint8_t* m = phys ? phys(pteA, 8) : nullptr;
            if (!m) return va;
            uint64_t pte;
            memcpy(&pte, m, 8);
            if (!(pte & 1)) return va;  // the hart took the fault
            const uint64_t ppnA = ((pte >> 10) & ((1ull << 44) - 1)) << 12;
            if (pte & 0xa) {  // a leaf
                const uint8_t sh = (uint8_t)(9 * lv);
                Tlb* v = &tlb[0];
                for (Tlb& e : tlb) { if (!e.valid) { v = &e; break; } if (e.lru < v->lru) v = &e; }
                *v = Tlb{vpn >> sh, ppnA & ~((1ull << (12 + sh)) - 1), ++c.tclock, sh, true};
                return v->base + (va & ((1ull << (12 + sh)) - 1));
            }
            a = ppnA;
        }
        return va;
    }

    static unsigned dataPriv(const Pre& p) {
        return (p.priv == 3 && (p.mstatus & (1u << 17))) ? (unsigned)((p.mstatus >> 11) & 3) : p.priv;
    }

    void fetch(Core& c, unsigned id, const Pre& p, uint64_t base) {
        for (uint64_t va : {p.pc, p.pc + p.len - 1}) {
            // The line is asked for in IF1, three cycles before EX.
            uint64_t req = (c.fetchReady > base ? c.fetchReady : base);
            req = req >= 3 ? req - 3 : 0;
            const uint64_t t0 = req;
            const uint64_t pa = xlat(c, id, c.itlb, va, p.priv, p.satp, req);
            if (va == p.pc) c.pcPa = pa;
            const uint64_t line = pa >> 6;
            if (line == c.curLine) continue;
            c.curLine = line;
            c.st.icAcc++;
            const uint8_t* m = phys ? phys(pa & ~63ull, 1) : nullptr;
            if (!m) { if (c.fetchReady < req + cfg.mmioLat + 3) c.fetchReady = req + cfg.mmioLat + 3; continue; }  // code in a device
            if (Cache::Line* x = c.ic.find(pa)) {
                c.ic.touch(x);
                if (req != t0 && c.fetchReady < req + 3) c.fetchReady = req + 3;  // the walk
                continue;
            }
            c.st.icMiss++;
            const uint64_t done = l2(id, pa, A_IFETCH, req);
            Cache::Line* v = c.ic.victim(pa);
            if (v->st) dropSharer(id, v->tag << 6, true);
            *v = Cache::Line{};
            v->tag = pa >> 6;
            v->st = 1;
            c.ic.touch(v);
            if (c.fetchReady < done + 3) c.fetchReady = done + 3;
        }
    }

    // A load, store or AMO issuing at t: the cycle it really issues in (a
    // second miss holds it and the pipeline).
    uint64_t memory(Core& c, unsigned id, const Pre& p, const Dec& d, uint64_t t) {
        int64_t imm;
        const unsigned op = p.insn & 0x7f;
        if (op == 0x23 || op == 0x27) imm = (int32_t)(((p.insn >> 25) << 5) | ((p.insn >> 7) & 31)) << 20 >> 20;
        else if (op == 0x2f) imm = 0;
        else imm = (int32_t)p.insn >> 20;
        const uint64_t va = p.base + (uint64_t)imm;
        uint64_t m = t + 1;  // MEM
        const uint64_t m0 = m;
        const uint64_t pa = xlat(c, id, c.dtlb, va, dataPriv(p), p.satp, m);
        if (m != m0) {  // the walk held the pipeline
            t += m - m0;
        }
        c.st.dcAcc++;
        const bool ram = phys && phys(pa & ~63ull, 1);
        if (!ram) {  // a device: uncached, in order, the pipeline waits
            const uint64_t done = m + cfg.mmioLat;
            if (d.k != K_STORE) setReady(c, d.rd, done + 1);
            if (d.k != K_STORE) t = done > 1 ? (done - 1 > t ? done - 1 : t) : t;
            return t;
        }
        Cache::Line* x = c.dc.find(pa);
        const bool needM = d.st;
        if (x && (!needM || x->st >= 2)) {  // a hit
            c.dc.touch(x);
            if (needM) x->st = 3;
            uint64_t data = m + cfg.loadUse - 1;
            const bool pfHit = x->pf;
            if (x->pf) { x->pf = false; c.st.pfUseful++; }
            if (x->fillAt + 1 > data) { data = x->fillAt + 1; c.st.pfLate++; }  // a prefetch still on its way
            if (d.k == K_LOAD) setReady(c, d.rd, data);
            if (d.k == K_AMO) setReady(c, d.rd, data + 1);
            if (cfg.prefetch) train(c, id, p.pc, pa, pfHit, m);
            return t;
        }
        c.st.dcMiss++;
        if (c.missDone > m) {  // a second miss waits for the first
            t += c.missDone - m;
            m = c.missDone;
        }
        bool excl = false;
        const uint64_t done = l2(id, pa, needM ? A_GETM : A_GETS, m, &excl);
        if (!x) {
            x = c.dc.victim(pa);
            if (x->st) {
                if (x->st == 3) l2(id, x->tag << 6, A_PUTM, done);
                dropSharer(id, x->tag << 6, false);
            }
            *x = Cache::Line{};
            x->tag = pa >> 6;
        }
        x->st = needM ? 3 : excl ? 2 : 1;
        c.dc.touch(x);
        c.missDone = done;
        c.lastMiss = true;  // a missed load's data comes late: no late-ALU shortcut
        if (d.k == K_LOAD) setReady(c, d.rd, done + 1);
        if (d.k == K_AMO) { setReady(c, d.rd, done + 2); t = done > t ? done : t; }  // AMOs wait for their line
        if (cfg.prefetch) train(c, id, p.pc, pa, true, m);
        return t;
    }

    // The prefetcher sees a demand access (trigger: a miss or the first use
    // of a prefetched line) and asks for lines ahead.
    void train(Core& c, unsigned id, uint64_t pc, uint64_t pa, bool trigger, uint64_t m) {
        if (cfg.prefetch == 1) {
            if (!trigger) return;
            for (unsigned k = 1; k <= cfg.pfDegree; k++) prefetchLine(c, id, pa + 64ull * k, pa, m);
            return;
        }
        Core::Stride& e = c.stride[(pc >> 1) & 15];
        if (e.pc != pc) { e = Core::Stride{pc, pa, 0, 0}; return; }
        const int64_t st = (int64_t)(pa - e.last);
        if (st == 0) return;
        if (st == e.stride) { if (e.conf < 3) e.conf++; }
        else { e.stride = st; e.conf = 0; }
        e.last = pa;
        if (e.conf < 1) return;
        // A stride under a line steps a line at a time, once per line.
        int64_t step = st;
        if (st > -64 && st < 64) {
            if ((pa >> 6) == ((pa - (uint64_t)st) >> 6)) return;
            step = st > 0 ? 64 : -64;
        }
        for (unsigned k = 1; k <= cfg.pfDegree; k++) prefetchLine(c, id, pa + (uint64_t)(step * (int64_t)k), pa, m);
    }
    void prefetchLine(Core& c, unsigned id, uint64_t a, uint64_t from, uint64_t m) {
        if ((a >> 12) != (from >> 12) || (a >> 6) == (from >> 6)) return;  // same page, another line
        if (c.dc.find(a)) return;
        if (!phys || !phys(a & ~63ull, 1)) return;
        unsigned busy = 0;
        for (uint64_t d : c.pfDone) busy += d > m;
        if (busy >= cfg.pfQueue) return;
        bool excl = false;
        const uint64_t done = l2(id, a, A_GETS, m, &excl);
        Cache::Line* x = c.dc.victim(a);
        if (x->st) {
            if (x->st == 3) l2(id, x->tag << 6, A_PUTM, done);
            dropSharer(id, x->tag << 6, false);
        }
        *x = Cache::Line{};
        x->tag = a >> 6;
        x->st = excl ? 2 : 1;
        x->fillAt = done;
        x->pf = true;
        c.dc.touch(x);
        size_t i = 0;
        while (i < c.pfDone.size() && c.pfDone[i] > m) i++;
        if (i == c.pfDone.size()) c.pfDone.push_back(done); else c.pfDone[i] = done;
        c.st.pfIssued++;
    }

    enum Access { A_IFETCH, A_GETS, A_GETM, A_PUTM, A_WALK };
    static constexpr size_t RES = 1u << 16;
    // The first cycle from t on where n cycles in a row are free, taken.
    static uint64_t reserve(std::vector<uint64_t>& r, uint64_t t, unsigned n) {
        for (;; t++) {
            bool free = true;
            for (unsigned k = 0; k < n && free; k++) free = r[(t + k) & (RES - 1)] != t + k;
            if (free) {
                for (unsigned k = 0; k < n; k++) r[(t + k) & (RES - 1)] = t + k;
                return t;
            }
        }
    }
    // An L2 access by core id at cycle t: when its data is back.
    uint64_t l2(unsigned id, uint64_t pa, Access a, uint64_t t, bool* excl = nullptr) {
        Core& c = cores_[id];
        const uint64_t s = reserve(bankRes_[(pa >> 6) & (cfg.l2Banks - 1)], t, cfg.l2Busy);
        uint64_t done = s + cfg.l2Lat;
        if (a != A_PUTM) c.st.l2Acc++;
        Cache::Line* L = l2_.find(pa);
        if (!L) {
            if (a != A_PUTM) c.st.l2Miss++;
            const uint64_t m = reserve(memRes_, done, cfg.memBusy);
            done = m + cfg.memLat;
            L = l2_.victim(pa);
            if (L->st) {
                // Inclusive: the L1s give the old line up.
                const uint64_t old = L->tag << 6;
                for (unsigned k = 0; k < cores_.size(); k++) {
                    if (L->shI >> k & 1) if (Cache::Line* y = cores_[k].ic.find(old)) *y = Cache::Line{};
                    if (L->shD >> k & 1) if (Cache::Line* y = cores_[k].dc.find(old)) { if (y->st == 3) L->dirty = true; *y = Cache::Line{}; }
                }
                if (L->dirty) reserve(memRes_, done, cfg.memBusy);  // written back behind the fill
            }
            *L = Cache::Line{};
            L->tag = pa >> 6;
            L->st = 1;
        }
        l2_.touch(L);
        const uint8_t me = (uint8_t)(1u << id);
        switch (a) {
            case A_IFETCH: L->shI |= me; break;
            case A_WALK:
                if (L->owner >= 0 && L->owner != (int)id) {
                    if (Cache::Line* y = cores_[L->owner].dc.find(pa)) if (y->st == 3) { done += cfg.dirtyLat; c.st.snoops++; }
                }
                break;
            case A_GETS:
                if (L->owner >= 0 && L->owner != (int)id) {
                    Cache::Line* y = cores_[L->owner].dc.find(pa);
                    done += y && y->st == 3 ? cfg.dirtyLat : cfg.snoopLat;
                    if (y && y->st == 3) L->dirty = true;
                    if (y) y->st = 1;
                    L->owner = -1;
                    c.st.snoops++;
                }
                L->shD |= me;
                if (L->shD == me) { L->owner = (int8_t)id; if (excl) *excl = true; }
                break;
            case A_GETM: {
                const uint8_t others = L->shD & (uint8_t)~me;
                if (others) {
                    bool dirty = false;
                    for (unsigned k = 0; k < cores_.size(); k++)
                        if (others >> k & 1)
                            if (Cache::Line* y = cores_[k].dc.find(pa)) { if (y->st == 3) dirty = true; *y = Cache::Line{}; }
                    if (dirty) L->dirty = true;
                    done += dirty ? cfg.dirtyLat : cfg.snoopLat;
                    c.st.snoops++;
                }
                L->shD = me;
                L->owner = (int8_t)id;
                break;
            }
            case A_PUTM: L->dirty = true; break;
        }
        return done;
    }
    void dropSharer(unsigned id, uint64_t pa, bool icache) {
        if (Cache::Line* L = l2_.find(pa)) {
            if (icache) L->shI &= (uint8_t)~(1u << id);
            else {
                L->shD &= (uint8_t)~(1u << id);
                if (L->owner == (int)id) L->owner = -1;
            }
        }
    }

    std::vector<Core> cores_;
    Cache l2_;
    std::vector<std::vector<uint64_t>> bankRes_;
    std::vector<uint64_t> memRes_;
};

}  // namespace vp
