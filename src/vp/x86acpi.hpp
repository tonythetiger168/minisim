// x86acpi.hpp - the ACPI tables of mvplat's x86-64 PC (ACPI 6.5): RSDP,
// XSDT, FADT, FACS, a DSDT, MADT, HPET and MCFG, built as one blob of tables
// with the pointers between them kept as offsets, so the same tables either
// go into memory at a fixed place (when mvplat boots a kernel itself) or are
// handed to firmware with "etc/table-loader" commands that tell it how to
// place them (x86fwcfg.hpp).
//
// The DSDT is AML written by a small encoder here (ACPI 6.5, chapter 20):
// the PCI root bridge with its resources and interrupt routing (_PRT: INTA
// of device d on I/O APIC input 16 + (d % 4), INTB on the next, ...), and \_S5.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace vp {
namespace x86 {

// AML encoding.
struct Aml {
    using B = std::vector<uint8_t>;
    static B cat(std::initializer_list<B> parts) {
        B o;
        for (auto& p : parts) o.insert(o.end(), p.begin(), p.end());
        return o;
    }
    // PkgLength (20.2.4) in front of `body`
    static B pkg(const B& body) {
        const size_t n = body.size();
        B o;
        if (n + 1 <= 63) o.push_back((uint8_t)(n + 1));
        else {
            unsigned k = 2;
            while (n + k >= (1u << (4 + 8 * (k - 1)))) k++;
            const size_t len = n + k;
            o.push_back((uint8_t)((k - 1) << 6 | (len & 0xf)));
            for (unsigned i = 1; i < k; i++) o.push_back((uint8_t)(len >> (4 + 8 * (i - 1))));
        }
        o.insert(o.end(), body.begin(), body.end());
        return o;
    }
    // A name: segments of 4 (padded with '_'), "\" for the root.
    static B name(const std::string& s) {
        B o;
        size_t i = 0;
        if (!s.empty() && s[0] == '\\') { o.push_back('\\'); i = 1; }
        std::vector<std::string> segs;
        while (i < s.size()) {
            size_t j = s.find('.', i);
            if (j == std::string::npos) j = s.size();
            std::string g = s.substr(i, j - i);
            g.resize(4, '_');
            segs.push_back(g);
            i = j + 1;
        }
        if (segs.size() == 2) o.push_back(0x2e);
        else if (segs.size() > 2) { o.push_back(0x2f); o.push_back((uint8_t)segs.size()); }
        else if (segs.empty()) o.push_back(0);
        for (auto& g : segs) o.insert(o.end(), g.begin(), g.end());
        return o;
    }
    static B num(uint64_t v) {
        if (v == 0) return {0x00};
        if (v == 1) return {0x01};
        B o;
        unsigned n;
        if (v <= 0xff) { o.push_back(0x0a); n = 1; }
        else if (v <= 0xffff) { o.push_back(0x0b); n = 2; }
        else if (v <= 0xffffffffull) { o.push_back(0x0c); n = 4; }
        else { o.push_back(0x0e); n = 8; }
        for (unsigned i = 0; i < n; i++) o.push_back((uint8_t)(v >> 8 * i));
        return o;
    }
    static B str(const std::string& s) { B o{0x0d}; o.insert(o.end(), s.begin(), s.end()); o.push_back(0); return o; }
    // EISAID("PNP0A08"): the compressed form, as a DWord
    static B eisa(const char* s) {
        const uint16_t m = (uint16_t)((s[0] - '@') << 10 | (s[1] - '@') << 5 | (s[2] - '@'));
        const uint16_t p = (uint16_t)strtoul(s + 3, nullptr, 16);
        return {0x0c, (uint8_t)(m >> 8), (uint8_t)m, (uint8_t)(p >> 8), (uint8_t)p};
    }
    static B nameObj(const std::string& n, const B& v) { return cat({{0x08}, name(n), v}); }
    static B scope(const std::string& n, const B& body) { return cat({{0x10}, pkg(cat({name(n), body}))}); }
    static B device(const std::string& n, const B& body) { return cat({{0x5b, 0x82}, pkg(cat({name(n), body}))}); }
    static B package(const std::vector<B>& el) {
        B body{(uint8_t)el.size()};
        for (auto& e : el) body.insert(body.end(), e.begin(), e.end());
        return cat({{0x12}, pkg(body)});
    }
    // Buffer with resource descriptors and the end tag
    static B resources(const B& descs) {
        B data = descs;
        data.push_back(0x79);
        data.push_back(0x00);
        return cat({{0x11}, pkg(cat({num(data.size()), data}))});
    }
    // Resource descriptors (6.4)
    static void le(B& o, uint64_t v, unsigned n) { for (unsigned i = 0; i < n; i++) o.push_back((uint8_t)(v >> 8 * i)); }
    static B wordRes(uint8_t rtype, uint8_t tflags, uint16_t min, uint16_t max) {
        B o{0x88, 0x0d, 0x00, rtype, 0x0c, tflags};
        le(o, 0, 2); le(o, min, 2); le(o, max, 2); le(o, 0, 2); le(o, (uint32_t)max - min + 1, 2);
        return o;
    }
    static B io(uint16_t port, uint8_t len) {
        B o{0x47, 0x01};
        le(o, port, 2); le(o, port, 2); o.push_back(1); o.push_back(len);
        return o;
    }
    static B dwordMem(uint32_t min, uint32_t max, bool cacheable) {
        B o{0x87, 0x17, 0x00, 0x00, 0x0c, (uint8_t)(cacheable ? 0x03 : 0x01)};
        le(o, 0, 4); le(o, min, 4); le(o, max, 4); le(o, 0, 4); le(o, (uint64_t)max - min + 1, 4);
        return o;
    }
    static B irq(unsigned n) { return {0x22, (uint8_t)(1u << n), (uint8_t)((1u << n) >> 8)}; }
    static B mem32(uint32_t base, uint32_t len) {
        B o{0x86, 0x09, 0x00, 0x01};
        le(o, base, 4); le(o, len, 4);
        return o;
    }
    static B qwordMem(uint64_t min, uint64_t max) {
        B o{0x8a, 0x2b, 0x00, 0x00, 0x0c, 0x03};
        le(o, 0, 8); le(o, min, 8); le(o, max, 8); le(o, 0, 8); le(o, max - min + 1, 8);
        return o;
    }
};

struct AcpiConfig {
    struct Cpu { unsigned uid, apicId; };
    std::vector<Cpu> cpus;
    std::vector<unsigned> levelIrqs;  // ISA interrupts that are level, active high (virtio-mmio)
    bool pci = true;
    uint64_t mmio32Base = 0x80000000, mmio32End = 0xe0000000;  // [base, end)
    uint64_t mmio64Base = 0, mmio64End = 0;
};

// The tables: one blob ("etc/acpi/tables") and the RSDP ("etc/acpi/rsdp"),
// with the pointer fields holding offsets into the tables blob.
struct AcpiTables {
    std::vector<uint8_t> tables, rsdp;
    struct Ptr { bool inRsdp; uint32_t off; uint8_t size; };
    struct Sum { bool inRsdp; uint32_t start, len; };  // checksum byte: start + 9 (tables), 8 / 32 (RSDP)
    std::vector<Ptr> ptrs;
    std::vector<Sum> sums;

    // Copies with the pointers made absolute and the checksums set.
    void place(uint64_t tablesAt, std::vector<uint8_t>& t, std::vector<uint8_t>& r) const {
        t = tables;
        r = rsdp;
        for (auto& p : ptrs) {
            uint8_t* f = (p.inRsdp ? r.data() : t.data()) + p.off;
            uint64_t v = 0;
            memcpy(&v, f, p.size);
            v += tablesAt;
            memcpy(f, &v, p.size);
        }
        for (auto& s : sums) checksum(s.inRsdp ? r : t, s);
    }
    static void checksum(std::vector<uint8_t>& b, const Sum& s, unsigned at) {
        b[at] = 0;
        uint8_t x = 0;
        for (uint32_t i = 0; i < s.len; i++) x = (uint8_t)(x + b[s.start + i]);
        b[at] = (uint8_t)-x;
    }
    static unsigned sumAt(const Sum& s) { return s.inRsdp ? (s.len == 20 ? 8 : 32) : s.start + 9; }
    static void checksum(std::vector<uint8_t>& b, const Sum& s) { checksum(b, s, sumAt(s)); }

    // "etc/table-loader": ALLOCATE both, ADD_POINTER, ADD_CHECKSUM (128-byte commands)
    std::vector<uint8_t> loader() const {
        std::vector<uint8_t> o;
        auto cmd = [&](uint32_t c) { o.resize(o.size() + 128, 0); memcpy(&o[o.size() - 128], &c, 4); return o.size() - 124; };
        auto nm = [&](size_t at, bool r) { strncpy((char*)&o[at], r ? "etc/acpi/rsdp" : "etc/acpi/tables", 55); };
        size_t a = cmd(1); nm(a, false); { uint32_t al = 64; memcpy(&o[a + 56], &al, 4); o[a + 60] = 1; }  // HIGH
        a = cmd(1); nm(a, true); { uint32_t al = 16; memcpy(&o[a + 56], &al, 4); o[a + 60] = 2; }        // FSEG
        for (auto& p : ptrs) {
            a = cmd(2);
            nm(a, p.inRsdp);
            nm(a + 56, false);
            memcpy(&o[a + 112], &p.off, 4);
            o[a + 116] = p.size;
        }
        for (auto& s : sums) {
            a = cmd(3);
            nm(a, s.inRsdp);
            const uint32_t at = sumAt(s);
            memcpy(&o[a + 56], &at, 4);
            memcpy(&o[a + 60], &s.start, 4);
            memcpy(&o[a + 64], &s.len, 4);
        }
        return o;
    }
};

inline AcpiTables buildAcpi(const AcpiConfig& cf) {
    AcpiTables T;
    std::vector<uint8_t>& t = T.tables;
    auto put = [&](size_t off, uint64_t v, unsigned n) { memcpy(&t[off], &v, n); };
    auto table = [&](const char* sig, uint32_t len, uint8_t rev, size_t align = 16) {
        size_t off = (t.size() + align - 1) & ~(align - 1);
        t.resize(off + len, 0);
        memcpy(&t[off], sig, 4);
        put(off + 4, len, 4);
        t[off + 8] = rev;
        memcpy(&t[off + 10], "MVPLAT", 6);
        memcpy(&t[off + 16], "MVPLATPC", 8);
        put(off + 24, 1, 4);
        memcpy(&t[off + 28], "MVPL", 4);
        put(off + 32, 1, 4);
        T.sums.push_back({false, (uint32_t)off, len});
        return off;
    };
    auto ptr = [&](size_t field, size_t target, unsigned n) { put(field, target, n); T.ptrs.push_back({false, (uint32_t)field, (uint8_t)n}); };

    // FACS (64 bytes, no checksum, aligned to 64)
    size_t facs = (t.size() + 63) & ~(size_t)63;
    t.resize(facs + 64, 0);
    memcpy(&t[facs], "FACS", 4);
    put(facs + 4, 64, 4);
    t[facs + 32] = 2;  // version

    // DSDT
    using A = Aml;
    A::B root;
    if (cf.pci) {
        A::B crs = A::cat({A::wordRes(2, 0, 0, 0xff), A::io(0xcf8, 8), A::wordRes(1, 3, 0x0000, 0x0cf7),
                           A::wordRes(1, 3, 0x0d00, 0xffff), A::dwordMem(0xa0000, 0xbffff, false),
                           A::dwordMem((uint32_t)cf.mmio32Base, (uint32_t)(cf.mmio32End - 1), false)});
        if (cf.mmio64End > cf.mmio64Base) crs = A::cat({crs, A::qwordMem(cf.mmio64Base, cf.mmio64End - 1)});
        std::vector<A::B> prt;
        for (unsigned d = 1; d < 32; d++)
            for (unsigned pin = 0; pin < 4; pin++)
                prt.push_back(A::package({A::num((uint64_t)d << 16 | 0xffff), A::num(pin), A::num(0), A::num(16 + ((d + pin) & 3))}));
        A::B pci0 = A::cat({A::nameObj("_HID", A::eisa("PNP0A08")), A::nameObj("_CID", A::eisa("PNP0A03")),
                            A::nameObj("_ADR", A::num(0)), A::nameObj("_UID", A::num(0)), A::nameObj("_SEG", A::num(0)),
                            A::nameObj("_BBN", A::num(0)), A::nameObj("_CRS", A::resources(crs)),
                            A::nameObj("_PRT", A::package(prt))});
        // the legacy devices behind the LPC bridge
        auto dev = [&](const char* n, const char* hid, const A::B& res, uint64_t uid = 0) {
            A::B body = A::cat({A::nameObj("_HID", A::eisa(hid)), A::nameObj("_CRS", A::resources(res))});
            if (uid) body = A::cat({body, A::nameObj("_UID", A::num(uid))});
            return A::device(n, body);
        };
        A::B lpc = A::cat({A::nameObj("_ADR", A::num(0x001f0000)),
                           dev("KBD", "PNP0303", A::cat({A::io(0x60, 1), A::io(0x64, 1), A::irq(1)})),
                           dev("MOU", "PNP0F13", A::irq(12)),
                           dev("RTC", "PNP0B00", A::cat({A::io(0x70, 2), A::irq(8)})),
                           dev("COM1", "PNP0501", A::cat({A::io(0x3f8, 8), A::irq(4)}), 1)});
        pci0 = A::cat({pci0, A::device("LPCB", lpc)});
        A::B hpetDev = A::cat({A::nameObj("_HID", A::eisa("PNP0103")), A::nameObj("_UID", A::num(0)),
                               A::nameObj("_CRS", A::resources(A::mem32(0xfed00000, 0x400)))});
        root = A::scope("\\_SB", A::cat({A::device("PCI0", pci0), A::device("HPET", hpetDev)}));
    }
    root = A::cat({root, A::nameObj("\\_S5", A::package({A::num(0), A::num(0), A::num(0), A::num(0)}))});
    size_t dsdt = table("DSDT", (uint32_t)(36 + root.size()), 2);
    memcpy(&t[dsdt + 36], root.data(), root.size());

    // FADT (revision 6, 276 bytes)
    size_t fadt = table("FACP", 276, 6);
    ptr(fadt + 36, facs, 4);     // FIRMWARE_CTRL
    ptr(fadt + 40, dsdt, 4);     // DSDT
    put(fadt + 46, 9, 2);        // SCI_INT
    put(fadt + 56, 0x600, 4);    // PM1a_EVT_BLK
    put(fadt + 64, 0x604, 4);    // PM1a_CNT_BLK
    put(fadt + 76, 0x608, 4);    // PM_TMR_BLK
    t[fadt + 88] = 4; t[fadt + 89] = 2; t[fadt + 91] = 4;  // their lengths
    put(fadt + 96, 101, 2);      // P_LVL2_LAT > 100: no C2
    put(fadt + 98, 1001, 2);     // P_LVL3_LAT > 1000: no C3
    t[fadt + 108] = 0x32;        // CENTURY: CMOS register 0x32
    put(fadt + 109, 1u << 0 | 1u << 1, 2);  // IAPC_BOOT_ARCH: legacy devices, 8042
    put(fadt + 112, 1u << 0 | 1u << 2 | 1u << 4 | 1u << 5 | 1u << 8 | 1u << 10, 4);  // WBINVD, C1, power and sleep buttons as control methods, 32-bit timer, RESET_REG_SUP
    t[fadt + 116] = 1; t[fadt + 117] = 8; t[fadt + 119] = 1; put(fadt + 120, 0xcf9, 8);  // RESET_REG: I/O 0xcf9
    t[fadt + 128] = 6;           // RESET_VALUE
    put(fadt + 131, 6, 1);       // minor version
    ptr(fadt + 132, facs, 8);    // X_FIRMWARE_CTRL
    ptr(fadt + 140, dsdt, 8);    // X_DSDT
    auto gas = [&](size_t o, unsigned bits, uint64_t a) { t[o] = 1; t[o + 1] = (uint8_t)bits; t[o + 3] = bits == 32 ? 3 : 2; put(o + 4, a, 8); };
    gas(fadt + 148, 32, 0x600);
    gas(fadt + 172, 16, 0x604);
    gas(fadt + 208, 32, 0x608);

    // MADT
    std::vector<uint8_t> m;
    auto mput = [&](uint64_t v, unsigned n) { for (unsigned i = 0; i < n; i++) m.push_back((uint8_t)(v >> 8 * i)); };
    for (auto& c : cf.cpus) {
        if (c.apicId < 255) { mput(0, 1); mput(8, 1); mput(c.uid, 1); mput(c.apicId, 1); mput(1, 4); }
        else { mput(9, 1); mput(16, 1); mput(0, 2); mput(c.apicId, 4); mput(1, 4); mput(c.uid, 4); }
    }
    mput(1, 1); mput(12, 1); mput(0, 1); mput(0, 1); mput(0xfec00000, 4); mput(0, 4);  // I/O APIC
    mput(2, 1); mput(10, 1); mput(0, 1); mput(0, 1); mput(2, 4); mput(0, 2);           // IRQ0 -> GSI 2
    mput(2, 1); mput(10, 1); mput(0, 1); mput(9, 1); mput(9, 4); mput(0x0d, 2);        // SCI: level, active high
    for (unsigned irq : cf.levelIrqs) { mput(2, 1); mput(10, 1); mput(0, 1); mput(irq, 1); mput(irq, 4); mput(0x0d, 2); }
    mput(4, 1); mput(6, 1); mput(0xff, 1); mput(0, 2); mput(1, 1);                    // LINT1 is NMI
    size_t madt = table("APIC", (uint32_t)(44 + m.size()), 5);
    put(madt + 36, 0xfee00000, 4);
    put(madt + 40, 1, 4);  // PCAT_COMPAT
    memcpy(&t[madt + 44], m.data(), m.size());

    // HPET
    size_t hpet = table("HPET", 56, 1);
    put(hpet + 36, 0x0000a201, 4);  // as the capabilities register: 3 comparators, 64-bit, legacy replacement capable
    t[hpet + 40] = 0; t[hpet + 41] = 64; put(hpet + 44, 0xfed00000, 8);
    put(hpet + 53, 0x80, 2);

    std::vector<size_t> list = {fadt, madt, hpet};
    if (cf.pci) {  // MCFG: segment 0, buses 0..255 at 0xe0000000
        size_t mcfg = table("MCFG", 60, 1);
        put(mcfg + 44, 0xe0000000, 8);
        t[mcfg + 54] = 0; t[mcfg + 55] = 0xff;
        list.push_back(mcfg);
    }
    size_t xsdt = table("XSDT", (uint32_t)(36 + 8 * list.size()), 1);
    for (size_t i = 0; i < list.size(); i++) ptr(xsdt + 36 + 8 * i, list[i], 8);

    // RSDP (revision 2)
    T.rsdp.assign(36, 0);
    memcpy(&T.rsdp[0], "RSD PTR ", 8);
    memcpy(&T.rsdp[9], "MVPLAT", 6);
    T.rsdp[15] = 2;
    const uint32_t len = 36;
    memcpy(&T.rsdp[20], &len, 4);
    memcpy(&T.rsdp[24], &xsdt, 8);
    T.ptrs.push_back({true, 24, 8});
    T.sums.push_back({true, 0, 20});
    T.sums.push_back({true, 0, 36});
    return T;
}

}  // namespace x86
}  // namespace vp
