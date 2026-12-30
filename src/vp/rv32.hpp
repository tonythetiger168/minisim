// rv32.hpp - the RISC-V hart: RV32IMAC or RV64IMAC with Zicsr, Zifencei,
// machine, supervisor and user modes, and the compressed-instruction expander.
//
// Registers and CSRs are 64 bits wide. An RV32 hart keeps every register
// sign-extended from bit 31 (as an RV64 hart running RV32 code would), so
// most instructions need no separate 32-bit form.
//
// The hart's state is plain data; the instruction loop that runs it is in
// machine.hpp, because memory access belongs to the platform (devices, the
// per-hart write buffers of a parallel round, watchpoints, HTIF).
#pragma once

#include <memory>
#include <mutex>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

namespace vp {

// Per-hart write buffer for a parallel round: a hart's stores land here and
// its loads see them, while every other hart sees memory as it was when the
// round began. At the end of the round the buffers are written back in hart
// order, so the result does not depend on how the harts were scheduled onto
// threads.
struct Overlay {
    struct Page {
        uint8_t d[4096];
        uint64_t m[64];   // bit i: d[i] holds a byte this hart wrote
        uint8_t* base;    // the page in the device's memory
        bool has(unsigned i) const { return (m[i >> 6] >> (i & 63)) & 1; }
        void set(unsigned i) { m[i >> 6] |= 1ull << (i & 63); }
    };
    std::unordered_map<uint64_t, Page*> map;
    std::vector<std::pair<uint64_t, Page*>> dirty;  // in the order first written
    std::vector<Page*> spare;
    // A direct-mapped cache in front of the map, holding misses as well.
    uint64_t tag[32];
    Page* ptr[32];
    Overlay() { clearCache(); }
    void clearCache() { for (auto& t : tag) t = ~0ull; }

    ~Overlay() {
        for (auto& [k, p] : map) delete p;
        for (Page* p : spare) delete p;
    }
    bool empty() const { return dirty.empty(); }
    Page* find(uint64_t pg) {
        unsigned i = pg & 31;
        if (tag[i] == pg) return ptr[i];
        auto it = map.find(pg);
        Page* p = it == map.end() ? nullptr : it->second;
        tag[i] = pg;
        ptr[i] = p;
        return p;
    }
    Page* touch(uint64_t pg, uint8_t* base) {
        Page* p = find(pg);
        if (p) return p;
        if (!spare.empty()) { p = spare.back(); spare.pop_back(); }
        else p = new Page;
        memset(p->m, 0, sizeof p->m);
        p->base = base;
        map[pg] = p;
        dirty.emplace_back(pg, p);
        tag[pg & 31] = pg;
        ptr[pg & 31] = p;
        return p;
    }
    // Write the buffer back and empty it. Returns the pages written, so the
    // caller can break other harts' LR reservations on them.
    template<typename F>
    void commit(F&& onPage) {
        for (auto& [pg, p] : dirty) {
            for (unsigned w = 0; w < 64; w++) {
                uint64_t bits = p->m[w];
                if (bits == ~0ull) { memcpy(p->base + 64 * w, p->d + 64 * w, 64); continue; }
                while (bits) {
                    unsigned b = (unsigned)__builtin_ctzll(bits);
                    bits &= bits - 1;
                    p->base[64 * w + b] = p->d[64 * w + b];
                }
            }
            onPage(pg);
            spare.push_back(p);
        }
        dirty.clear();
        map.clear();
        clearCache();
    }
};

enum class Stop : uint8_t {
    Budget,   // reached the end of its cycle budget
    Pending,  // stopped before an access that must wait for the ordered phase
    Break,    // a breakpoint, a watchpoint or a single step (for the debugger)
    Exit      // the platform asked to stop
};

// mstatus bits mvplat implements.
enum : uint32_t {
    MSTATUS_MIE = 1u << 3,
    MSTATUS_MPIE = 1u << 7,
    MSTATUS_MPP = 3u << 11,
    MSTATUS_MPRV = 1u << 17,
    MSTATUS_TW = 1u << 21,
    MSTATUS_SIE = 1u << 1,
    MSTATUS_SPIE = 1u << 5,
    MSTATUS_SPP = 1u << 8,
    MSTATUS_SUM = 1u << 18,
    MSTATUS_MXR = 1u << 19,
    MSTATUS_TVM = 1u << 20,
    MSTATUS_TSR = 1u << 22,
    MSTATUS_FS = 3u << 13,
    MSTATUS_VS = 3u << 9,
    // The view of mstatus that sstatus is.
    SSTATUS_MASK = (1u << 1) | (1u << 5) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 13) | (1u << 14) | (1u << 18) | (1u << 19),
};
enum : uint32_t { MIP_MSIP = 1u << 3, MIP_MTIP = 1u << 7, MIP_MEIP = 1u << 11,
                  MIP_SSIP = 1u << 1, MIP_STIP = 1u << 5, MIP_SEIP = 1u << 9,
                  // H: the VS-level interrupts (hvip) and guest external (no guest files: never set)
                  MIP_VSSIP = 1u << 2, MIP_VSTIP = 1u << 6, MIP_VSEIP = 1u << 10, MIP_SGEIP = 1u << 12,
                  MIP_VS = MIP_VSSIP | MIP_VSTIP | MIP_VSEIP };
// H: mstatus.GVA and MPV (RV64), and hstatus.
constexpr uint64_t MSTATUS_GVA = 1ull << 38, MSTATUS_MPV = 1ull << 39;
enum : uint64_t {
    HSTATUS_VSBE = 1u << 5, HSTATUS_GVA = 1u << 6, HSTATUS_SPV = 1u << 7, HSTATUS_SPVP = 1u << 8,
    HSTATUS_HU = 1u << 9, HSTATUS_VTVM = 1u << 20, HSTATUS_VTW = 1u << 21, HSTATUS_VTSR = 1u << 22,
    HSTATUS_VSXL64 = 2ull << 32,
};

// vtype as a hart holds it (vill is a flag of its own): SEW in bits, log2
// LMUL from -3 to 3, and the tail and mask agnostic bits.
struct VType {
    unsigned sew = 8;
    int lmul = 0;
    bool ta = false, ma = false;
};

struct Hart {
    unsigned id = 0;
    bool rv64 = false;
    uint64_t x[32] = {};
    // F and D: the floating-point registers (a single is NaN-boxed: the
    // upper 32 bits all ones) and fcsr (frm << 5 | fflags).
    uint64_t f[32] = {};
    uint32_t fcsr = 0;
    // V: VLEN bits per register (up to VLEN_MAX), one array so that a
    // register group is contiguous; vl, vstart, vtype, vxrm, vxsat.
    static constexpr unsigned VLEN_MAX = 1024;
    unsigned vlen = 128;
    alignas(16) uint8_t vr[32 * VLEN_MAX / 8] = {};
    uint64_t vl = 0, vstart = 0, vtypeRaw = 0;
    VType vt;
    bool vill = true;
    uint8_t vxrm = 0, vxsat = 0;
    uint64_t pc = 0;
    uint64_t cycle = 0, instret = 0;
    int64_t cycleAdj = 0, instretAdj = 0;  // what software wrote to mcycle / minstret
    uint8_t priv = 3;
    uint64_t mstatus = 0, mtvec = 0, mscratch = 0, mepc = 0, mcause = 0, mtval = 0;
    uint32_t mie = 0, mip = 0, mcounteren = 0, mcountinhibit = 0;
    uint8_t pmpcfg[16] = {};
    uint64_t pmpaddr[16] = {};
    // Supervisor mode.
    uint64_t stvec = 0, sscratch = 0, sepc = 0, scause = 0, stval = 0, satp = 0;
    uint32_t scounteren = 0;
    uint32_t medeleg = 0, mideleg = 0;
    bool pbmte = false;  // menvcfg.PBMTE (Svpbmt, RV64)
    uint32_t mipSw = 0;  // SSIP, STIP, SEIP (and hvip's VS bits) as software wrote them
    uint32_t mipExt = 0; // MSIP, MTIP, MEIP, SEIP from the CLINT and the PLIC
    // H extension (RV64, misa.H): the virtualization mode V and the
    // hypervisor and virtual supervisor CSRs. In V=1 the supervisor CSRs
    // software names are the VS ones (Machine::csrRead).
    bool virt = false;
    uint64_t hstatus = HSTATUS_VSXL64, hedeleg = 0, htval = 0, htinst = 0, hgatp = 0, htimedelta = 0;
    uint64_t mtval2 = 0, mtinst = 0;
    uint32_t hideleg = 0, hcounteren = 0;
    bool hpbmte = false;  // henvcfg.PBMTE
    uint64_t vsstatus = 0, vstvec = 0, vsscratch = 0, vsepc = 0, vscause = 0, vstval = 0, vsatp = 0;
    // A guest-page fault's guest physical address and its transformed
    // instruction (htval/mtval2 and htinst/mtinst), for the trap.
    uint64_t faultGpa = 0, faultTinst = 0;
    bool csrVi = false;  // the last refused CSR access is a virtual-instruction fault, not an illegal one
    bool hlv = false;   // an HLV, HLVX or HSV is accessing memory
    bool hlvx = false;  // ... an HLVX: execute permission instead of read
    // Is paging on (Sv32 on RV32; Sv39, Sv48 or Sv57 on RV64; in V=1 either stage)?
    __attribute__((always_inline)) bool paging() const {
        if (__builtin_expect(virt, 0)) return (vsatp >> 60) != 0 || (hgatp >> 60) != 0;
        return rv64 ? (satp >> 60) != 0 : (satp >> 31) != 0;
    }
    // Floating-point and vector state: on (FS or VS not Off; in V=1 in
    // vsstatus too), and marked dirty (in both).
    __attribute__((always_inline)) bool fsOn() const { return (mstatus & MSTATUS_FS) && (!virt || (vsstatus & MSTATUS_FS)); }
    __attribute__((always_inline)) bool vsOn() const { return (mstatus & MSTATUS_VS) && (!virt || (vsstatus & MSTATUS_VS)); }
    __attribute__((always_inline)) void dirtyFs() { mstatus |= MSTATUS_FS; if (virt) vsstatus |= MSTATUS_FS; }
    __attribute__((always_inline)) void dirtyVs() { mstatus |= MSTATUS_VS; if (virt) vsstatus |= MSTATUS_VS; }
    // Values as the hart's XLEN sees them: sign-extended from bit 31 on RV32.
    uint64_t sx(uint64_t v) const { return rv64 ? v : (uint64_t)(int64_t)(int32_t)v; }
    // Addresses and the pc: zero-extended from bit 31 on RV32.
    uint64_t ax(uint64_t v) const { return rv64 ? v : (uint32_t)v; }
    // Translations, by virtual page (direct mapped); flushed by SFENCE.VMA
    // and by a write to satp.
    struct Tlb { uint64_t vpn, ppn; uint8_t pte; bool valid; };
    static constexpr unsigned TLB_SIZE = 256;
    Tlb tlb[TLB_SIZE] = {};
    void flushTlb() {
        for (auto& t : tlb) t.valid = false;
        fpVpn = ~0ull;
        flushFetchPages();
        flushDataPages();
        supers.clear();
        superMany = false;
    }
    // The superpages (and Svnapot 64 KiB pages) translations came from since
    // the last full flush, as va >> their size's shift; past 32 of them,
    // superMany. SFENCE.VMA at an address none of them holds only has the
    // 4 KiB page at va to drop.
    struct Super { uint64_t key; uint8_t sh; };
    std::vector<Super> supers;
    bool superMany = false;
    void noteSuper(uint64_t va, unsigned sh) {
        for (const Super& e : supers)
            if (e.sh == sh && e.key == va >> sh) return;
        if (supers.size() < 32) supers.push_back({va >> sh, (uint8_t)sh});
        else superMany = true;
    }
    // SFENCE.VMA with an address (RV64): what came from the leaf entry that
    // maps va. Unless va is in a superpage something was translated through
    // (supers), that is only va's own 4 KiB page; else it may be a superpage
    // up to 1 GiB (512 GiB, 256 TiB with Sv48, Sv57), so everything in va's
    // 1 GiB with Sv39. Translated code finds the fetch pages dropped here in
    // fpRegions (Machine::jitRunPg).
    std::vector<Super> fpRegions;  // va >> sh of each
    void flushTlbAt(uint64_t va) {
        const unsigned levels = (unsigned)(satp >> 60) - 5;  // Sv39: 3
        bool inSuper = superMany;
        for (const Super& e : supers) inSuper |= e.key == va >> e.sh;
        if (!inSuper) {  // a 4 KiB page, if anything cached it
            const uint64_t vpn = (va >> 12) & ((1ull << (9 * levels)) - 1), pg = va >> 12;
            Tlb& t = tlb[vpn & (TLB_SIZE - 1)];
            if (t.valid && t.vpn == vpn) t.valid = false;
            fpVpn = ~0ull;
            FetchPage& f = fp[pg & (FP_SIZE - 1)];
            if (f.vpn == pg) f.vpn = ~0ull;
            const uint64_t tagMask = (1ull << 52) - 1;
            for (DataPage* c : {dl, ds}) {
                DataPage& e = c[pg & (DP_SIZE - 1)];
                if (e.tag != ~0ull && (e.tag & tagMask) == (pg & tagMask)) e.tag = ~0ull;
            }
            if (fpRegions.size() < 16) fpRegions.push_back({pg, 12});
            else { fpRegions.clear(); flushFetchPages(); }
            return;
        }
        const unsigned rsh = 12 + 9 * (levels - 1);          // the largest superpage
        const uint64_t r = va >> rsh, vmask = (1ull << (9 * levels)) - 1;
        const uint64_t tr = ((va >> 12) & vmask) >> (rsh - 12);
        for (auto& t : tlb)
            if (t.valid && (t.vpn >> (rsh - 12)) == tr) t.valid = false;
        fpVpn = ~0ull;
        for (auto& e : fp)
            if (e.vpn != ~0ull && (e.vpn >> (rsh - 12)) == r) e.vpn = ~0ull;
        const uint64_t tagMask = (1ull << 52) - 1;
        for (auto& e : dl)
            if (e.tag != ~0ull && ((e.tag & tagMask) >> (rsh - 12)) == (r & (tagMask >> (rsh - 12)))) e.tag = ~0ull;
        for (auto& e : ds)
            if (e.tag != ~0ull && ((e.tag & tagMask) >> (rsh - 12)) == (r & (tagMask >> (rsh - 12)))) e.tag = ~0ull;
        if (fpRegions.size() < 16) fpRegions.push_back({r, (uint8_t)rsh});
        else { fpRegions.clear(); flushFetchPages(); }
    }
    // Pages of plain memory that loads (dl) and stores (ds) with paging on
    // last went to: va >> 12, where the page is in host memory, and the
    // privilege, SUM and MXR they were checked with. Each one was translated
    // (with A, and D for a store, set) and found allowed by PMP as a whole.
    // Emptied with the TLB and by PMP writes.
    // tag: va >> 12 | the key << 52 (no virtual page number reaches bit 52;
    // ~0, empty, is no tag). An access of n bytes at va hits when its last
    // byte's tag is the entry's at its first byte's index, so one compare
    // also catches an access across two pages.
    struct DataPage { uint64_t tag = ~0ull; uint8_t* host = nullptr; };
    static uint64_t dpTag(uint64_t va, uint32_t ctx) { return va >> 12 | (uint64_t)ctx << 52; }
    static constexpr unsigned DP_SIZE = 2048;
    DataPage dl[DP_SIZE], ds[DP_SIZE];
    // The tags carry an epoch (Machine::dataCtx, bits 56..63): a flush
    // starts a new one, and only every 254th empties the arrays.
    uint32_t dpEpoch = 1;
    void flushDataPages() {
        if (++dpEpoch < 255) return;
        dpEpoch = 1;
        for (auto& e : dl) e.tag = ~0ull;
        for (auto& e : ds) e.tag = ~0ull;
    }
    // The page instructions were last fetched from, translated and found
    // executable by PMP as a whole: va >> 12, the physical page, and the
    // privilege it was checked at. Emptied with the TLB and by PMP writes.
    uint64_t fpVpn = ~0ull, fpPa = 0;
    unsigned fpPriv = 0;
    // The fast loop's record of pages instructions were fetched from the same
    // way (fpVpn and fpPriv as each was set), by virtual page.
    struct FetchPage { uint64_t vpn = ~0ull; unsigned priv = 0; uint64_t pa = 0; };
    static constexpr unsigned FP_SIZE = 256;
    FetchPage fp[FP_SIZE];
    uint32_t fpGen = 0;  // counts the flushes below
    void flushFetchPages() { for (auto& e : fp) e.vpn = ~0ull; fpGen++; }
    // The active PMP entries, decoded from the CSRs in priority order
    // (Machine::pmpDecode). pmpLock: some entry binds machine mode too.
    struct PmpRegion { uint64_t lo, hi; uint8_t cfg; };
    PmpRegion pmpR[16] = {};
    uint8_t pmpN = 0;
    bool pmpLock = false;
    bool wfi = false;
    bool resv = false;
    uint64_t resvAddr = 0;
    // An access split across two pages faulted on its second page: the
    // trap's tval is that page's address, the part that faulted (privileged
    // spec, 3.1.16), not the access's own. Taken by the trap.
    bool splitFault = false;
    uint64_t splitFaultVa = 0;
    uint64_t resvVal = 0;  // -mt: the value LR read; SC stores only if it is still there

    // Run state.
    bool par = false;       // in the parallel phase of a round
    Stop stop = Stop::Budget;
    bool stepping = false;  // the debugger asked for one instruction
    // Used as a DiffTest reference model (src/vp/difftest_ref.cpp): the
    // design under test decides when an interrupt is taken, so exec() takes
    // none of its own.
    bool refMode = false;
    // misa's extension bits when the platform has fewer than mvplat
    // implements (0: all of them, Machine::MISA_EXT). Without F and D
    // mstatus.FS stays Off, so floating-point instructions are illegal;
    // without V the same holds for mstatus.VS.
    uint64_t misa = 0;
    // PMP entries implemented: 16, or 0 for a platform with no PMP (its
    // CSRs are then illegal, as on the DiffTest references for Rocket Chip
    // and NutShell, and user and supervisor accesses are not checked).
    unsigned pmpEntries = 16;
    // misa bits software may clear and set again (0: misa is read-only).
    // Rocket Chip lets M, A, F, D and C go; a cleared extension's
    // instructions are illegal, and without C jumps to an address that is
    // not 4-byte aligned raise instruction-address-misaligned.
    uint64_t misaWritable = 0;
    // medeleg bits that can be set (besides bit 0, which is writable only
    // while C is off, since the exception cannot happen with C).
    uint32_t medelegMask = 0xb3fe;
    // mtval of instruction-address-misaligned: the target (false: 0, as Rocket Chip has it).
    bool misalignFetchTval = true;
    // Misaligned loads and stores raise address-misaligned (causes 4 and 6)
    // instead of being done, as on cores that leave them to software.
    bool alignTrap = false;
    // Sdtrig: address triggers (mcontrol, type 2, and mcontrol6, type 6)
    // that raise a breakpoint exception on an instruction fetch, load or
    // store. 0: none (tselect reads 0, tinfo says "no trigger", tcontrol is
    // illegal), as on the DiffTest references for Rocket Chip and NutShell.
    static constexpr unsigned MAX_TRIGGERS = 4;
    unsigned triggers = MAX_TRIGGERS;
    // tdata1 kept in RV64's layout (type in bits 63:60; RV32 shows it in 31:28)
    uint64_t tdata1[MAX_TRIGGERS] = {15ull << 60, 15ull << 60, 15ull << 60, 15ull << 60};
    uint64_t tdata2[MAX_TRIGGERS] = {};
    unsigned tsel = 0;
    uint8_t tcontrol = 0;    // mte (bit 3), mpte (bit 7)
    bool trigArmed = false;  // some trigger can fire
    // mvendorid, marchid and mimpid (0: not implemented).
    uint64_t vendorId = 0, archId = 0, implId = 0;
    bool skipBp = false;    // resume over the breakpoint at pc
    int stopSig = 0;        // signal the debugger reports (5 = SIGTRAP)
    uint64_t watchAddr = 0; // the address a watchpoint hit
    int watchKind = 0;      // 0 none, 2 write, 3 read, 4 access (gdb Z types)
    Overlay ov;

    // Decoded instructions by physical address (direct mapped). Instruction fetch sees
    // stores to code only after FENCE.I, as the ISA allows; loading a
    // program, a debugger write and a restore empty it too.
    struct Decoded {
        uint64_t pc;  // the tag: (physical address, | 1 when fetched through the MMU) ^ mmuTag (~0: empty)
        uint32_t insn, raw;
        uint8_t len, op, rd, f3, rs1, rs2, f7;
        bool xlat;  // fetched through the MMU (the same pc means another page bare)
        uint8_t kind;  // the fast loop's class of the instruction (0: the general path)
        uint8_t trd;   // the fast loop's destination: rd, or 32 (a sink) for x0
        uint8_t step;  // bytes from this entry to the next instruction's (len / 2 entries)
        int32_t imm;   // its immediate, decoded (I, U, J, B or S type)
    };
    static constexpr unsigned DC_SIZE = 262144;
    // Two entries past the end that never hold a pc: the fast loop steps to
    // the next entry without wrapping and leaves when it lands there.
    // Zeroed by the system as pages are first touched: a zero tag never
    // matches, the epoch (below) being at least 1.
    struct Free { void operator()(void* p) const { std::free(p); } };
    std::unique_ptr<Decoded[], Free> dc{(Decoded*)std::calloc(DC_SIZE + 2, sizeof(Decoded))};
    Hart() {
        if (!dc) throw std::bad_alloc();
    }
    // Forget every decoded instruction (the code may have changed). An
    // entry's tag is the physical address it was read from (| 1 when fetched
    // through the MMU) with an epoch in bits 63..57, which no physical
    // address has, so a new epoch drops them all at once; every 127th
    // empties the array. SFENCE.VMA and satp leave the cache alone.
    void flushDecoded() {
        dcGen++;
        codeGen++;
        if (++mmuEpoch == 128) {
            memset((void*)dc.get(), 0, (DC_SIZE + 2) * sizeof(Decoded));
            mmuEpoch = 1;
        }
        mmuTag = (uint64_t)mmuEpoch << 57;
        codePages.clear();
        codeUntracked = false;
        codeChanged.clear();
    }
    // The physical pages decoded instructions came from since the last
    // flush, each with a copy of its bytes as they were then: FENCE.I drops
    // only what came from a page that has changed since (whoever changed
    // it: a store on any path, DMA, another hart's write buffer). A page
    // that cannot be copied, or too many of them, makes it a full flush.
    struct CodePage {
        const uint8_t* host;
        std::unique_ptr<uint8_t[]> snap;
        bool changed;
        uint64_t used;  // the 64-byte pieces code came from
        int wr;         // its WriteWatch region (-1: none, compare; -2: read-only memory)
        uint32_t seen;  // the region's write count for the page when last compared
    };
    static constexpr size_t CODE_PAGES = 2048;
    std::unordered_map<uint64_t, CodePage> codePages;
    // -mt: a block of the shared translator notes its page in every hart's
    // codePages, from whichever thread translated it
    std::mutex codeMu;
    bool codeUntracked = false;
    uint64_t fenceFull = 0, fencePart = 0, fencePages = 0;
    // The last FENCE.I left every code page watched and unchanged, and the
    // watched pages had seen fenceWrites writes then (Machine::fenceI).
    bool fenceQuiet = false;
    uint64_t fenceWrites = 0;
    // The fast loop's basic blocks: runs of decoded instructions ending at a
    // jump or branch, each a list of handlers with their operands. A block
    // holds for the decoded-cache generation it was built in.
    struct BlockOp {
        const void* h;          // the handler
        uint8_t rd, rs1, rs2;   // rd: 32 for x0
        uint8_t off;            // halfwords from the block's pc
        int32_t imm;
    };
    static constexpr unsigned BLOCK_OPS = 32, BLOCKS = 16384;
    // All zero (gen 0, which no generation is) when made: calloc'd, so a
    // hart pays only for the pages its blocks use.
    struct Block {
        uint64_t pc, end, target;  // pc: | 1 with paging; end: after the last op; target: a branch's or JAL's
        uint64_t poff;             // with paging: physical minus virtual address of its page
        uint32_t gen;
        uint32_t n;
        BlockOp ops[BLOCK_OPS + 1];  // the last is the fall-through exit
    };
    uint32_t dcGen = 1;    // any flush (the fast loop's blocks)
    uint32_t codeGen = 1;  // a flush of everything: a load, a debugger write (translations)
    std::vector<uint64_t> codeChanged;  // physical pages FENCE.I found changed, for the translator
    uint32_t mmuEpoch = 1;
    uint64_t mmuTag = 1ull << 57;   // mmuEpoch << 57: the decoded cache's tags carry it
    std::unique_ptr<Block[], Free> blocks;  // made on first use

    // The last plain memory device used, for the fast path.
    uint64_t cBase = 1, cEnd = 0;
    uint8_t* cPtr = nullptr;
    bool cRw = false;

    // -trace: the current instruction's line, then its effects.
    std::string traceBuf;
    char traceHead[64] = {};
    // -profile.
    uint64_t nClass[12] = {};
    std::unordered_map<uint64_t, uint64_t> pcHist;
};

// Instruction classes for -profile.
enum IClass { C_ALU, C_MUL, C_DIV, C_LOAD, C_STORE, C_BRANCH, C_JUMP, C_AMO, C_CSR, C_SYSTEM, C_FENCE, C_N };
inline const char* className(int c) {
    static const char* n[] = {"alu", "mul", "div", "load", "store", "branch", "jump", "atomic", "csr", "system", "fence"};
    return n[c];
}

// ----------------------------------------------------------------- C
// A compressed instruction becomes the 32-bit instruction it stands for, so
// one decoder runs both. Returns 0 for a reserved or illegal encoding.
namespace rvc {
inline uint32_t bits(uint32_t v, int hi, int lo) { return (v >> lo) & ((1u << (hi - lo + 1)) - 1); }
inline uint32_t I(uint32_t op, uint32_t rd, uint32_t f3, uint32_t rs1, int32_t imm) {
    return ((uint32_t)imm & 0xfff) << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op;
}
inline uint32_t S(uint32_t op, uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t imm) {
    uint32_t u = (uint32_t)imm;
    return bits(u, 11, 5) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | bits(u, 4, 0) << 7 | op;
}
inline uint32_t B(uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t imm) {
    uint32_t u = (uint32_t)imm;
    return bits(u, 12, 12) << 31 | bits(u, 10, 5) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 |
           bits(u, 4, 1) << 8 | bits(u, 11, 11) << 7 | 0x63;
}
inline uint32_t J(uint32_t rd, int32_t imm) {
    uint32_t u = (uint32_t)imm;
    return bits(u, 20, 20) << 31 | bits(u, 10, 1) << 21 | bits(u, 11, 11) << 20 | bits(u, 19, 12) << 12 |
           rd << 7 | 0x6f;
}
inline uint32_t R(uint32_t f7, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t rd) {
    return f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | 0x33;
}
inline int32_t sext(uint32_t v, int b) { return (int32_t)(v << (32 - b)) >> (32 - b); }

inline uint32_t expand(uint32_t c, bool rv64) {
    uint32_t op = c & 3, f3 = bits(c, 15, 13);
    uint32_t rdp = bits(c, 4, 2) + 8, rs1p = bits(c, 9, 7) + 8;
    uint32_t rd = bits(c, 11, 7), rs2 = bits(c, 6, 2);
    if (c == 0) return 0;
    if (op == 0) {
        switch (f3) {
            case 0: {  // C.ADDI4SPN
                uint32_t imm = bits(c, 12, 11) << 4 | bits(c, 10, 7) << 6 | bits(c, 6, 6) << 2 | bits(c, 5, 5) << 3;
                if (!imm) return 0;
                return I(0x13, rdp, 0, 2, (int32_t)imm);
            }
            case 2: {  // C.LW
                uint32_t imm = bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2 | bits(c, 5, 5) << 6;
                return I(0x03, rdp, 2, rs1p, (int32_t)imm);
            }
            case 6: {  // C.SW
                uint32_t imm = bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2 | bits(c, 5, 5) << 6;
                return S(0x23, 2, rs1p, rdp, (int32_t)imm);
            }
            case 3:
            case 7: {
                if (!rv64) {  // C.FLW, C.FSW (RV32)
                    uint32_t imm = bits(c, 12, 10) << 3 | bits(c, 6, 6) << 2 | bits(c, 5, 5) << 6;
                    return f3 == 3 ? I(0x07, rdp, 2, rs1p, (int32_t)imm) : S(0x27, 2, rs1p, rdp, (int32_t)imm);
                }
                // C.LD, C.SD (RV64)
                uint32_t imm = bits(c, 12, 10) << 3 | bits(c, 6, 5) << 6;
                return f3 == 3 ? I(0x03, rdp, 3, rs1p, (int32_t)imm) : S(0x23, 3, rs1p, rdp, (int32_t)imm);
            }
            case 1:
            case 5: {  // C.FLD, C.FSD
                uint32_t imm = bits(c, 12, 10) << 3 | bits(c, 6, 5) << 6;
                return f3 == 1 ? I(0x07, rdp, 3, rs1p, (int32_t)imm) : S(0x27, 3, rs1p, rdp, (int32_t)imm);
            }
            default: return 0;
        }
    }
    if (op == 1) {
        int32_t imm6 = sext(bits(c, 12, 12) << 5 | bits(c, 6, 2), 6);
        switch (f3) {
            case 0: return I(0x13, rd, 0, rd, imm6);  // C.ADDI / C.NOP
            case 1:
                if (rv64) {  // C.ADDIW
                    if (!rd) return 0;
                    return I(0x1b, rd, 0, rd, imm6);
                }
                [[fallthrough]];
            case 5: {  // C.JAL (RV32), C.J
                uint32_t u = bits(c, 12, 12) << 11 | bits(c, 11, 11) << 4 | bits(c, 10, 9) << 8 |
                             bits(c, 8, 8) << 10 | bits(c, 7, 7) << 6 | bits(c, 6, 6) << 7 |
                             bits(c, 5, 3) << 1 | bits(c, 2, 2) << 5;
                return J(f3 == 1 ? 1 : 0, sext(u, 12));
            }
            case 2: return I(0x13, rd, 0, 0, imm6);  // C.LI
            case 3:
                if (rd == 2) {  // C.ADDI16SP
                    uint32_t u = bits(c, 12, 12) << 9 | bits(c, 6, 6) << 4 | bits(c, 5, 5) << 6 |
                                 bits(c, 4, 3) << 7 | bits(c, 2, 2) << 5;
                    if (!u) return 0;
                    return I(0x13, 2, 0, 2, sext(u, 10));
                } else {  // C.LUI
                    if (!imm6) return 0;
                    return ((uint32_t)imm6 << 12 & 0xfffff000u) | rd << 7 | 0x37;
                }
            case 4: {
                uint32_t f2 = bits(c, 11, 10);
                if (f2 == 0 || f2 == 1) {  // C.SRLI, C.SRAI
                    if (bits(c, 12, 12) && !rv64) return 0;
                    uint32_t sh = bits(c, 12, 12) << 5 | bits(c, 6, 2);
                    return I(0x13, rs1p, 5, rs1p, (int32_t)(sh | (f2 == 1 ? 0x400 : 0)));
                }
                if (f2 == 2) return I(0x13, rs1p, 7, rs1p, imm6);  // C.ANDI
                if (bits(c, 12, 12)) {
                    if (!rv64) return 0;
                    switch (bits(c, 6, 5)) {
                        case 0: return R(0x20, rdp, rs1p, 0, rs1p) ^ 0x33 ^ 0x3b;  // C.SUBW
                        case 1: return R(0, rdp, rs1p, 0, rs1p) ^ 0x33 ^ 0x3b;     // C.ADDW
                        default: return 0;
                    }
                }
                switch (bits(c, 6, 5)) {
                    case 0: return R(0x20, rdp, rs1p, 0, rs1p);  // C.SUB
                    case 1: return R(0, rdp, rs1p, 4, rs1p);     // C.XOR
                    case 2: return R(0, rdp, rs1p, 6, rs1p);     // C.OR
                    default: return R(0, rdp, rs1p, 7, rs1p);    // C.AND
                }
            }
            case 6:
            case 7: {  // C.BEQZ, C.BNEZ
                uint32_t u = bits(c, 12, 12) << 8 | bits(c, 11, 10) << 3 | bits(c, 6, 5) << 6 |
                             bits(c, 4, 3) << 1 | bits(c, 2, 2) << 5;
                return B(f3 == 6 ? 0 : 1, rs1p, 0, sext(u, 9));
            }
        }
        return 0;
    }
    if (op == 2) {
        switch (f3) {
            case 0:  // C.SLLI
                if (bits(c, 12, 12) && !rv64) return 0;
                return I(0x13, rd, 1, rd, (int32_t)(bits(c, 12, 12) << 5 | bits(c, 6, 2)));
            case 2: {  // C.LWSP
                if (!rd) return 0;
                uint32_t u = bits(c, 12, 12) << 5 | bits(c, 6, 4) << 2 | bits(c, 3, 2) << 6;
                return I(0x03, rd, 2, 2, (int32_t)u);
            }
            case 4:
                if (!bits(c, 12, 12)) {
                    if (!rs2) { if (!rd) return 0; return I(0x67, 0, 0, rd, 0); }  // C.JR
                    return R(0, rs2, 0, 0, rd);                                   // C.MV
                }
                if (!rd && !rs2) return 0x00100073;                               // C.EBREAK
                if (!rs2) return I(0x67, 1, 0, rd, 0);                            // C.JALR
                return R(0, rs2, rd, 0, rd);                                      // C.ADD
            case 6: {  // C.SWSP
                uint32_t u = bits(c, 12, 9) << 2 | bits(c, 8, 7) << 6;
                return S(0x23, 2, 2, rs2, (int32_t)u);
            }
            case 1: {  // C.FLDSP
                uint32_t u = bits(c, 12, 12) << 5 | bits(c, 6, 5) << 3 | bits(c, 4, 2) << 6;
                return I(0x07, rd, 3, 2, (int32_t)u);
            }
            case 5: {  // C.FSDSP
                uint32_t u = bits(c, 12, 10) << 3 | bits(c, 9, 7) << 6;
                return S(0x27, 3, 2, rs2, (int32_t)u);
            }
            case 3: {  // C.LDSP (RV64), C.FLWSP (RV32)
                if (!rv64) {
                    uint32_t u = bits(c, 12, 12) << 5 | bits(c, 6, 4) << 2 | bits(c, 3, 2) << 6;
                    return I(0x07, rd, 2, 2, (int32_t)u);
                }
                if (!rd) return 0;
                uint32_t u = bits(c, 12, 12) << 5 | bits(c, 6, 5) << 3 | bits(c, 4, 2) << 6;
                return I(0x03, rd, 3, 2, (int32_t)u);
            }
            case 7: {  // C.SDSP (RV64), C.FSWSP (RV32)
                if (!rv64) {
                    uint32_t u = bits(c, 12, 9) << 2 | bits(c, 8, 7) << 6;
                    return S(0x27, 2, 2, rs2, (int32_t)u);
                }
                uint32_t u = bits(c, 12, 10) << 3 | bits(c, 9, 7) << 6;
                return S(0x23, 3, 2, rs2, (int32_t)u);
            }
            default: return 0;
        }
    }
    return 0;
}
}  // namespace rvc

}  // namespace vp
