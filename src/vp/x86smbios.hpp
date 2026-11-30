// x86smbios.hpp - the SMBIOS tables of the x86-64 PC (DMTF DSP0134, SMBIOS
// 3.x), handed to firmware through fw_cfg as "etc/smbios/smbios-tables" and
// "etc/smbios/smbios-anchor" (a 64-bit "_SM3_" entry point whose address the
// firmware fills in). Operating systems read them for the machine's name,
// its processors and its memory (Windows, Linux's DMI, dmidecode).
//
// Structures: 0 firmware, 1 system, 3 chassis, 4 a processor per socket
// (one core and thread each, as the ACPI tables list them), 16 the memory
// array, 17 a memory device for each RAM range, 19 its mapped addresses,
// 32 boot status, 127 the end.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace vp {
namespace x86 {

struct SmbiosInfo {
    std::string vendor = "minisim", product = "mvplat x86-64 PC", version = "1.0";
    std::string firmwareVendor = "minisim", firmwareVersion = "mvplat", firmwareDate = "11/30/2026";
    std::string cpuName = "MvplatX86CPU";
    uint32_t cpuid1Eax = 0, cpuid1Edx = 0;
    unsigned cpus = 1, mhz = 1000;
    struct Range { uint64_t base, size; };
    std::vector<Range> ram;
    uint8_t uuid[16] = {};
};

struct SmbiosTables {
    std::vector<uint8_t> tables, anchor;
};

inline SmbiosTables buildSmbios(const SmbiosInfo& in) {
    std::vector<uint8_t> t;
    uint16_t handle = 0;
    // one structure: the formatted part (type, length, handle, fields) then
    // its strings, each ended by 0, and one more 0 (two when there are none)
    struct S {
        std::vector<uint8_t> f;
        std::vector<std::string> strs;
        void b(uint8_t v) { f.push_back(v); }
        void w(uint16_t v) { b((uint8_t)v); b((uint8_t)(v >> 8)); }
        void d(uint32_t v) { w((uint16_t)v); w((uint16_t)(v >> 16)); }
        void q(uint64_t v) { d((uint32_t)v); d((uint32_t)(v >> 32)); }
        void s(const std::string& v) {  // a string field: its number, 0 for none
            if (v.empty()) { b(0); return; }
            strs.push_back(v);
            b((uint8_t)strs.size());
        }
    };
    auto start = [&](uint8_t type) {
        S s;
        s.b(type);
        s.b(0);  // the length, set at the end
        s.w(handle++);
        return s;
    };
    auto end = [&](S& s) {
        s.f[1] = (uint8_t)s.f.size();
        t.insert(t.end(), s.f.begin(), s.f.end());
        for (auto& v : s.strs) { t.insert(t.end(), v.begin(), v.end()); t.push_back(0); }
        if (s.strs.empty()) t.push_back(0);
        t.push_back(0);
    };

    {  // type 0: firmware information
        S s = start(0);
        s.s(in.firmwareVendor);
        s.s(in.firmwareVersion);
        s.w(0xe800);  // starting segment (legacy; as for a 64 KiB image)
        s.s(in.firmwareDate);
        s.b(0);       // ROM size: in the extended field
        s.q(1ull << 3);   // characteristics: not supported (bit 3)
        s.b(0x01);    // extension 1: ACPI
        s.b(0x0c);    // extension 2: targeted content distribution, UEFI
        s.b(1); s.b(0);  // release 1.0
        s.b(0xff); s.b(0xff);  // no embedded controller
        s.w(0);       // extended ROM size
        end(s);
    }
    {  // type 1: system
        S s = start(1);
        s.s(in.vendor);
        s.s(in.product);
        s.s(in.version);
        s.s("");      // serial number
        for (uint8_t v : in.uuid) s.b(v);
        s.b(6);       // wake-up: power switch
        s.s("");      // SKU
        s.s("");      // family
        end(s);
    }
    {  // type 3: chassis
        S s = start(3);
        s.s(in.vendor);
        s.b(1);       // other
        s.s(in.version);
        s.s("");
        s.s("");
        s.b(3); s.b(3); s.b(3); s.b(2);  // boot-up, power supply, thermal: safe; security: unknown
        s.d(0);       // OEM
        s.b(0); s.b(0);  // height, power cords: unspecified
        s.b(0); s.b(3);  // no contained elements
        s.s("");      // SKU
        end(s);
    }
    for (unsigned i = 0; i < in.cpus; i++) {  // type 4: a processor
        S s = start(4);
        s.s("CPU " + std::to_string(i));
        s.b(3);       // central processor
        s.b(0xfe);    // family: see the family 2 field
        s.s(in.vendor);
        s.d(in.cpuid1Eax);
        s.d(in.cpuid1Edx);
        s.s(in.cpuName);
        s.b(0);       // voltage: unknown
        s.w(0);       // external clock: unknown
        s.w((uint16_t)in.mhz);
        s.w((uint16_t)in.mhz);
        s.b(0x41);    // socket populated, processor enabled
        s.b(1);       // upgrade: other
        s.w(0xffff); s.w(0xffff); s.w(0xffff);  // no caches given
        s.s(""); s.s(""); s.s("");  // serial, asset tag, part number
        s.b(1); s.b(1); s.b(1);  // cores, enabled cores, threads
        s.w(0x04);    // characteristics: 64-bit capable
        s.w(0x01);    // family 2: other
        s.w(1); s.w(1); s.w(1);  // core count 2, enabled 2, thread count 2
        end(s);
    }
    uint64_t total = 0;
    for (auto& r : in.ram) total += r.size;
    const uint16_t array = handle;
    {  // type 16: the memory array
        S s = start(16);
        s.b(3);       // system board
        s.b(3);       // system memory
        s.b(6);       // no error correction
        const uint64_t kib = total >> 10;
        s.d(kib >= 0x80000000ull ? 0x80000000u : (uint32_t)kib);
        s.w(0xfffe);  // no error information
        s.w((uint16_t)in.ram.size());
        s.q(kib >= 0x80000000ull ? total : 0);
        end(s);
    }
    for (size_t i = 0; i < in.ram.size(); i++) {
        const auto& r = in.ram[i];
        {  // type 17: a memory device
            S s = start(17);
            s.w(array);
            s.w(0xfffe);
            s.w(0xffff); s.w(0xffff);  // widths unknown
            const uint64_t mib = r.size >> 20;
            s.w(mib < 0x7fff ? (uint16_t)mib : 0x7fff);
            s.b(9);       // form factor: DIMM
            s.b(0);       // not in a set
            s.s("DIMM " + std::to_string(i));
            s.s("");
            s.b(7);       // type: RAM
            s.w(0x0004);  // type detail: unknown
            s.w(0);       // speed unknown
            s.s(in.vendor);
            s.s(""); s.s(""); s.s("");
            s.b(0);       // attributes
            s.d(mib < 0x7fff ? 0 : (uint32_t)mib);
            s.w(0);
            end(s);
        }
        {  // type 19: where the array's memory is mapped
            S s = start(19);
            const uint64_t lo = r.base >> 10, hi = (r.base + r.size) / 1024 - 1;
            const bool ext = hi >= 0xffffffffull;
            s.d(ext ? 0xffffffffu : (uint32_t)lo);
            s.d(ext ? 0xffffffffu : (uint32_t)hi);
            s.w(array);
            s.b(1);
            s.q(ext ? r.base : 0);
            s.q(ext ? r.base + r.size - 1 : 0);
            end(s);
        }
    }
    {  // type 32: boot status
        S s = start(32);
        for (int i = 0; i < 6; i++) s.b(0);
        s.b(0);       // no errors
        end(s);
    }
    {  // type 127: the end
        S s = start(127);
        end(s);
    }

    // the SMBIOS 3.0 entry point: "_SM3_", checksum, length 24, version 3.0,
    // docrev 0, revision 1, reserved, the tables' maximum size, their
    // address (64-bit; the firmware sets it)
    std::vector<uint8_t> a(24, 0);
    memcpy(a.data(), "_SM3_", 5);
    a[6] = 24;
    a[7] = 3; a[8] = 0; a[9] = 0; a[10] = 1;
    const uint32_t size = (uint32_t)t.size();
    memcpy(&a[12], &size, 4);
    uint8_t sum = 0;
    for (uint8_t v : a) sum += v;
    a[5] = (uint8_t)-sum;
    return {t, a};
}

}  // namespace x86
}  // namespace vp
