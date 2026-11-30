// mvplat_x86.inc - mvplat's x86-64 PC: the built-in board, a platform file
// with "arch": "x86_64", the ACPI tables, loading a bare-metal ELF or booting
// a Linux bzImage through its 64-bit boot protocol
// (Documentation/arch/x86/boot.rst), and the run. Part of mvplat.cpp
// (inside its anonymous namespace).

const char* kBuiltinX86 = R"({
  "arch": "x86_64",
  "name": "pc-x86_64",
  "harts": 1,
  "ram": "1G",
  "devices": []
})";

// An x86-64 program: an ELF for machine 62, or a Linux bzImage ("HdrS" at 0x202).
bool x86File(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    uint8_t h[0x210] = {};
    in.read((char*)h, sizeof h);
    const auto got = in.gcount();
    if (got < 20) return false;
    if (!memcmp(h, "\x7f" "ELF", 4)) return (h[18] | h[19] << 8) == 62;
    return got >= 0x206 && !memcmp(h + 0x202, "HdrS", 4);
}

struct X86Board {
    x86::Machine m;
    x86::IoApic* ioapic = nullptr;
    uint64_t ramLow = 0, ramHigh = 0;  // below 4 GiB (from 0), above (from 4 GiB)
    struct Mmio { uint64_t base; unsigned irq; };
    std::vector<Mmio> virtio;  // for the kernel's command line
    std::vector<unsigned> levelIrqs;
};

void buildX86(X86Board& b, const json::Value& pl, const fs::path& dir, const Options& o) {
    using namespace x86;
    x86::Machine& m = b.m;
    unsigned n = pl.get("harts") ? (unsigned)pl.get("harts")->u64() : 1;
    if (o.harts > 0) n = (unsigned)o.harts;
    if (n < 1 || n > 255) throw std::runtime_error("harts must be 1 to 255 on an x86-64 platform");
    double mhz = pl.get("mhz") ? pl.get("mhz")->num() : 1000.0;
    if (o.mhz > 0) mhz = o.mhz;
    if (mhz <= 0 || mhz > 1e6) throw std::runtime_error("mhz must be above 0");
    m.cyclePs_ = std::max<uint64_t>(1, (uint64_t)(1e6 / mhz + 0.5));
    m.threads = o.threads;
    m.quantum = pl.get("quantum") ? pl.get("quantum")->u64() : 20000;
    if (o.quantum > 0) m.quantum = (uint64_t)o.quantum;
    if (const json::Value* v = pl.get("cpuid_vendor")) {
        if (v->str().size() != 12) throw std::runtime_error("\"cpuid_vendor\" is 12 characters");
        m.feat.vendor = v->str();
    }
    m.addCpus(n);
    // RAM: from 0 up to 3 GiB, the rest above 4 GiB
    const uint64_t ram = pl.get("ram") ? pl.get("ram")->u64() : 1ull << 30;
    if (ram < (16ull << 20)) throw std::runtime_error("an x86-64 platform needs at least 16 MiB of \"ram\"");
    b.ramLow = std::min<uint64_t>(ram, 3ull << 30);
    b.ramHigh = ram - b.ramLow;
    {
        auto r = std::make_unique<Ram>(b.ramLow, true);
        r->name = "dram";
        r->base = 0;
        r->p = &m;
        m.bus.add(std::move(r));
        if (b.ramHigh) {
            auto h = std::make_unique<Ram>(b.ramHigh, true);
            h->name = "dram-high";
            h->base = 4ull << 30;
            h->p = &m;
            m.bus.add(std::move(h));
        }
    }
    // the PC: I/O APIC, HPET, the legacy ports
    auto io = std::make_unique<IoApic>();
    io->name = "ioapic";
    io->base = 0xfec00000;
    io->m = &m;
    io->p = &m;
    io->reset();
    b.ioapic = io.get();
    m.ioapic = io.get();
    m.irqHook = [ia = io.get()](unsigned src, bool lvl) { ia->set(src, lvl); };
    m.eoiHook = [ia = io.get()](unsigned vec) { ia->eoi(vec); };
    m.bus.add(std::move(io));
    auto hp = std::make_unique<Hpet>();
    hp->name = "hpet";
    hp->base = 0xfed00000;
    hp->p = &m;
    hp->irq = [&m](unsigned pin, bool lvl) { m.setIrq(pin, lvl); };
    m.bus.add(std::move(hp));
    auto pit = std::make_unique<Pit>();
    pit->name = "pit";
    pit->base = 0x40;
    pit->p = &m;
    pit->irq0 = [&m](bool lvl) { m.setIrq(2, lvl); };  // IRQ0 is pin 2 (the MADT says so)
    auto p61 = std::make_unique<Port61>();
    p61->name = "port61";
    p61->base = 0x61;
    p61->pit = pit.get();
    p61->p = &m;
    m.io.add(std::move(pit));
    m.io.add(std::move(p61));
    for (unsigned a : {0x20u, 0xa0u}) {
        auto pic = std::make_unique<Pic>();
        pic->name = a == 0x20 ? "pic-master" : "pic-slave";
        pic->base = a;
        pic->p = &m;
        m.io.add(std::move(pic));
    }
    auto cm = std::make_unique<Cmos>();
    cm->name = "cmos";
    cm->base = 0x70;
    cm->p = &m;
    m.io.add(std::move(cm));
    for (auto [port, len] : {std::pair<unsigned, unsigned>{0x60, 1}, {0x64, 1}, {0x80, 1}, {0xcf9, 1}, {0xe9, 1}, {0xf4, 1}}) {
        auto pm = std::make_unique<PortMisc>(port, len);
        pm->name = "port" + std::to_string(port);
        pm->m = &m;
        pm->p = &m;
        m.io.add(std::move(pm));
    }
    auto sl = std::make_unique<AcpiPm>();
    sl->name = "acpi-pm";
    sl->base = 0x600;
    sl->m = &m;
    sl->p = &m;
    m.io.add(std::move(sl));
    // COM1
    auto u = std::make_unique<Uart16550>();
    u->name = "com1";
    u->base = 0x3f8;
    u->size = 8;
    u->irq = 4;
    u->p = &m;
    if (o.haveInput && !o.vcon) for (char ch : o.input) u->held.push_back((uint8_t)ch);
    if (!o.vcon) {
        for (auto& [t, text] : o.inputAt) u->timed.push_back({(uint64_t)(t * 1e12), text});
        std::stable_sort(u->timed.begin(), u->timed.end(), [](auto& a, auto& c) { return a.first < c.first; });
        if (o.stdinInput) {
            u->hostFd = 0;
            ::fcntl(0, F_SETFL, ::fcntl(0, F_GETFL) | O_NONBLOCK);
        }
    }
    m.io.add(std::move(u));

    // virtio-mmio devices: from the platform file, then -disk, -net, -vcon;
    // at 0xfeb00000 up, on the free ISA interrupts (level, by the MADT)
    static const unsigned freeIrqs[] = {5, 6, 7, 10, 11, 12, 13, 14, 15, 3};  // 9 is the SCI
    unsigned slot = 0, irqAt = 0;
    auto place = [&](VirtioMmio& v, const char* what) {
        if (irqAt >= sizeof freeIrqs / sizeof freeIrqs[0]) throw std::runtime_error(std::string(what) + ": no interrupt left (at most 10 virtio devices)");
        uint64_t a;
        do a = 0xfeb00000ull + 0x1000ull * slot++; while (m.bus.find(a));
        v.base = a;
        v.irq = freeIrqs[irqAt++];
        v.p = &m;
        b.virtio.push_back({v.base, v.irq});
        b.levelIrqs.push_back(v.irq);
    };
    if (const json::Value* devs = pl.get("devices")) {
        for (auto& d : devs->a) {
            if (!d.get("type")) throw std::runtime_error(d.where() + "a device has no \"type\"");
            const std::string type = d.get("type")->str();
            const std::string name = d.get("name") ? d.get("name")->str() : type;
            if (type.rfind("virtio-", 0) != 0)
                throw std::runtime_error(d.where() + "'" + name + "': type '" + type + "' is not one an x86-64 platform takes (virtio-*; the PC devices are built in)");
            auto v = makeVirtioDev(d, type, name, 0, o, dir);
            if (!v) throw std::runtime_error(d.where() + "unknown device type '" + type + "'");
            place(*v, "the platform's virtio devices");
            m.bus.add(std::move(v));
        }
    }
    for (const std::string& img : o.disks) {
        auto v = std::make_unique<VirtioBlk>();
        v->name = "virtio" + std::to_string(slot);
        place(*v, "-disk");
        v->open(img, o.diskWrite, false);
        m.bus.add(std::move(v));
    }
    unsigned nic = 0;
    for (const std::string& spec : o.nets) {
        auto v = std::make_unique<VirtioNet>();
        v->name = "net" + std::to_string(nic);
        place(*v, "-net");
        v->mac[5] = (uint8_t)(0x56 + nic);
        if (spec.rfind("dgram:", 0) == 0) {
            std::string rest = spec.substr(6);
            size_t cm2 = rest.find(',');
            if (cm2 == std::string::npos) throw std::runtime_error("-net dgram:LOCAL,REMOTE: no comma in '" + spec + "'");
            v->useDgram(rest.substr(0, cm2), rest.substr(cm2 + 1));
        } else if (spec != "user") {
            throw std::runtime_error("-net: unknown back end '" + spec + "' (user, dgram:LOCAL,REMOTE)");
        }
        if (nic == 0 && !o.netPcap.empty()) v->capture(o.netPcap);
        m.bus.add(std::move(v));
        nic++;
    }
    if (o.vcon) {
        auto v = std::make_unique<VirtioConsole>();
        v->name = "vcon";
        place(*v, "-vcon");
        if (o.haveInput) for (char ch : o.input) v->held.push_back((uint8_t)ch);
        m.bus.add(std::move(v));
    }
}

void pokeX86(x86::Machine& m, uint64_t a, const void* src, size_t n) {
    const uint8_t* p = (const uint8_t*)src;
    for (size_t k = 0; k < n;) {
        Device* d = m.bus.find(a + k);
        if (!d || !d->memory()) {
            char b[64];
            snprintf(b, sizeof b, "nothing to load into at 0x%llx", (unsigned long long)(a + k));
            throw std::runtime_error(b);
        }
        const size_t room = std::min<size_t>(n - k, d->base + d->size - (a + k));
        memcpy(d->memory() + (a + k - d->base), p + k, room);
        k += room;
    }
}

// ACPI 6 tables (RSDP, XSDT, FADT for a hardware-reduced platform, a DSDT
// with only \_S5, MADT, HPET) at `at`, below 1 MiB. Returns the RSDP's address.
uint64_t acpiTables(X86Board& b, uint64_t at) {
    x86::Machine& m = b.m;
    std::vector<uint8_t> mem(0x4000, 0);
    auto put = [&](size_t off, uint64_t v, unsigned n) { memcpy(&mem[off], &v, n); };
    auto sum = [&](size_t off, size_t len, size_t at8) {
        uint8_t s = 0;
        for (size_t i = 0; i < len; i++) s = (uint8_t)(s + mem[off + i]);
        mem[off + at8] = (uint8_t)(mem[off + at8] - s);
    };
    auto header = [&](size_t off, const char* sig, uint32_t len, uint8_t rev) {
        memcpy(&mem[off], sig, 4);
        put(off + 4, len, 4);
        mem[off + 8] = rev;
        memcpy(&mem[off + 10], "MVPLAT", 6);
        memcpy(&mem[off + 16], "MVPLATPC", 8);
        put(off + 24, 1, 4);
        memcpy(&mem[off + 28], "MVPL", 4);
        put(off + 32, 1, 4);
    };
    const size_t RSDP = 0, XSDT = 0x40, FADT = 0x100, DSDT = 0x300, MADT = 0x400, HPET = 0x1000;
    // DSDT: Name (_S5, Package () { 5, 5, 0, 0 })
    static const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x08, 0x04, 0x0a, 0x05, 0x0a, 0x05, 0x00, 0x00};
    const uint32_t dsdtLen = 36 + sizeof aml;
    header(DSDT, "DSDT", dsdtLen, 2);
    memcpy(&mem[DSDT + 36], aml, sizeof aml);
    sum(DSDT, dsdtLen, 9);
    // FADT (revision 6, 276 bytes)
    header(FADT, "FACP", 276, 6);
    put(FADT + 40, at + DSDT, 4);
    put(FADT + 46, 9, 2);        // SCI_INT
    put(FADT + 56, 0x600, 4);    // PM1a_EVT_BLK
    put(FADT + 64, 0x604, 4);    // PM1a_CNT_BLK
    put(FADT + 76, 0x608, 4);    // PM_TMR_BLK
    mem[FADT + 88] = 4; mem[FADT + 89] = 2; mem[FADT + 91] = 4;  // their lengths
    put(FADT + 96, 101, 2);      // P_LVL2_LAT > 100: no C2
    put(FADT + 98, 1001, 2);     // P_LVL3_LAT > 1000: no C3
    mem[FADT + 108] = 0x32;      // CENTURY: CMOS register 0x32
    put(FADT + 109, 1u << 0 | 1u << 1, 2);  // IAPC_BOOT_ARCH: legacy devices, 8042
    put(FADT + 112, 1u << 0 | 1u << 2 | 1u << 4 | 1u << 5 | 1u << 8 | 1u << 10, 4);  // WBINVD, C1, power and sleep buttons as control methods, 32-bit timer, RESET_REG_SUP
    // reset register: system I/O 0xcf9, value 6
    mem[FADT + 116] = 1; mem[FADT + 117] = 8; mem[FADT + 119] = 1; put(FADT + 120, 0xcf9, 8);
    mem[FADT + 128] = 6;
    put(FADT + 131, 6, 1);  // minor version
    put(FADT + 140, at + DSDT, 8);
    // the extended (64-bit) forms of the same blocks
    auto gas = [&](size_t o, unsigned bits, uint64_t a) { mem[o] = 1; mem[o + 1] = (uint8_t)bits; mem[o + 3] = bits == 32 ? 3 : 2; put(o + 4, a, 8); };
    gas(FADT + 148, 32, 0x600);
    gas(FADT + 172, 16, 0x604);
    gas(FADT + 208, 32, 0x608);
    sum(FADT, 276, 9);
    // MADT
    size_t p = MADT + 44;
    for (auto& c : m.cpus) {
        if (c->apic.id < 255) { mem[p] = 0; mem[p + 1] = 8; mem[p + 2] = (uint8_t)c->id; mem[p + 3] = (uint8_t)c->apic.id; put(p + 4, 1, 4); p += 8; }
        else { mem[p] = 9; mem[p + 1] = 16; put(p + 4, c->apic.id, 4); put(p + 8, 1, 4); put(p + 12, c->id, 4); p += 16; }
    }
    mem[p] = 1; mem[p + 1] = 12; mem[p + 2] = 0; put(p + 4, 0xfec00000, 4); put(p + 8, 0, 4); p += 12;
    // IRQ0 -> GSI 2; the virtio interrupts level, active high
    mem[p] = 2; mem[p + 1] = 10; mem[p + 2] = 0; mem[p + 3] = 0; put(p + 4, 2, 4); put(p + 8, 0, 2); p += 10;
    for (unsigned irq : b.levelIrqs) { mem[p] = 2; mem[p + 1] = 10; mem[p + 3] = (uint8_t)irq; put(p + 4, irq, 4); put(p + 8, 0x0d, 2); p += 10; }
    mem[p] = 4; mem[p + 1] = 6; mem[p + 2] = 0xff; put(p + 3, 0, 2); mem[p + 5] = 1; p += 6;  // LINT1 is NMI
    const uint32_t madtLen = (uint32_t)(p - MADT);
    header(MADT, "APIC", madtLen, 5);
    put(MADT + 36, 0xfee00000, 4);
    put(MADT + 40, 1, 4);  // PCAT_COMPAT
    sum(MADT, madtLen, 9);
    // HPET
    header(HPET, "HPET", 56, 1);
    put(HPET + 36, 0x0000a201, 4);  // as the capabilities register: 3 comparators, 64-bit, legacy replacement capable
    mem[HPET + 40] = 0; mem[HPET + 41] = 64; put(HPET + 44, 0xfed00000, 8);
    mem[HPET + 52] = 0;
    put(HPET + 53, 0x80, 2);
    sum(HPET, 56, 9);
    // XSDT
    const uint64_t tables[] = {at + FADT, at + MADT, at + HPET};
    header(XSDT, "XSDT", 36 + 8 * 3, 1);
    for (unsigned i = 0; i < 3; i++) put(XSDT + 36 + 8 * i, tables[i], 8);
    sum(XSDT, 36 + 24, 9);
    // RSDP (revision 2)
    memcpy(&mem[RSDP], "RSD PTR ", 8);
    memcpy(&mem[RSDP + 9], "MVPLAT", 6);
    mem[RSDP + 15] = 2;
    put(RSDP + 16, 0, 4);
    put(RSDP + 20, 36, 4);
    put(RSDP + 24, at + XSDT, 8);
    sum(RSDP, 20, 8);
    sum(RSDP, 36, 32);
    pokeX86(m, at, mem.data(), mem.size());
    return at + RSDP;
}

// Long mode for the first processor: a GDT (0x10 code, 0x18 data), page
// tables mapping the first 4 GiB one to one with 1 GiB pages, interrupts off.
void x86LongMode(x86::Machine& m, x86::Cpu& c) {
    using namespace x86;
    const uint64_t gdt[4] = {0, 0, 0x00af9a000000ffffull, 0x00cf92000000ffffull};
    pokeX86(m, 0x6000, gdt, sizeof gdt);
    const uint64_t pml4 = 0x9000, pdpt = 0xa000;
    const uint64_t e = pdpt | 3;
    pokeX86(m, pml4, &e, 8);
    for (uint64_t i = 0; i < 4; i++) {
        const uint64_t v = i << 30 | 0x83;
        pokeX86(m, pdpt + 8 * i, &v, 8);
    }
    c.gdtBase = 0x6000;
    c.gdtLim = sizeof gdt - 1;
    c.idtBase = 0;
    c.idtLim = 0;
    c.cr3 = pml4;
    c.cr4 = CR4_PAE;
    c.efer = EFER_LME | EFER_LMA;
    c.cr0 = CR0_PE | CR0_MP | CR0_ET | CR0_NE | CR0_WP | CR0_PG;
    c.sg[CS] = x86::Machine::segFromDesc(0x10, gdt[2]);
    for (unsigned s : {ES, SS, DS, FS, GS}) c.sg[s] = x86::Machine::segFromDesc(0x18, gdt[3]);
    c.cpl = 0;
    c.fl = 2;
    c.waitSipi = false;
    c.flushTlb();
}

int runX86(const Options& o, const std::string& text, const fs::path& dir) {
    using namespace x86;
    X86Board b;
    x86::Machine& m = b.m;
    m.quiet = o.quiet;
    json::Value pl = json::parse(text);
    buildX86(b, pl, dir, o);
    m.maxCycles = o.maxCycles > 0 ? (uint64_t)o.maxCycles : UINT64_MAX;
    Cpu& c0 = *m.cpus[0];
    const std::string prog = !o.elf.empty() ? o.elf : o.kernel;
    if (prog.empty()) throw std::runtime_error("no program");
    std::vector<uint8_t> f = readFile(prog);
    const uint64_t rsdp = acpiTables(b, 0xe0000);
    if (f.size() >= 4 && !memcmp(f.data(), "\x7f" "ELF", 4)) {
        Elf e = readElf(prog);
        uint64_t top = 0;
        for (auto& s : e.segs) { pokeX86(m, s.addr, s.data.data(), s.data.size()); top = std::max(top, s.addr + s.data.size()); }
        x86LongMode(m, c0);
        c0.cr4 |= CR4_OSFXSR | CR4_OSXMMEXCPT;  // bare metal: SSE on, as firmware leaves it
        c0.rip = e.entry;
        c0.r[4] = b.ramLow & ~0xfffull;  // the stack: the top of the low RAM
        c0.r[7] = rsdp;
        (void)top;
    } else {
        // bzImage: the protected-mode kernel at its preferred address, the
        // zero page at 0x7000, the command line at 0x20000
        if (f.size() < 0x264 || memcmp(f.data() + 0x202, "HdrS", 4)) throw std::runtime_error(prog + ": not a bzImage");
        uint16_t ver;
        memcpy(&ver, f.data() + 0x206, 2);
        if (ver < 0x020c) throw std::runtime_error(prog + ": boot protocol " + std::to_string(ver >> 8) + "." + std::to_string(ver & 0xff) + " has no 64-bit entry (2.12 or later is needed)");
        uint16_t xlf;
        memcpy(&xlf, f.data() + 0x236, 2);
        if (!(xlf & 1)) throw std::runtime_error(prog + ": the kernel has no 64-bit entry point (XLF_KERNEL_64)");
        unsigned setupSects = f[0x1f1] ? f[0x1f1] : 4;
        const size_t pmOff = (size_t)(setupSects + 1) * 512;
        uint64_t pref = 0;
        uint32_t initSize = 0, align = 0;
        memcpy(&pref, f.data() + 0x258, 8);
        memcpy(&initSize, f.data() + 0x260, 4);
        memcpy(&align, f.data() + 0x230, 4);
        uint64_t load = pref ? pref : 0x1000000;
        if (load + initSize > b.ramLow) throw std::runtime_error("the kernel needs RAM up to " + std::to_string((load + initSize) >> 20) + " MiB");
        pokeX86(m, load, f.data() + pmOff, f.size() - pmOff);
        std::vector<uint8_t> zp(4096, 0);
        const size_t hdrEnd = std::min<size_t>(0x202 + f[0x201], 4096);
        memcpy(&zp[0x1f1], f.data() + 0x1f1, hdrEnd - 0x1f1);
        zp[0x210] = 0xff;            // type_of_loader: undefined
        zp[0x211] |= 0x80 | 0x01;    // CAN_USE_HEAP, LOADED_HIGH
        const uint16_t heapEnd = 0xfe00;
        memcpy(&zp[0x224], &heapEnd, 2);
        // the command line
        std::string cmd = o.haveAppend ? o.append : "console=ttyS0";
        for (auto& v : b.virtio) {
            char buf[64];
            snprintf(buf, sizeof buf, " virtio_mmio.device=4K@0x%llx:%u", (unsigned long long)v.base, v.irq);
            cmd += buf;
        }
        if (cmd.size() > 0xfff0) throw std::runtime_error("-append: the command line is too long");
        pokeX86(m, 0x20000, cmd.c_str(), cmd.size() + 1);
        const uint32_t cl = 0x20000;
        memcpy(&zp[0x228], &cl, 4);
        // the initrd: high in RAM, below 1 GiB and the kernel's limit
        if (!o.initrd.empty()) {
            std::vector<uint8_t> rd = readFile(o.initrd);
            uint32_t maxAddr = 0x37ffffff;
            memcpy(&maxAddr, f.data() + 0x22c, 4);
            uint64_t top = std::min<uint64_t>({b.ramLow, (uint64_t)maxAddr + 1, 1ull << 30});
            const uint64_t at = (top - rd.size()) & ~0xfffull;
            if (top < rd.size() || at < load + initSize) throw std::runtime_error("the initrd does not fit in RAM above the kernel");
            pokeX86(m, at, rd.data(), rd.size());
            const uint32_t lo = (uint32_t)at, sz = (uint32_t)rd.size();
            memcpy(&zp[0x218], &lo, 4);
            memcpy(&zp[0x21c], &sz, 4);
        }
        // e820
        struct E { uint64_t a, n; uint32_t t; } __attribute__((packed));
        std::vector<E> map = {{0, 0x9fc00, 1}, {0x9fc00, 0x400, 2}, {0xe0000, 0x20000, 2}, {0x100000, b.ramLow - 0x100000, 1}};
        if (b.ramHigh) map.push_back({4ull << 30, b.ramHigh, 1});
        map.push_back({0xfec00000, 0x1000, 2});
        map.push_back({0xfed00000, 0x1000, 2});
        map.push_back({0xfee00000, 0x1000, 2});
        zp[0x1e8] = (uint8_t)map.size();
        memcpy(&zp[0x2d0], map.data(), map.size() * sizeof(E));
        memcpy(&zp[0x070], &rsdp, 8);  // acpi_rsdp_addr
        pokeX86(m, 0x7000, zp.data(), zp.size());
        x86LongMode(m, c0);
        c0.rip = load + 0x200;
        c0.r[6] = 0x7000;
        c0.r[4] = 0x7000;
        (void)align;
    }
    m.program = prog;
    if (o.map) {
        std::cout << "mvplat: " << m.cpus.size() << " x86-64 processor" << (m.cpus.size() == 1 ? "" : "s") << ", "
                  << 1e6 / (double)m.cyclePs_ << " MHz\n";
        for (auto& d : m.bus.devices()) {
            char buf[160];
            snprintf(buf, sizeof buf, "  0x%08llx..0x%08llx  %-10s %s\n", (unsigned long long)d->base,
                     (unsigned long long)(d->base + d->size - 1), d->type.c_str(), d->name.c_str());
            std::cout << buf;
        }
        for (auto& d : m.io.devices()) {
            char buf[160];
            snprintf(buf, sizeof buf, "  port 0x%04llx..0x%04llx  %-10s %s\n", (unsigned long long)d->base,
                     (unsigned long long)(d->base + d->size - 1), d->type.c_str(), d->name.c_str());
            std::cout << buf;
        }
        std::cout.flush();
    }
    const auto t0 = std::chrono::steady_clock::now();
    int code = m.run();
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fflush(stdout);
    uint64_t cyc = 0;
    for (auto& c : m.cpus) cyc = std::max(cyc, c->cycle);
    if (!m.exit_ && !m.resetRequested && cyc >= m.maxCycles) {
        std::cerr << "mvplat: stopped at cycle " << cyc << " (-max-cycles)\n";
        code = 4;
    }
    if (!o.quiet) {
        const uint64_t n = m.instructions();
        char buf[200];
        snprintf(buf, sizeof buf, "mvplat: %llu instructions, %llu cycles (%.3f ms simulated) in %.3f s, %.1f MIPS; exit code %d\n",
                 (unsigned long long)n, (unsigned long long)cyc, (double)(cyc * m.cyclePs_) / 1e9, s,
                 s > 0 ? (double)n / s / 1e6 : 0.0, code);
        std::cerr << buf;
        uint64_t blocks = 0, jn = 0;
        for (auto& c : m.cpus) { if (c->jit) blocks += c->jit->compiled; jn += c->jitInsns; }
        if (blocks) {
            snprintf(buf, sizeof buf, "mvplat: %llu blocks translated, %.1f%% of the instructions run in them\n",
                     (unsigned long long)blocks, n ? 100.0 * (double)jn / (double)n : 0.0);
            std::cerr << buf;
        }
    }
    return code;
}
