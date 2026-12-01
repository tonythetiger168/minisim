// x86sys.inc - the system instructions, control registers, MSRs and CPUID
// (SDM vol. 2 and vol. 3). Part of class x86::Machine (x86machine.hpp).

void needCpl0(const Cpu& c) { if (c.pm() && c.cpl) faultE(X_GP, 0); }

// The modes follow CR0, CR4 and EFER.
void setCr0(Cpu& c, uint64_t v) {
    v |= CR0_ET;
    if ((v >> 32) && c.lma()) faultE(X_GP, 0);
    v &= 0xffffffffull;
    if ((v & CR0_PG) && !(v & CR0_PE)) faultE(X_GP, 0);
    if ((v & CR0_NW) && !(v & CR0_CD)) faultE(X_GP, 0);
    const bool pgOn = (v & CR0_PG) && !(c.cr0 & CR0_PG);
    if (pgOn && (c.efer & EFER_LME)) {
        if (!(c.cr4 & CR4_PAE)) faultE(X_GP, 0);
        c.efer |= EFER_LMA;
    }
    if (!(v & CR0_PG) && (c.cr0 & CR0_PG)) {
        if (c.long64()) faultE(X_GP, 0);
        c.efer &= ~EFER_LMA;
    }
    if ((c.cr0 ^ v) & (CR0_PG | CR0_WP | CR0_PE)) c.flushTlb();
    c.cr0 = v;
}
void setCr4(Cpu& c, uint64_t v) {
    uint64_t ok = CR4_VME | CR4_PVI | CR4_TSD | CR4_DE | CR4_PSE | CR4_PAE | CR4_MCE | CR4_PGE | CR4_PCE | CR4_OSFXSR |
                  CR4_OSXMMEXCPT | CR4_UMIP;
    if (feat.xsave) ok |= CR4_OSXSAVE;
    if (feat.fsgsbase) ok |= CR4_FSGSBASE;
    if (v & ~ok) faultE(X_GP, 0);
    if (c.lma() && !(v & CR4_PAE)) faultE(X_GP, 0);
    if ((c.cr4 ^ v) & (CR4_PGE | CR4_PAE | CR4_PSE | CR4_SMEP)) c.flushTlb();
    c.cr4 = v;
}
void setEfer(Cpu& c, uint64_t v) {
    uint64_t ok = EFER_SCE | EFER_LME | EFER_LMA;
    if (feat.nx) ok |= EFER_NXE;
    if (v & ~ok) faultE(X_GP, 0);
    if ((c.cr0 & CR0_PG) && ((v ^ c.efer) & EFER_LME)) faultE(X_GP, 0);
    v = (v & ~EFER_LMA) | (c.efer & EFER_LMA);
    if ((v ^ c.efer) & EFER_NXE) c.flushTlb();
    c.efer = v;
}

// Descriptor-table registers in memory: limit (2) and base (8 in 64-bit
// mode, else 4; with a 16-bit operand only 24 bits of it count).
void loadDtr(Cpu& c, Dec& d, uint64_t& base, uint16_t& lim) {
    const uint16_t l = (uint16_t)rdM(c, d, 2);
    uint64_t b = rdM(c, d, d.m64 ? 8 : 4, 2);
    if (!d.m64 && d.os == 2) b &= 0xffffff;
    base = b;
    lim = l;
}
void storeDtr(Cpu& c, Dec& d, uint64_t base, uint16_t lim) {
    wrM(c, d, 2, lim);
    wrM(c, d, d.m64 ? 8 : 4, d.m64 ? base : (uint32_t)base, 2);
}

// LLDT / LTR: a system descriptor (16 bytes in long mode).
void loadSystemSeg(Cpu& c, bool tr, uint16_t sel) {
    if (!(sel & ~3)) {
        if (tr) faultE(X_GP, 0);
        c.ldtr = Seg{};
        c.ldtr.sel = sel;
        c.ldtr.attr = 0;
        return;
    }
    if (sel & 4) faultE(X_GP, sel & ~3u);
    const uint64_t dsc = descriptor(c, sel);
    const uint16_t a = attrOf(dsc);
    const unsigned type = a & 0xf;
    if (a & 0x10) faultE(X_GP, sel & ~3u);
    if (tr ? (type != 9 && type != 1) : type != 2) faultE(X_GP, sel & ~3u);
    if (!(a & 0x80)) faultE(X_NP, sel & ~3u);
    Seg s = segFromDesc(sel, dsc);
    if (c.lma()) s.base |= (rdSys(c, c.gdtBase + (sel & ~7u) + 8, 8) & 0xffffffff) << 32;
    if (tr) {
        wrSys(c, c.gdtBase + (sel & ~7u) + 5, 1, (dsc >> 40 & 0xff) | 2);  // busy
        s.attr |= 2;
        c.tr = s;
    } else c.ldtr = s;
}

// The 0F instructions of this file. False: not one of them.
bool sys0f(Cpu& c, Dec& d, uint8_t b) {
    switch (b) {
        case 0x00: {  // group 6
            modrm(c, d);
            const unsigned op = d.reg & 7;
            if (!c.pm() || (c.fl & F_VM)) undefinedOp(c, d);
            switch (op) {
                case 0: if ((c.cr4 & CR4_UMIP) && c.cpl) faultE(X_GP, 0); wrRM(c, d, d.mem ? 2 : d.os, c.ldtr.sel); return true;
                case 1: if ((c.cr4 & CR4_UMIP) && c.cpl) faultE(X_GP, 0); wrRM(c, d, d.mem ? 2 : d.os, c.tr.sel); return true;
                case 2: needCpl0(c); loadSystemSeg(c, false, (uint16_t)rdRM(c, d, 2)); return true;
                case 3: needCpl0(c); loadSystemSeg(c, true, (uint16_t)rdRM(c, d, 2)); return true;
                case 4: case 5: {  // VERR / VERW
                    const uint16_t sel = (uint16_t)rdRM(c, d, 2);
                    bool ok = false;
                    if (sel & ~3) {
                        try {
                            const uint16_t a = attrOf(descriptor(c, sel));
                            const unsigned dpl = a >> 5 & 3;
                            const bool conf = (a & 0xc) == 0xc;
                            if ((a & 0x10) && (conf || (dpl >= c.cpl && dpl >= (sel & 3u))))
                                ok = op == 4 ? (!(a & 8) || (a & 2)) : (!(a & 8) && (a & 2));
                        } catch (const Fault&) { ok = false; }
                    }
                    c.fl = (c.fl & ~F_ZF) | (ok ? F_ZF : 0);
                    return true;
                }
                default: undefinedOp(c, d);
            }
        }
        case 0x01: grp7(c, d); return true;
        case 0x02: case 0x03: {  // LAR, LSL
            modrm(c, d);
            if (!c.pm() || (c.fl & F_VM)) undefinedOp(c, d);
            const uint16_t sel = (uint16_t)rdRM(c, d, 2);
            bool ok = false;
            uint64_t v = 0;
            if (sel & ~3) {
                try {
                    const uint64_t dsc = descriptor(c, sel);
                    const uint16_t a = attrOf(dsc);
                    const unsigned dpl = a >> 5 & 3, type = a & 0xf;
                    const bool conf = (a & 0x1c) == 0x1c;
                    bool typeOk = (a & 0x10) || (b == 0x02 ? (type == 2 || type == 9 || type == 0xb || (!c.lma() && (type == 1 || type == 3 || type == 4 || type == 5 || type == 0xc)) || (c.lma() && type == 0xc))
                                                           : (type == 2 || type == 9 || type == 0xb || (!c.lma() && (type == 1 || type == 3))));
                    if (typeOk && (conf || (dpl >= c.cpl && dpl >= (sel & 3u)))) {
                        ok = true;
                        v = b == 0x02 ? (dsc >> 32 & 0x00f0ff00) : segFromDesc(sel, dsc).limit;
                    }
                } catch (const Fault&) { ok = false; }
            }
            c.fl = (c.fl & ~F_ZF) | (ok ? F_ZF : 0);
            if (ok) sreg(c, d, d.reg, d.os, v);
            return true;
        }
        case 0x05: syscall(c, d); return true;
        case 0x06: needCpl0(c); c.cr0 &= ~CR0_TS; return true;
        case 0x07: sysret(c, d); return true;
        case 0x08: case 0x09: needCpl0(c); return true;  // INVD, WBINVD: no caches
        case 0x20: case 0x22: {  // MOV from / to CRn
            modrm(c, d);
            needCpl0(c);
            const unsigned cr = d.reg;
            const unsigned r = d.rm;
            if (b == 0x20) {
                uint64_t v;
                switch (cr) {
                    case 0: v = c.cr0; break;
                    case 2: v = c.cr2; break;
                    case 3: v = c.cr3; break;
                    case 4: v = c.cr4; break;
                    case 8: v = c.apic.tpr >> 4; break;
                    default: undefinedOp(c, d);
                }
                c.r[r] = d.m64 ? v : (uint32_t)v;
            } else {
                const uint64_t v = d.m64 ? c.r[r] : (uint32_t)c.r[r];
                switch (cr) {
                    case 0: setCr0(c, v); break;
                    case 2: c.cr2 = v; break;
                    case 3:
                        if (c.lma() && (v >> 52)) faultE(X_GP, 0);
                        c.cr3 = v;
                        c.flushTlb();
                        break;
                    case 4: setCr4(c, v); break;
                    case 8: if (v >> 4) faultE(X_GP, 0); c.apic.tpr = (uint32_t)(v << 4); c.pending = true; break;
                    default: undefinedOp(c, d);
                }
            }
            return true;
        }
        case 0x21: case 0x23: {  // MOV from / to DRn: kept, no breakpoints
            modrm(c, d);
            needCpl0(c);
            unsigned dr = d.reg & 7;
            if ((dr == 4 || dr == 5) && (c.cr4 & CR4_DE)) undefinedOp(c, d);
            if (dr == 4) dr = 6;
            if (dr == 5) dr = 7;
            if (b == 0x21) c.r[d.rm] = d.m64 ? c.dr[dr] : (uint32_t)c.dr[dr];
            else c.dr[dr] = d.m64 ? c.r[d.rm] : (uint32_t)c.r[d.rm];
            return true;
        }
        case 0x30: {  // WRMSR
            needCpl0(c);
            wrmsr(c, (uint32_t)c.r[1], (c.r[2] & 0xffffffff) << 32 | (c.r[0] & 0xffffffff));
            return true;
        }
        case 0x31:
            if ((c.cr4 & CR4_TSD) && c.cpl && c.pm()) faultE(X_GP, 0);
            {
                const uint64_t t = tsc(c);
                c.r[0] = (uint32_t)t;
                c.r[2] = t >> 32;
            }
            return true;
        case 0x32: {  // RDMSR
            needCpl0(c);
            const uint64_t v = rdmsr(c, (uint32_t)c.r[1]);
            c.r[0] = (uint32_t)v;
            c.r[2] = v >> 32;
            return true;
        }
        case 0x33: faultE(X_GP, 0);  // RDPMC: no counters
        case 0x34: {  // SYSENTER
            if (!c.pm()) faultE(X_GP, 0);
            const uint16_t cs = (uint16_t)c.sysenterCs;
            if (!(cs & ~3)) faultE(X_GP, 0);
            c.fl &= ~(F_VM | F_IF | F_RF);
            const bool l = c.lma();
            c.sg[CS].sel = cs & 0xfffc;
            c.sg[CS].base = 0;
            c.sg[CS].limit = 0xffffffff;
            c.sg[CS].attr = l ? 0xa09b : 0xc09b;
            c.sg[SS].sel = (uint16_t)((cs + 8) & 0xfffc);
            c.sg[SS].base = 0;
            c.sg[SS].limit = 0xffffffff;
            c.sg[SS].attr = 0xc093;
            setCpl(c, 0);
            c.r[4] = l ? c.sysenterEsp : (uint32_t)c.sysenterEsp;
            c.rip = l ? c.sysenterEip : (uint32_t)c.sysenterEip;
            d.ripSet = true;
            return true;
        }
        case 0x35: {  // SYSEXIT
            if (!c.pm() || c.cpl) faultE(X_GP, 0);
            const uint16_t cs = (uint16_t)c.sysenterCs;
            if (!(cs & ~3)) faultE(X_GP, 0);
            const bool to64 = d.os == 8;
            c.sg[CS].sel = (uint16_t)(((cs + (to64 ? 32 : 16)) & 0xfffc) | 3);
            c.sg[CS].base = 0;
            c.sg[CS].limit = 0xffffffff;
            c.sg[CS].attr = to64 ? 0xa0fb : 0xc0fb;
            c.sg[SS].sel = (uint16_t)(((cs + (to64 ? 40 : 24)) & 0xfffc) | 3);
            c.sg[SS].base = 0;
            c.sg[SS].limit = 0xffffffff;
            c.sg[SS].attr = 0xc0f3;
            setCpl(c, 3);
            c.r[4] = to64 ? c.r[1] : (uint32_t)c.r[1];
            c.rip = to64 ? c.r[2] : (uint32_t)c.r[2];
            d.ripSet = true;
            return true;
        }
        case 0xa2: cpuid(c); return true;
        case 0xaa: undefinedOp(c, d);  // RSM: no SMM
        case 0xae: grp15(c, d); return true;
        default: return false;
    }
}

void grp7(Cpu& c, Dec& d) {
    modrm(c, d);
    const unsigned op = d.reg & 7;
    if (d.mem) {
        switch (op) {
            case 0: if ((c.cr4 & CR4_UMIP) && c.cpl) faultE(X_GP, 0); storeDtr(c, d, c.gdtBase, c.gdtLim); return;
            case 1: if ((c.cr4 & CR4_UMIP) && c.cpl) faultE(X_GP, 0); storeDtr(c, d, c.idtBase, c.idtLim); return;
            case 2: needCpl0(c); loadDtr(c, d, c.gdtBase, c.gdtLim); return;
            case 3: needCpl0(c); loadDtr(c, d, c.idtBase, c.idtLim); return;
            case 4: if ((c.cr4 & CR4_UMIP) && c.cpl) faultE(X_GP, 0); wrM(c, d, 2, c.cr0 & 0xffff); return;
            case 6: {
                needCpl0(c);
                const uint64_t v = rdM(c, d, 2) & 0xf;
                setCr0(c, (c.cr0 & ~0xeull) | (v & 0xe) | ((c.cr0 | v) & 1));
                return;
            }
            case 7: needCpl0(c); c.flushPage(linEa(c, d)); return;  // INVLPG
            default: undefinedOp(c, d);
        }
    }
    const unsigned rm = d.rm & 7;
    switch (op) {
        case 2:
            if (rm == 0) {  // XGETBV
                if (!(c.cr4 & CR4_OSXSAVE)) undefinedOp(c, d);
                if ((uint32_t)c.r[1] != 0) faultE(X_GP, 0);
                c.r[0] = (uint32_t)c.xcr0;
                c.r[2] = c.xcr0 >> 32;
                return;
            }
            if (rm == 1) {  // XSETBV
                if (!(c.cr4 & CR4_OSXSAVE)) undefinedOp(c, d);
                needCpl0(c);
                const uint64_t v = (c.r[2] & 0xffffffff) << 32 | (c.r[0] & 0xffffffff);
                if ((uint32_t)c.r[1] != 0 || !(v & 1) || (v & ~xcr0Mask()) || ((v & 4) && !(v & 2))) faultE(X_GP, 0);
                c.xcr0 = v;
                return;
            }
            break;
        case 4: if ((c.cr4 & CR4_UMIP) && c.cpl) faultE(X_GP, 0); sreg(c, d, d.rm, d.os, c.cr0 & (d.os == 2 ? 0xffff : ~0ull)); return;
        case 6: {
            needCpl0(c);
            const uint64_t v = c.r[d.rm] & 0xf;
            setCr0(c, (c.cr0 & ~0xeull) | (v & 0xe) | ((c.cr0 | v) & 1));
            return;
        }
        case 7:
            if (rm == 0 && d.m64) {  // SWAPGS
                needCpl0(c);
                std::swap(c.sg[GS].base, c.kgsBase);
                return;
            }
            if (rm == 1 && feat.rdtscp) {  // RDTSCP
                if ((c.cr4 & CR4_TSD) && c.cpl) faultE(X_GP, 0);
                const uint64_t t = tsc(c);
                c.r[0] = (uint32_t)t;
                c.r[2] = t >> 32;
                c.r[1] = (uint32_t)c.tscAux;
                return;
            }
            break;
        default: break;
    }
    undefinedOp(c, d);
}

void syscall(Cpu& c, Dec& d) {
    if (!(c.efer & EFER_SCE) || !c.lma()) undefinedOp(c, d);
    const uint16_t cs = (uint16_t)(c.star >> 32);
    c.r[1] = d.ip;
    c.r[11] = c.fl & ~F_RF;
    c.sg[CS].sel = cs & 0xfffc;
    c.sg[CS].base = 0;
    c.sg[CS].limit = 0xffffffff;
    c.sg[CS].attr = 0xa09b;
    c.sg[SS].sel = (uint16_t)((cs + 8) & 0xfffc);
    c.sg[SS].base = 0;
    c.sg[SS].limit = 0xffffffff;
    c.sg[SS].attr = 0xc093;
    const bool from64 = d.m64;
    setCpl(c, 0);
    c.fl = (c.fl & ~c.fmask & ~F_RF) | 2;
    c.rip = from64 ? c.lstar : c.cstar;
    d.ripSet = true;
}
void sysret(Cpu& c, Dec& d) {
    if (!(c.efer & EFER_SCE) || !c.lma()) undefinedOp(c, d);
    if (c.cpl || !d.m64) faultE(X_GP, 0);
    const uint16_t base = (uint16_t)(c.star >> 48);
    const bool to64 = d.os == 8;
    const uint64_t target = to64 ? c.r[1] : (uint32_t)c.r[1];
    if (to64 && (uint64_t)((int64_t)(target << 16) >> 16) != target) faultE(X_GP, 0);
    c.sg[CS].sel = (uint16_t)((to64 ? base + 16 : base) | 3);
    c.sg[CS].base = 0;
    c.sg[CS].limit = 0xffffffff;
    c.sg[CS].attr = to64 ? 0xa0fb : 0xc0fb;
    c.sg[SS].sel = (uint16_t)((base + 8) | 3);
    c.sg[SS].base = 0;
    c.sg[SS].limit = 0xffffffff;
    c.sg[SS].attr = 0xc0f3;
    setCpl(c, 3);
    const bool wasIf = c.fl & F_IF;
    c.fl = (c.r[11] & 0x3c7fd7) | 2;
    if (!wasIf && (c.fl & F_IF)) c.pending = true;
    c.rip = target;
    d.ripSet = true;
}

// ------------------------------------------------------------- MSRs
uint64_t rdmsr(Cpu& c, uint32_t m) {
    switch (m) {
        case 0x10: return tsc(c);
        case 0x1b: return c.apicBase;
        case 0x17: return 0;  // IA32_PLATFORM_ID
        case 0x3a: return 1;  // IA32_FEATURE_CONTROL: locked, no VMX
        case 0x8b: return 0;  // microcode revision
        case 0xfe: return 0x508;  // MTRRcap: 8 variable ranges, fixed ranges, WC
        case 0x174: return c.sysenterCs;
        case 0x175: return c.sysenterEsp;
        case 0x176: return c.sysenterEip;
        case 0x179: return 0;  // MCG_CAP: machine checks (CPUID MCE, MCA) with no banks
        case 0x17a: return 0;
        case 0x1a0: return c.miscEnable;
        case 0x1d9: return 0;  // IA32_DEBUGCTL: no last-branch records, no branch trap
        case 0x277: return c.pat;
        case 0x6e0: return feat.tscDeadline ? c.apic.tscDeadline : (faultE(X_GP, 0), 0);
        case 0xc0000080: return c.efer;
        case 0xc0000081: return c.star;
        case 0xc0000082: return c.lstar;
        case 0xc0000083: return c.cstar;
        case 0xc0000084: return c.fmask;
        case 0xc0000100: return c.sg[FS].base;
        case 0xc0000101: return c.sg[GS].base;
        case 0xc0000102: return c.kgsBase;
        case 0xc0000103: if (!feat.rdtscp) faultE(X_GP, 0); return c.tscAux;
        // the AMD model-specific registers system software reads on that
        // vendor's path (AMD APM vol. 2 appendix A): no SVM (VM_CR.SVMDIS),
        // LFENCE serializing (DE_CFG bit 1), the rest at their reset values
        case 0xc0010000: case 0xc0010001: case 0xc0010002: case 0xc0010003:
        case 0xc0010004: case 0xc0010005: case 0xc0010006: case 0xc0010007: return c.amdPerf[m - 0xc0010000];
        case 0xc0010114: return 0x10;
        case 0xc0011029: return 0x2;
        case 0xc0010010: case 0xc0010015: case 0xc001001f: case 0xc0010117: case 0xc0010140: case 0xc0010141: return 0;
        default: break;
    }
    if (m >= 0x800 && m <= 0x8ff) {
        if (!c.apic.x2) faultE(X_GP, 0);
        const unsigned r = m - 0x800;
        if (r == 0x30) return apicRead(c, 0x30);
        if (r == 0x31 || r == 0x0e || r == 0x0b || r == 0x3f) faultE(X_GP, 0);
        DevLock l(*this);
        return apicRead(c, r);
    }
    if ((m >= 0x200 && m <= 0x20f) || m == 0x250 || m == 0x258 || m == 0x259 || (m >= 0x268 && m <= 0x26f) || m == 0x2ff) {
        auto it = c.msrs.find(m);
        if (it != c.msrs.end()) return it->second;
        return m == 0x2ff ? 0xc06 : 0;  // MTRRs on, write-back by default
    }
    if (msrLog) fprintf(stderr, "mvplat: rdmsr 0x%x at 0x%llx: #GP\n", m, (unsigned long long)c.rip);
    faultE(X_GP, 0);
}
void wrmsr(Cpu& c, uint32_t m, uint64_t v) {
    auto canon = [&](uint64_t a) { if ((uint64_t)((int64_t)(a << 16) >> 16) != a) faultE(X_GP, 0); };
    switch (m) {
        case 0x10: c.tscOffset = (int64_t)(v - c.cycle); return;
        case 0x1b: {
            const bool x2 = v >> 10 & 1, en = v >> 11 & 1;
            if (x2 && !feat.x2apic) faultE(X_GP, 0);
            if (x2 && !en) faultE(X_GP, 0);
            if (c.apic.x2 && !x2 && en) faultE(X_GP, 0);  // x2APIC to xAPIC directly is not allowed
            c.apicBase = (v & 0xfffffff000ull) | (c.apicBase & 0x100) | (v & 0xc00);
            c.apic.x2 = x2 && en;
            if (!en) c.apic.svr &= ~0x100u;
            c.flushTlb();
            return;
        }
        case 0x3a: faultE(X_GP, 0);
        case 0x8b: case 0x79: return;  // microcode update: ignored
        case 0x174: c.sysenterCs = v & 0xffff; return;
        case 0x175: canon(v); c.sysenterEsp = v; return;
        case 0x176: canon(v); c.sysenterEip = v; return;
        case 0x17a: return;
        case 0x1a0: c.miscEnable = v; return;
        case 0x1d9: if (v & ~0xffffull) faultE(X_GP, 0); return;  // IA32_DEBUGCTL: accepted, nothing recorded
        case 0x277: c.pat = v; return;
        case 0x6e0:
            if (!feat.tscDeadline) faultE(X_GP, 0);
            c.apic.tscDeadline = v;
            if ((c.apic.lvt[Lapic::L_TIMER] >> 17 & 3) == 2) apicTimerArm(c);
            return;
        case 0xc0000080: setEfer(c, v); return;
        case 0xc0000081: c.star = v; return;
        case 0xc0000082: canon(v); c.lstar = v; return;
        case 0xc0000083: canon(v); c.cstar = v; return;
        case 0xc0000084: c.fmask = v & 0xffffffff; return;
        case 0xc0000100: canon(v); c.sg[FS].base = v; return;
        case 0xc0000101: canon(v); c.sg[GS].base = v; return;
        case 0xc0000102: canon(v); c.kgsBase = v; return;
        case 0xc0000103: if (!feat.rdtscp) faultE(X_GP, 0); c.tscAux = v & 0xffffffff; return;
        case 0xc0010000: case 0xc0010001: case 0xc0010002: case 0xc0010003:
        case 0xc0010004: case 0xc0010005: case 0xc0010006: case 0xc0010007: c.amdPerf[m - 0xc0010000] = m < 0xc0010004 ? v : v & 0xffffffffffffull; return;
        case 0xc0010010: case 0xc0010015: case 0xc001001f: case 0xc0010114: case 0xc0010117: case 0xc0011029:
        case 0xc0010140: case 0xc0010141: return;  // taken, nothing to change here
        default: break;
    }
    if (m >= 0x800 && m <= 0x8ff) {
        if (!c.apic.x2) faultE(X_GP, 0);
        const unsigned r = m - 0x800;
        if (r == 0x2 || r == 0x3 || r == 0xa || r == 0xd || r == 0x31 || (r >= 0x10 && r < 0x28) || r == 0x39) faultE(X_GP, 0);
        DevLock l(*this);
        apicWrite(c, r, v);
        return;
    }
    if ((m >= 0x200 && m <= 0x20f) || m == 0x250 || m == 0x258 || m == 0x259 || (m >= 0x268 && m <= 0x26f) || m == 0x2ff) {
        c.msrs[m] = v;
        return;
    }
    if (msrLog) fprintf(stderr, "mvplat: wrmsr 0x%x = 0x%llx at 0x%llx: #GP\n", m, (unsigned long long)v, (unsigned long long)c.rip);
    faultE(X_GP, 0);
}

// ------------------------------------------------------------ CPUID
uint64_t xcr0Mask() const { return 3 | (feat.avx ? 4 : 0); }
unsigned xsaveSize(uint64_t xcr0) const { return (xcr0 & 4) ? 832 : 576; }
void cpuid(Cpu& c) {
    const uint32_t leaf = (uint32_t)c.r[0], sub = (uint32_t)c.r[1];
    uint32_t a = 0, b = 0, cx = 0, dx = 0;
    const unsigned n = (unsigned)cpus.size();
    auto str = [](const char* s, uint32_t& r0, uint32_t& r1, uint32_t& r2, uint32_t& r3) {
        char buf[16] = {};
        strncpy(buf, s, 16);
        memcpy(&r0, buf, 4); memcpy(&r1, buf + 4, 4); memcpy(&r2, buf + 8, 4); memcpy(&r3, buf + 12, 4);
    };
    switch (leaf) {
        case 0: {
            a = 0xd;
            char v[13] = {};
            strncpy(v, feat.vendor.c_str(), 12);
            memcpy(&b, v, 4);
            memcpy(&dx, v + 4, 4);
            memcpy(&cx, v + 8, 4);
            break;
        }
        case 1:
            a = feat.signature;  // family 6 unless the platform file says otherwise
            b = 8u << 8 | std::min(n, 255u) << 16 | (c.apic.id & 0xff) << 24;
            cx = 1u << 31;  // a virtual machine
            if (feat.sse3) cx |= 1;
            if (feat.ssse3) cx |= 1u << 9;
            if (feat.fma && feat.avx) cx |= 1u << 12;
            if (feat.cx16) cx |= 1u << 13;
            if (feat.sse41) cx |= 1u << 19;
            if (feat.sse42) cx |= 1u << 20;
            if (feat.x2apic) cx |= 1u << 21;
            if (feat.movbe) cx |= 1u << 22;
            if (feat.popcnt) cx |= 1u << 23;
            if (feat.tscDeadline) cx |= 1u << 24;
            if (feat.xsave) cx |= 1u << 26 | ((c.cr4 & CR4_OSXSAVE) ? 1u << 27 : 0);
            if (feat.avx) cx |= 1u << 28;
            if (feat.f16c && feat.avx) cx |= 1u << 29;
            if (feat.rdrand) cx |= 1u << 30;
            dx = 1u << 0 | 1u << 2 | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7 | 1u << 8 | 1u << 9 | 1u << 11 | 1u << 12 |
                 1u << 13 | 1u << 14 | 1u << 15 | 1u << 16 | 1u << 17 | 1u << 19 | 1u << 23 | 1u << 24 | 1u << 25 | 1u << 26;
            if (n > 1) dx |= 1u << 28;
            if (!(c.apicBase & 0x800)) dx &= ~(1u << 9);
            break;
        case 6: a = 1u << 2; break;  // ARAT: the local APIC timer runs in every state
        case 7:
            if (sub == 0) {
                if (feat.fsgsbase) b |= 1;
                if (feat.bmi1) b |= 1u << 3;
                if (feat.avx2 && feat.avx) b |= 1u << 5;
                if (feat.bmi2) b |= 1u << 8;
                b |= 1u << 9;  // ERMS: REP MOVSB / STOSB are fast here
            }
            break;
        case 0xb: {
            unsigned shift = 0;
            while ((1u << shift) < n) shift++;
            if (sub == 0) { a = 0; b = 1; cx = 1u << 8; }
            else if (sub == 1) { a = shift; b = n; cx = 2u << 8 | 1; }
            else { cx = sub & 0xff; }
            dx = c.apic.id;
            break;
        }
        case 4: {  // the caches (a model of none in particular): 32 KiB L1 data and
                   // code, 8-way; 1 MiB L2, 16-way; 64-byte lines; one per core
            struct K { unsigned type, level, ways, sets; };
            static const K k[] = {{1, 1, 8, 64}, {2, 1, 8, 64}, {3, 2, 16, 1024}};
            if (sub < 3) {
                a = k[sub].type | k[sub].level << 5 | 1u << 8 | (std::min(n, 64u) - 1) << 26;
                b = (k[sub].ways - 1) << 22 | 63;
                cx = k[sub].sets - 1;
            }
            break;
        }
        case 0xd:
            if (!feat.xsave) break;
            if (sub == 0) { a = (uint32_t)xcr0Mask(); b = xsaveSize(c.xcr0); cx = xsaveSize(xcr0Mask()); }
            else if (sub == 2 && feat.avx) { a = 256; b = 576; }
            break;
        case 0x40000000: a = 0x40000010; { char v[13] = "MvplatMvplat"; memcpy(&b, v, 4); memcpy(&cx, v + 4, 4); memcpy(&dx, v + 8, 4); } break;
        // the generic timing leaf of virtual machines (as VMware's): the TSC
        // and the local APIC timer's frequencies in kHz, both the core clock
        case 0x40000010: a = b = (uint32_t)(1000000000ull / cyclePs_); break;
        case 0x80000000: a = 0x80000008; break;
        case 0x80000001:
            cx = 1;  // LAHF / SAHF in 64-bit mode
            if (feat.lzcnt) cx |= 1u << 5;
            cx |= 1u << 8;  // PREFETCHW
            dx = 1u << 11 | 1u << 29;
            if (feat.nx) dx |= 1u << 20;
            if (feat.pdpe1gb) dx |= 1u << 26;
            if (feat.rdtscp) dx |= 1u << 27;
            break;
        case 0x80000002: str("mvplat virtual x", a, b, cx, dx); break;
        case 0x80000003: str("86-64 processor", a, b, cx, dx); break;
        case 0x80000004: break;
        case 0x80000006: cx = 1024u << 16 | 8u << 12 | 64; break;  // L2: 1 MiB, 16-way, 64-byte lines
        case 0x80000007: dx = 1u << 8; break;  // invariant TSC
        case 0x80000008: a = 40 | 48u << 8; break;
        default: break;
    }
    c.r[0] = a;
    c.r[1] = cx;
    c.r[2] = dx;
    c.r[3] = b;
}

// --------------------------------------------------------- group 15
void fpuAvail(Cpu& c, const Dec& d) {
    if (c.cr0 & CR0_EM) undefinedOp(c, d);
    if (c.cr0 & CR0_TS) fault(X_NM);
}
void grp15(Cpu& c, Dec& d) {
    modrm(c, d);
    const unsigned op = d.reg & 7;
    if (!d.mem) {
        if (d.rep == 0xf3 && op <= 3 && d.m64) {  // RDFSBASE ... WRGSBASE
            if (!(c.cr4 & CR4_FSGSBASE)) undefinedOp(c, d);
            const unsigned s = (op & 1) ? GS : FS;
            const unsigned n = d.os == 8 ? 8 : 4;
            if (op < 2) sreg(c, d, d.rm, n, c.sg[s].base);
            else {
                const uint64_t v = n == 8 ? c.r[d.rm] : (uint32_t)c.r[d.rm];
                if ((uint64_t)((int64_t)(v << 16) >> 16) != v) faultE(X_GP, 0);
                c.sg[s].base = v;
            }
            return;
        }
        if (op == 5 || op == 6 || op == 7) { std::atomic_thread_fence(std::memory_order_seq_cst); return; }  // LFENCE MFENCE SFENCE
        undefinedOp(c, d);
    }
    switch (op) {
        case 0: fpuAvail(c, d); fxsave(c, d, linEa(c, d)); return;
        case 1: fpuAvail(c, d); fxrstor(c, d, linEa(c, d)); return;
        case 2: {
            fpuAvail(c, d);
            const uint32_t v = (uint32_t)rdM(c, d, 4);
            if (v & ~0xffffu) faultE(X_GP, 0);
            c.mxcsr = v;
            return;
        }
        case 3: fpuAvail(c, d); wrM(c, d, 4, c.mxcsr); return;
        case 4: case 5: case 6: {
            if (!feat.xsave || !(c.cr4 & CR4_OSXSAVE)) undefinedOp(c, d);
            if (d.rep) undefinedOp(c, d);
            if (c.cr0 & CR0_TS) fault(X_NM);
            const uint64_t lin = linEa(c, d);
            if (lin & 63) faultE(X_GP, 0);
            const uint64_t rfbm = c.xcr0 & ((c.r[2] & 0xffffffff) << 32 | (c.r[0] & 0xffffffff));
            if (op == 5) xrstor(c, d, lin, rfbm);
            else xsave(c, d, lin, rfbm);
            return;
        }
        case 7: return;  // CLFLUSH / CLFLUSHOPT: no caches
    }
}

// The legacy area: FPU, MXCSR, ST0..7, XMM0..15 (8 in 32-bit mode).
void fxsave(Cpu& c, Dec& d, uint64_t lin) {
    if (lin & 15) faultE(X_GP, 0);
    uint8_t a[512] = {};
    legacyArea(c, d, a);
    wrBytes(c, lin, a, 512, user(c));
}
void legacyArea(Cpu& c, const Dec& d, uint8_t* a) {
    uint16_t sw = c.fsw;
    memcpy(a, &c.fcw, 2);
    memcpy(a + 2, &sw, 2);
    a[4] = c.ftw;
    memcpy(a + 6, &c.fop, 2);
    if (d.os == 8) { memcpy(a + 8, &c.fip, 8); memcpy(a + 16, &c.fdp, 8); }
    else { uint32_t ip = (uint32_t)c.fip, dp = (uint32_t)c.fdp; memcpy(a + 8, &ip, 4); memcpy(a + 16, &dp, 4); }
    memcpy(a + 24, &c.mxcsr, 4);
    const uint32_t mm = 0xffff;
    memcpy(a + 28, &mm, 4);
    for (unsigned i = 0; i < 8; i++) {
        const F80& f = c.st[(ftop(c) + i) & 7];
        memcpy(a + 32 + 16 * i, &f.m, 8);
        memcpy(a + 40 + 16 * i, &f.se, 2);
    }
    const unsigned nx = d.m64 ? 16 : 8;
    for (unsigned i = 0; i < nx; i++) memcpy(a + 160 + 16 * i, c.xmm[i], 16);
}
void fxrstor(Cpu& c, Dec& d, uint64_t lin) {
    if (lin & 15) faultE(X_GP, 0);
    uint8_t a[512];
    rdBytes(c, lin, a, 512, user(c));
    uint32_t mx;
    memcpy(&mx, a + 24, 4);
    if (mx & ~0xffffu) faultE(X_GP, 0);
    loadLegacy(c, d, a, true, true);
}
void loadLegacy(Cpu& c, const Dec& d, const uint8_t* a, bool x87, bool sse) {
    if (x87) {
        memcpy(&c.fcw, a, 2);
        uint16_t sw;
        memcpy(&sw, a + 2, 2);
        c.fsw = sw;
        c.ftw = a[4];
        memcpy(&c.fop, a + 6, 2);
        if (d.os == 8) { memcpy(&c.fip, a + 8, 8); memcpy(&c.fdp, a + 16, 8); }
        else { uint32_t ip, dp; memcpy(&ip, a + 8, 4); memcpy(&dp, a + 16, 4); c.fip = ip; c.fdp = dp; }
        for (unsigned i = 0; i < 8; i++) {
            F80& f = c.st[(ftop(c) + i) & 7];
            memcpy(&f.m, a + 32 + 16 * i, 8);
            memcpy(&f.se, a + 40 + 16 * i, 2);
        }
    }
    if (sse) {
        memcpy(&c.mxcsr, a + 24, 4);
        const unsigned nx = d.m64 ? 16 : 8;
        for (unsigned i = 0; i < nx; i++) memcpy(c.xmm[i], a + 160 + 16 * i, 16);
    }
}
void xsave(Cpu& c, Dec& d, uint64_t lin, uint64_t rfbm) {
    uint8_t a[832];
    rdBytes(c, lin, a, xsaveSize(c.xcr0), user(c));  // keeps what is not written
    uint8_t leg[512] = {};
    legacyArea(c, d, leg);
    if (rfbm & 1) { memcpy(a, leg, 24); memcpy(a + 32, leg + 32, 128); }
    if (rfbm & 3) memcpy(a + 24, leg + 24, 8);
    if (rfbm & 2) memcpy(a + 160, leg + 160, 256);
    uint64_t bv;
    memcpy(&bv, a + 512, 8);
    bv = (bv & ~rfbm) | (rfbm & 7);
    memcpy(a + 512, &bv, 8);
    if ((rfbm & 4) && feat.avx) for (unsigned i = 0; i < 16; i++) memcpy(a + 576 + 16 * i, c.xmm[i] + 16, 16);
    wrBytes(c, lin, a, xsaveSize(c.xcr0), user(c));
}
void xrstor(Cpu& c, Dec& d, uint64_t lin, uint64_t rfbm) {
    uint8_t a[832];
    rdBytes(c, lin, a, xsaveSize(c.xcr0), user(c));
    uint64_t bv, cbv;
    memcpy(&bv, a + 512, 8);
    memcpy(&cbv, a + 520, 8);
    if ((bv & ~xcr0Mask()) || cbv) faultE(X_GP, 0);
    uint32_t mx;
    memcpy(&mx, a + 24, 4);
    if ((rfbm & 3) && (mx & ~0xffffu)) faultE(X_GP, 0);
    if (rfbm & 1) {
        if (bv & 1) loadLegacy(c, d, a, true, false);
        else fpuInit(c);
    }
    if (rfbm & 3) memcpy(&c.mxcsr, a + 24, 4);
    if (rfbm & 2) {
        const unsigned nx = d.m64 ? 16 : 8;
        for (unsigned i = 0; i < nx; i++) {
            if (bv & 2) memcpy(c.xmm[i], a + 160 + 16 * i, 16);
            else memset(c.xmm[i], 0, 16);
        }
    }
    if ((rfbm & 4) && feat.avx)
        for (unsigned i = 0; i < 16; i++) {
            if (bv & 4) memcpy(c.xmm[i] + 16, a + 576 + 16 * i, 16);
            else memset(c.xmm[i] + 16, 0, 16);
        }
}
