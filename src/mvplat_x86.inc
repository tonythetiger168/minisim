// mvplat_x86.inc - mvplat's x86-64 PC: the built-in board, a platform file
// with "arch": "x86_64", loading a bare-metal ELF, booting a Linux bzImage
// through its 64-bit boot protocol (Documentation/arch/x86/boot.rst) or
// starting UEFI firmware (-bios, e.g. EDK2's OVMF) at the reset vector, and
// the run. Part of mvplat.cpp (inside its anonymous namespace).

const char* kBuiltinX86 = R"({
  "arch": "x86_64",
  "name": "pc-x86_64",
  "harts": 1,
  "ram": "1G",
  "devices": []
})";

bool xnuKernelFile(const uint8_t* h, size_t n);

// An x86-64 program: an ELF for machine 62, a Linux bzImage ("HdrS" at
// 0x202), or a Darwin kernel (a 64-bit x86-64 Mach-O, mvplat_xnu.inc).
bool x86File(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    uint8_t h[0x210] = {};
    in.read((char*)h, sizeof h);
    const auto got = in.gcount();
    if (got < 20) return false;
    if (!memcmp(h, "\x7f" "ELF", 4)) return (h[18] | h[19] << 8) == 62;
    if (xnuKernelFile(h, (size_t)got)) return true;
    return got >= 0x206 && !memcmp(h + 0x202, "HdrS", 4);
}

// UEFI firmware for a PC: a flash image that starts with a firmware volume
// ("_FVH" at 0x28, PI specification volume 3) and is a whole number of 64 KiB.
bool x86Firmware(const std::string& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto size = (uint64_t)in.tellg();
    if (size < 0x10000 || size % 0x1000 || size > (16u << 20)) return false;
    in.seekg(0);
    uint8_t h[0x30] = {};
    in.read((char*)h, sizeof h);
    return in.gcount() == sizeof h && !memcmp(h + 0x28, "_FVH", 4);
}

struct X86Board {
    x86::Machine m;
    x86::IoApic* ioapic = nullptr;
    x86::PciHost pci;
    x86::FwCfg* fwcfg = nullptr;
    x86::Cmos* cmos = nullptr;
    x86::Pic* pic[2] = {};
    x86::I8042* kbd = nullptr;
    x86::StdVga* vga = nullptr;
    uint64_t ramLow = 0, ramHigh = 0;  // below 4 GiB (from 0), above (from 4 GiB)
    uint64_t mmio64Base = 0, mmio64End = 0;  // the PCI 64-bit window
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
    if (const json::Value* v = pl.get("cpuid_signature")) m.feat.signature = (uint32_t)v->u64();
    m.addCpus(n);
    // RAM: from 0 up to 2 GiB, the rest above 4 GiB (PCI's windows and
    // ECAM are in between)
    const uint64_t ram = pl.get("ram") ? pl.get("ram")->u64() : 1ull << 30;
    if (ram < (16ull << 20)) throw std::runtime_error("an x86-64 platform needs at least 16 MiB of \"ram\"");
    b.ramLow = std::min<uint64_t>(ram, 2ull << 30);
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
    // a device's interrupt goes to its I/O APIC input and, for the ISA ones,
    // to the 8259 input of the same number (IRQ0 is I/O APIC input 2)
    m.irqHook = [&b, ia = io.get()](unsigned src, bool lvl) {
        ia->set(src, lvl);
        if (src >= 16 || src == 0 || !b.pic[0]) return;
        const unsigned irq = src == 2 ? 0 : src;
        if (irq < 8) b.pic[0]->input(irq, lvl); else b.pic[1]->input(irq - 8, lvl);
    };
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
    for (unsigned i = 0; i < 2; i++) {
        auto pic = std::make_unique<Pic>();
        pic->name = i == 0 ? "pic-master" : "pic-slave";
        pic->base = i == 0 ? 0x20 : 0xa0;
        pic->p = &m;
        pic->m = &m;
        b.pic[i] = pic.get();
        m.io.add(std::move(pic));
    }
    b.pic[0]->slave = b.pic[1];
    b.pic[1]->master = b.pic[0];
    m.intAck = [&b] { return b.pic[0]->ack(); };
    auto el = std::make_unique<Elcr>();
    el->name = "elcr";
    el->base = 0x4d0;
    el->pic[0] = b.pic[0];
    el->pic[1] = b.pic[1];
    el->p = &m;
    m.io.add(std::move(el));
    auto cm = std::make_unique<Cmos>();
    cm->name = "cmos";
    cm->base = 0x70;
    cm->p = &m;
    b.cmos = cm.get();
    m.io.add(std::move(cm));
    {
        auto k = std::make_unique<I8042>();
        k->name = "i8042";
        k->base = 0x60;
        k->m = &m;
        k->p = &m;
        k->irq = [&m](unsigned n, bool lvl) { m.setIrq(n, lvl); };
        for (auto& [t, text] : o.keysAt) k->timed.push_back({(uint64_t)(t * 1e12), text});
        std::stable_sort(k->timed.begin(), k->timed.end(), [](auto& a, auto& c) { return a.first < c.first; });
        auto kc = std::make_unique<I8042Cmd>();
        kc->name = "i8042-cmd";
        kc->base = 0x64;
        kc->k = k.get();
        b.kbd = k.get();
        kc->p = &m;
        m.io.add(std::move(k));
        m.io.add(std::move(kc));
    }
    for (auto [port, len] : {std::pair<unsigned, unsigned>{0x80, 1}, {0x92, 1}, {0xe9, 1}, {0xf4, 1}}) {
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
    // PCI: the Q35 host and LPC bridges, configuration through 0xcf8 and
    // ECAM, the 32-bit window [2 GiB, ECAM), the 64-bit one where OVMF puts
    // it (above the RAM, aligned to its 32 GiB size), I/O from 0x6000
    {
        PciHost& h = b.pci;
        h.setGsi = [&m](unsigned g, bool lvl) { m.setIrq(g, lvl); };
        h.msi = [&m](uint64_t a, uint32_t d) {
            if ((a >> 20) != 0xfee) return;
            const unsigned mode = d >> 8 & 7;
            m.apicSend(nullptr, (uint32_t)(a >> 12 & 0xff), a >> 2 & 1, mode == 1 ? 0 : mode, d & 0xff, false, 0, false);
        };
        h.reset = [&m] { m.resetRequested = true; };
        h.add(std::make_unique<Q35Host>(), 0);
        h.add(std::make_unique<Q35Lpc>(), 0x1f);
        auto vga = std::make_unique<StdVga>();
        vga->screen = o.screen;
        vga->frames = o.frames;
        b.vga = vga.get();
        h.add(std::move(vga), 1);
        auto sata = std::make_unique<Ahci>();
        if (o.sata.size() > Ahci::PORTS - 1) throw std::runtime_error("-sata: at most " + std::to_string(Ahci::PORTS - 1) + " disks");
        for (size_t i = 0; i < o.sata.size(); i++) {
            auto d = std::make_unique<AhciDrive>();
            d->open(o.sata[i], o.diskWrite, false);
            sata->attach((unsigned)i, std::move(d));
        }
        if (!o.cdrom.empty()) {
            auto d = std::make_unique<AhciDrive>();
            d->open(o.cdrom, false, true);
            sata->attach(Ahci::PORTS - 1, std::move(d));
        }
        h.add(std::move(sata), 0x1f, 2);
        if (o.nvme.size() > 8) throw std::runtime_error("-nvme: at most 8 controllers");
        for (size_t i = 0; i < o.nvme.size(); i++) {
            auto nv = std::make_unique<Nvme>();
            nv->index = (unsigned)i;
            nv->disk = std::make_unique<AhciDrive>();
            nv->disk->open(o.nvme[i], o.diskWrite, false);
            h.add(std::move(nv), 3 + (unsigned)i);
        }
        // -nic: Intel 82574L network adapters, at devices 16, 17, ...
        if (o.nics.size() > 4) throw std::runtime_error("-nic: at most 4 adapters");
        for (size_t i = 0; i < o.nics.size(); i++) {
            auto e = std::make_unique<E1000e>();
            e->name = "nic" + std::to_string(i);
            e->mac[5] = (uint8_t)(0x60 + i);
            const std::string& spec = o.nics[i];
            if (spec.rfind("dgram:", 0) == 0) {
                const std::string rest = spec.substr(6);
                const size_t c = rest.find(',');
                if (c == std::string::npos) throw std::runtime_error("-nic dgram:LOCAL,REMOTE: no comma in '" + spec + "'");
                e->link.useDgram(rest.substr(0, c), rest.substr(c + 1));
            } else if (spec != "user") {
                throw std::runtime_error("-nic: unknown back end '" + spec + "' (user, dgram:LOCAL,REMOTE)");
            }
            if (i == 0) {
                for (const std::string& fw : o.netFwd) e->link.forward(fw);
                if (!o.netPcap.empty() && o.nets.empty()) e->link.capture(o.netPcap);
            }
            e->resetFn();
            h.add(std::move(e), 16 + (unsigned)i);
        }
        if (!o.netFwd.empty() && o.nics.empty()) throw std::runtime_error("-net-fwd needs -nic user");
        for (auto& f : h.fns) f->p = &m;
        auto cp = std::make_unique<PciHost::CfgPort>();
        cp->name = "pci-cfg";
        cp->base = 0xcf8;
        cp->h = &h;
        cp->p = &m;
        m.io.add(std::move(cp));
        auto ec = std::make_unique<PciHost::Ecam>();
        ec->name = "pci-ecam";
        ec->h = &h;
        ec->p = &m;
        m.bus.add(std::move(ec));
        const uint64_t top = (4ull << 30) + b.ramHigh;
        b.mmio64Base = (top + (32ull << 30) - 1) & ~((32ull << 30) - 1);
        b.mmio64End = b.mmio64Base + (32ull << 30);
        struct W { const char* n; uint64_t a, e; bool io; };
        for (W w : {W{"pci-mmio32", 0x80000000ull, PciHost::ECAM, false}, W{"pci-mmio64", b.mmio64Base, b.mmio64End, false},
                    W{"pci-io", 0x6000, 0x10000, true}}) {
            auto win = std::make_unique<PciHost::Window>();
            win->name = w.n;
            win->base = w.a;
            win->size = w.e - w.a;
            win->io = w.io;
            win->h = &h;
            win->p = &m;
            win->primary = w.io;
            (w.io ? m.io : m.bus).add(std::move(win));
        }
    }
    // the firmware configuration interface at 0x510
    {
        auto fc = std::make_unique<FwCfg>();
        fc->name = "fw-cfg";
        fc->base = 0x510;
        fc->p = &m;
        b.fwcfg = fc.get();
        m.io.add(std::move(fc));
    }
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
    static const unsigned freeIrqs[] = {5, 6, 7, 10, 11, 13, 14, 15, 3};  // 1 and 12: the 8042; 9: the SCI
    unsigned slot = 0, irqAt = 0;
    auto place = [&](VirtioMmio& v, const char* what) {
        if (irqAt >= sizeof freeIrqs / sizeof freeIrqs[0]) throw std::runtime_error(std::string(what) + ": no interrupt left (at most 9 virtio devices)");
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

// The ACPI tables (x86acpi.hpp) for this board.
x86::AcpiTables x86Acpi(X86Board& b) {
    x86::AcpiConfig cf;
    for (auto& c : b.m.cpus) cf.cpus.push_back({c->id, c->apic.id});
    cf.levelIrqs = b.levelIrqs;
    cf.mmio64Base = b.mmio64Base;
    cf.mmio64End = b.mmio64End;
    return x86::buildAcpi(cf);
}

// The tables at `at`, below 1 MiB (a kernel mvplat boots itself finds the
// RSDP through the zero page). Returns the RSDP's address.
uint64_t acpiTables(X86Board& b, uint64_t at) {
    x86::AcpiTables T = x86Acpi(b);
    std::vector<uint8_t> t, r;
    const uint64_t tablesAt = at + 0x40;
    T.place(tablesAt, t, r);
    if (0x40 + t.size() > 0x20000) throw std::runtime_error("the ACPI tables do not fit below 1 MiB");
    pokeX86(b.m, at, r.data(), r.size());
    pokeX86(b.m, tablesAt, t.data(), t.size());
    return at;
}

// What fw_cfg tells firmware about the machine (every run, so bare-metal
// programs may read it too): memory, processors, the e820 map, the ACPI
// tables with their loader script.
void x86FwCfgSetup(X86Board& b) {
    using namespace x86;
    x86::Machine& m = b.m;
    FwCfg& f = *b.fwcfg;
    f.item64(FwCfg::RAM_SIZE, b.ramLow + b.ramHigh);
    f.item16(FwCfg::NB_CPUS, (uint16_t)m.cpus.size());
    f.item16(FwCfg::MAX_CPUS, (uint16_t)m.cpus.size());
    f.item(FwCfg::UUID, std::vector<uint8_t>(16, 0));
    f.item16(FwCfg::BOOT_MENU, 0);
    // etc/e820: the RAM (address, length, type 1), the reserved ECAM
    struct E { uint64_t a, n; uint32_t t; } __attribute__((packed));
    std::vector<E> map = {{0, b.ramLow, 1}};
    if (b.ramHigh) map.push_back({4ull << 30, b.ramHigh, 1});
    map.push_back({PciHost::ECAM, PciHost::ECAM_SIZE, 2});
    std::vector<uint8_t> e(map.size() * sizeof(E));
    memcpy(e.data(), map.data(), e.size());
    f.file("etc/e820", e);
    x86::AcpiTables T = x86Acpi(b);
    f.file("etc/acpi/tables", T.tables);
    f.file("etc/acpi/rsdp", T.rsdp);
    f.file("etc/table-loader", T.loader());
    // SMBIOS: the machine's name, processors, memory
    SmbiosInfo si;
    si.cpus = (unsigned)m.cpus.size();
    si.mhz = (unsigned)std::min<uint64_t>(65535, 1000000 / m.cyclePs_);
    si.ram.push_back({0, b.ramLow});
    if (b.ramHigh) si.ram.push_back({4ull << 30, b.ramHigh});
    {
        Cpu& c = *m.cpus[0];
        const uint64_t r0 = c.r[0], r1 = c.r[1], r2 = c.r[2], r3 = c.r[3];
        c.r[0] = 1; c.r[1] = 0;
        m.cpuid(c);
        si.cpuid1Eax = (uint32_t)c.r[0];
        si.cpuid1Edx = (uint32_t)c.r[2];
        c.r[0] = r0; c.r[1] = r1; c.r[2] = r2; c.r[3] = r3;
    }
    SmbiosTables S = buildSmbios(si);
    f.file("etc/smbios/smbios-tables", S.tables);
    f.file("etc/smbios/smbios-anchor", S.anchor);
}

// Firmware (-bios): the image at the top of 4 GiB, writable (OVMF then
// keeps its variables in memory); the memory sizes in the CMOS; -kernel,
// -initrd and -append for the firmware to boot.
void x86FirmwareSetup(X86Board& b, const Options& o) {
    using namespace x86;
    x86::Machine& m = b.m;
    // the firmware flash at the top of the first 4 GiB; a variable store
    // given apart (-bios-vars, as OVMF_VARS.fd beside OVMF_CODE.fd) right
    // below it, written back at the end
    uint64_t top = 4ull << 30, total = 0;
    auto flash = [&](const std::string& path, const char* name, bool writeBack) {
        std::vector<uint8_t> img = readFile(path);
        total += img.size();
        if (img.empty() || img.size() % 0x1000 || total > (16u << 20)) throw std::runtime_error(path + ": a firmware image is a multiple of 4 KiB, at most 16 MiB in all");
        auto fl = std::make_unique<Pflash>(std::move(img));
        fl->name = name;
        fl->base = top - fl->size;
        top = fl->base;
        fl->p = &m;
        if (writeBack) fl->writeBack = path;
        fl->changed = [&m](unsigned h) { if (h < m.cpus.size()) m.cpus[h]->flushTlb(); };
        m.bus.add(std::move(fl));
    };
    flash(o.bios, "flash", false);
    if (!o.biosVars.empty()) flash(o.biosVars, "flash-vars", true);
    FwCfg& f = *b.fwcfg;
    // the CMOS's memory sizes: 1 MiB up in KiB, 16 MiB up and 4 GiB up in 64 KiB
    Cmos& c = *b.cmos;
    const uint64_t ext = std::min<uint64_t>((b.ramLow - (1u << 20)) >> 10, 0xffff);
    c.setByte(0x17, (uint8_t)ext); c.setByte(0x18, (uint8_t)(ext >> 8));
    c.setByte(0x30, (uint8_t)ext); c.setByte(0x31, (uint8_t)(ext >> 8));
    const uint64_t above16 = b.ramLow > (16u << 20) ? std::min<uint64_t>((b.ramLow - (16u << 20)) >> 16, 0xffff) : 0;
    c.setByte(0x34, (uint8_t)above16); c.setByte(0x35, (uint8_t)(above16 >> 8));
    const uint64_t high = b.ramHigh >> 16;
    c.setByte(0x5b, (uint8_t)high); c.setByte(0x5c, (uint8_t)(high >> 8)); c.setByte(0x5d, (uint8_t)(high >> 16));
    c.setByte(0x5f, (uint8_t)(m.cpus.size() - 1));
    // a kernel for the firmware: the setup sectors and the rest apart, the
    // command line with its NUL
    if (!o.kernel.empty()) {
        std::vector<uint8_t> k = readFile(o.kernel);
        if (k.size() < 0x264 || memcmp(k.data() + 0x202, "HdrS", 4)) throw std::runtime_error(o.kernel + ": not a bzImage");
        const unsigned sects = k[0x1f1] ? k[0x1f1] : 4;
        const size_t setup = (size_t)(sects + 1) * 512;
        if (setup >= k.size()) throw std::runtime_error(o.kernel + ": not a bzImage");
        f.item32(FwCfg::SETUP_SIZE, (uint32_t)setup);
        f.item(FwCfg::SETUP_DATA, std::vector<uint8_t>(k.begin(), k.begin() + (ptrdiff_t)setup));
        f.item32(FwCfg::KERNEL_SIZE, (uint32_t)(k.size() - setup));
        f.item(FwCfg::KERNEL_DATA, std::vector<uint8_t>(k.begin() + (ptrdiff_t)setup, k.end()));
        if (!o.initrd.empty()) {
            std::vector<uint8_t> rd = readFile(o.initrd);
            f.item32(FwCfg::INITRD_SIZE, (uint32_t)rd.size());
            f.item(FwCfg::INITRD_DATA, std::move(rd));
        }
        std::string cmd = o.haveAppend ? o.append : "console=ttyS0";
        for (auto& v : b.virtio) {
            char buf[64];
            snprintf(buf, sizeof buf, " virtio_mmio.device=4K@0x%llx:%u", (unsigned long long)v.base, v.irq);
            cmd += buf;
        }
        std::vector<uint8_t> cl(cmd.begin(), cmd.end());
        cl.push_back(0);
        f.item32(FwCfg::CMDLINE_SIZE, (uint32_t)cl.size());
        f.item(FwCfg::CMDLINE_DATA, std::move(cl));
    }
}

#include "mvplat_xnu.inc"

// MVPLAT_X86_STATE=1: each processor's state at the end of the run and the
// return addresses found by following RBP (for symbolising a hang)
// More of the processor's state for MVPLAT_X86_STATE: every general
// register, the code around rip, the PE image rip is in (its base, size and
// CodeView record, to look its symbols up) and the stack, with values that
// point into that image shown as offsets.
static void x86DumpMore(x86::Machine& m, x86::Cpu& c) {
    using namespace x86;
    char buf[400];
    auto rd = [&](uint64_t va, unsigned n, uint64_t& v) {
        try { v = m.physRead(c, m.xlate(c, va, 0, false), n); return true; } catch (...) { return false; }
    };
    static const char* nm[16] = {"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"};
    std::string line = "mvplat:   regs";
    for (int i = 0; i < 16; i++) {
        snprintf(buf, sizeof buf, " %s=0x%llx", nm[i], (unsigned long long)c.r[i]);
        line += buf;
    }
    snprintf(buf, sizeof buf, " idt=0x%llx gdt=0x%llx\n", (unsigned long long)c.idtBase, (unsigned long long)c.gdtBase);
    std::cerr << line << buf;
    line = "mvplat:   code";
    for (int64_t i = -32; i < 16; i++) {
        uint64_t v;
        if (!rd(c.rip + i, 1, v)) { line += " .."; continue; }
        snprintf(buf, sizeof buf, i == 0 ? " [%02x]" : " %02x", (unsigned)v);
        line += buf;
    }
    std::cerr << line << "\n";
    // the PE image around rip: an "MZ" page whose e_lfanew points at "PE\0\0"
    uint64_t base = 0, size = 0;
    for (uint64_t pg = c.rip & ~0xfffull, k = 0; k < 8192 && pg; k++, pg -= 0x1000) {
        uint64_t mz, lf, pe, sz;
        if (!rd(pg, 2, mz) || mz != 0x5a4d) continue;
        if (!rd(pg + 0x3c, 4, lf) || lf > 0x1000 || !rd(pg + lf, 4, pe) || pe != 0x4550) continue;
        if (!rd(pg + lf + 24 + 56, 4, sz) || pg + sz <= c.rip) continue;
        base = pg; size = sz;
        uint64_t magic = 0, dbgRva = 0, dbgSz = 0;
        rd(pg + lf + 24, 2, magic);
        const uint64_t dd = pg + lf + 24 + (magic == 0x20b ? 112 : 96) + 6 * 8;
        rd(dd, 4, dbgRva); rd(dd + 4, 4, dbgSz);
        snprintf(buf, sizeof buf, "mvplat:   image 0x%llx size 0x%llx, rip = image+0x%llx\n", (unsigned long long)pg,
                 (unsigned long long)sz, (unsigned long long)(c.rip - pg));
        std::cerr << buf;
        for (uint64_t e = 0; dbgRva && e + 28 <= dbgSz && e < 28 * 16; e += 28) {
            uint64_t type = 0, rva = 0;
            rd(pg + dbgRva + e + 12, 4, type); rd(pg + dbgRva + e + 20, 4, rva);
            uint64_t sig = 0;
            if (type != 2 || !rva || !rd(pg + rva, 4, sig) || sig != 0x53445352) continue;  // "RSDS"
            std::string guid, name;
            for (int b = 0; b < 16; b++) { uint64_t v = 0; rd(pg + rva + 4 + b, 1, v); snprintf(buf, sizeof buf, "%02x", (unsigned)v); guid += buf; }
            uint64_t age = 0; rd(pg + rva + 20, 4, age);
            for (int b = 0; b < 260; b++) { uint64_t v = 0; if (!rd(pg + rva + 24 + b, 1, v) || !v) break; name += (char)v; }
            snprintf(buf, sizeof buf, "mvplat:   codeview %s guid(bytes) %s age %llu\n", name.c_str(), guid.c_str(), (unsigned long long)age);
            std::cerr << buf;
        }
        break;
    }
    // MVPLAT_X86_PEEK="ADDR[:N],..." prints N quadwords (default 8) at each
    // virtual ADDR; "img+OFF" is an offset in the image found above.
    if (const char* pk = getenv("MVPLAT_X86_PEEK")) {
        std::string spec = pk;
        size_t at = 0;
        while (at < spec.size()) {
            size_t end = spec.find(',', at);
            if (end == std::string::npos) end = spec.size();
            std::string item = spec.substr(at, end - at);
            at = end + 1;
            uint64_t n = 8;
            // "list:HEAD:Q": follow a doubly linked list (next pointer first)
            // from HEAD and print Q quadwords of each entry, up to 32 entries
            if (item.rfind("list:", 0) == 0) {
                const size_t c2 = item.find(':', 5);
                std::string h = item.substr(5, c2 == std::string::npos ? std::string::npos : c2 - 5);
                const uint64_t q = c2 == std::string::npos ? 8 : strtoull(item.c_str() + c2 + 1, nullptr, 0);
                uint64_t head = h.rfind("img+", 0) == 0 ? (base ? base + strtoull(h.c_str() + 4, nullptr, 0) : 0) : strtoull(h.c_str(), nullptr, 0);
                uint64_t e = 0;
                if (!head || !rd(head, 8, e)) continue;
                for (int k = 0; k < 32 && e && e != head; k++) {
                    snprintf(buf, sizeof buf, "mvplat:   entry 0x%llx", (unsigned long long)e);
                    std::string out = buf;
                    for (uint64_t i = 0; i < q && i < 512; i++) {
                        uint64_t v;
                        if (!rd(e + 8 * i, 8, v)) { out += " .."; break; }
                        if (base && v >= base && v < base + size) snprintf(buf, sizeof buf, " img+0x%llx", (unsigned long long)(v - base));
                        else snprintf(buf, sizeof buf, " 0x%llx", (unsigned long long)v);
                        out += buf;
                    }
                    std::cerr << out << "\n";
                    if (!rd(e, 8, e)) break;
                }
                continue;
            }
            if (size_t colon = item.find(':'); colon != std::string::npos) {
                n = strtoull(item.c_str() + colon + 1, nullptr, 0);
                item.resize(colon);
            }
            uint64_t va = 0;
            if (item.rfind("img+", 0) == 0) { if (!base) continue; va = base + strtoull(item.c_str() + 4, nullptr, 0); }
            else va = strtoull(item.c_str(), nullptr, 0);
            std::string out = "mvplat:   peek " + item;
            for (uint64_t i = 0; i < n && i < 512; i++) {
                uint64_t v;
                if (!rd(va + 8 * i, 8, v)) { out += " .."; break; }
                snprintf(buf, sizeof buf, " 0x%llx", (unsigned long long)v);
                out += buf;
            }
            std::cerr << out << "\n";
        }
    }
    // MVPLAT_X86_DUMP="ADDR:LEN:FILE" writes LEN bytes of virtual memory at
    // ADDR ("img" or "img+OFF" as above) to FILE; pages that are not mapped
    // are written as zeros
    if (const char* dp = getenv("MVPLAT_X86_DUMP")) {
        std::string spec = dp;
        const size_t c1 = spec.find(':'), c2 = c1 == std::string::npos ? c1 : spec.find(':', c1 + 1);
        if (c2 != std::string::npos) {
            std::string a = spec.substr(0, c1);
            uint64_t va = 0;
            if (a.rfind("img", 0) == 0) va = base ? base + (a.size() > 4 ? strtoull(a.c_str() + 4, nullptr, 0) : 0) : 0;
            else va = strtoull(a.c_str(), nullptr, 0);
            const uint64_t len = std::min<uint64_t>(strtoull(spec.c_str() + c1 + 1, nullptr, 0), 1ull << 30);
            const std::string file = spec.substr(c2 + 1);
            if (FILE* f = va ? fopen(file.c_str(), "wb") : nullptr) {
                uint64_t missing = 0;
                for (uint64_t o = 0; o < len; o += 8) {
                    uint64_t v = 0;
                    if (!rd(va + o, 8, v)) { v = 0; missing++; }
                    fwrite(&v, 1, std::min<uint64_t>(8, len - o), f);
                }
                fclose(f);
                snprintf(buf, sizeof buf, "mvplat:   dumped 0x%llx bytes at 0x%llx to %s (%llu quadwords not mapped)\n",
                         (unsigned long long)len, (unsigned long long)va, file.c_str(), (unsigned long long)missing);
                std::cerr << buf;
            }
        }
    }
    line = "mvplat:   stack";
    for (int i = 0; i < 64; i++) {
        uint64_t v;
        if (!rd(c.r[4] + 8 * i, 8, v)) break;
        if (base && v >= base && v < base + size) snprintf(buf, sizeof buf, " [%d]img+0x%llx", i, (unsigned long long)(v - base));
        else if (i < 16) snprintf(buf, sizeof buf, " [%d]0x%llx", i, (unsigned long long)v);
        else continue;
        line += buf;
    }
    std::cerr << line << "\n";
}

void x86DumpState(x86::Machine& m) {
    using namespace x86;
    for (auto& cp : m.cpus) {
        Cpu& c = *cp;
        char buf[400];
        snprintf(buf, sizeof buf, "mvplat: cpu%u rip=0x%llx rsp=0x%llx rbp=0x%llx rax=0x%llx rdi=0x%llx rsi=0x%llx fl=0x%llx cpl=%u cr0=0x%llx cr2=0x%llx cr3=0x%llx cr4=0x%llx efer=0x%llx%s\n",
                 c.id, (unsigned long long)c.rip, (unsigned long long)c.r[4], (unsigned long long)c.r[5], (unsigned long long)c.r[0],
                 (unsigned long long)c.r[7], (unsigned long long)c.r[6], (unsigned long long)c.fl, c.cpl, (unsigned long long)c.cr0,
                 (unsigned long long)c.cr2, (unsigned long long)c.cr3, (unsigned long long)c.cr4, (unsigned long long)c.efer,
                 c.waitSipi ? " (waits for STARTUP)" : "");
        std::cerr << buf;
        x86DumpMore(m, c);
        uint64_t bp = c.r[5];
        for (int i = 0; i < 24 && bp; i++) {
            try {
                const uint64_t ret = m.physRead(c, m.xlate(c, bp + 8, 0, false), 8);
                const uint64_t next = m.physRead(c, m.xlate(c, bp, 0, false), 8);
                snprintf(buf, sizeof buf, "mvplat:   frame 0x%llx\n", (unsigned long long)ret);
                std::cerr << buf;
                if (next <= bp) break;
                bp = next;
            } catch (...) { break; }
        }
    }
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
    const std::string prog = !o.bios.empty() ? o.bios : !o.elf.empty() ? o.elf : o.kernel;
    if (prog.empty()) throw std::runtime_error("no program");
    x86FwCfgSetup(b);
    if (!o.bios.empty()) {
        // the first processor starts at the reset vector, the others wait
        // for INIT and STARTUP
        x86FirmwareSetup(b, o);
        m.reboot = !o.noReboot;
    } else {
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
    } else if (xnuKernelFile(f.data(), f.size())) {
        xnuBoot(b, o, f, rsdp, prog);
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
        map.push_back({PciHost::ECAM, PciHost::ECAM_SIZE, 2});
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
    // -vnc: the display and the keyboard and mouse, for a VNC viewer
    VncServer vnc;
    if (!o.vnc.empty()) {
        std::string err;
        if (!vnc.start(o.vnc, err)) throw std::runtime_error(err);
        std::cerr << "mvplat: VNC server on " << vnc.where() << " (no password)\n";
        m.pace = true;
        struct Host { std::chrono::steady_clock::time_point next; uint64_t seen = ~0ull; int x = -1, y = -1; unsigned buttons = 0; };
        auto h = std::make_shared<Host>();
        x86::StdVga* vga = b.vga;
        x86::I8042* kbd = b.kbd;
        m.poll = [&vnc, h, vga, kbd] {
            if (vnc.pending()) {
                vnc.taken();
                for (const VncServer::Event& e : vnc.takeEvents()) {
                    if (e.key) { kbd->hostKeysym(e.keysym, e.down); continue; }
                    const int dx = h->x < 0 ? 0 : e.x - h->x, dy = h->y < 0 ? 0 : e.y - h->y;
                    h->x = e.x; h->y = e.y;
                    int dz = 0;
                    if ((e.buttons & 8) && !(h->buttons & 8)) dz--;
                    if ((e.buttons & 16) && !(h->buttons & 16)) dz++;
                    h->buttons = e.buttons;
                    // VNC: 1 left, 2 middle, 4 right; PS/2: 1 left, 2 right, 4 middle
                    const unsigned ps2 = (e.buttons & 1) | (e.buttons & 2 ? 4 : 0) | (e.buttons & 4 ? 2 : 0);
                    kbd->hostMouse(dx, dy, dz, ps2);
                }
            }
            const auto now = std::chrono::steady_clock::now();
            if (now < h->next) return;
            h->next = now + std::chrono::milliseconds(50);
            if (!vnc.connected()) { h->seen = ~0ull; return; }
            if (vga->changes() == h->seen) return;
            h->seen = vga->changes();
            unsigned w, ht;
            std::vector<uint8_t> rgb = vga->rgb(w, ht);
            vnc.setFrame(w, ht, std::move(rgb));
        };
    }
    const auto t0 = std::chrono::steady_clock::now();
    int code = m.run();
    vnc.stop();
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fflush(stdout);
    if (getenv("MVPLAT_X86_STATE")) x86DumpState(m);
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
