// mvplat_xnu.inc - starting a Darwin kernel (XNU, Apple's open-source
// kernel) on mvplat's x86-64 PC without Apple's boot loader: -kernel FILE
// with a 64-bit x86-64 Mach-O executable (kernel.development and the like,
// built from github.com/apple-oss-distributions/xnu). Part of mvplat.cpp.
//
// What the boot loader hands the kernel, as XNU's public headers describe
// it (pexpert/pexpert/i386/boot.h, efi.h, device_tree.h):
//   - the segments at their physical addresses (virtual minus the kernel
//     base 0xffffff8000000000), entered at the LC_UNIXTHREAD rip in 32-bit
//     protected mode without paging, flat segments, EAX = the boot_args;
//   - boot_args version 2: the command line, an EFI memory map, the
//     flattened device tree, the kernel's range, the EFI system table;
//   - a device tree with /chosen (64 bytes of random-seed) and /efi/platform;
//   - an EFI system table whose configuration table points at the ACPI
//     RSDP, and a runtime services table whose services all answer
//     EFI_UNSUPPORTED (there is no firmware behind them).
// The kernel alone has no drivers (those are kexts, mostly not open), so
// how far it gets is the probe's result; its kprintf output goes to COM1.

// A 64-bit x86-64 Mach-O executable (MH_MAGIC_64, CPU_TYPE_X86_64, MH_EXECUTE).
bool xnuKernelFile(const uint8_t* h, size_t n) {
    if (n < 32) return false;
    uint32_t magic, cpu, type;
    memcpy(&magic, h, 4);
    memcpy(&cpu, h + 4, 4);
    memcpy(&type, h + 12, 4);
    return magic == 0xfeedfacf && cpu == 0x01000007 && type == 2;
}

namespace xnu {

constexpr uint64_t KERNEL_BASE = 0xffffff8000000000ull;

#pragma pack(push, 4)
struct VideoV1 { uint32_t baseAddr, display, rowBytes, width, height, depth; };
struct Video {
    uint32_t display, rowBytes, width, height, depth;
    uint8_t rotate, resvByte[3];
    uint32_t resv[6];
    uint64_t baseAddr;
};
#pragma pack(pop)
struct BootArgs {
    uint16_t revision, version;
    uint8_t efiMode, debugMode;
    uint16_t flags;
    char commandLine[1024];
    uint32_t memoryMap, memoryMapSize, memoryMapDescriptorSize, memoryMapDescriptorVersion;
    VideoV1 videoV1;
    uint32_t deviceTreeP, deviceTreeLength;
    uint32_t kaddr, ksize;
    uint32_t efiRuntimeServicesPageStart, efiRuntimeServicesPageCount;
    uint64_t efiRuntimeServicesVirtualPageStart;
    uint32_t efiSystemTable, kslide;
    uint32_t performanceDataStart, performanceDataSize;
    uint32_t keyStoreDataStart, keyStoreDataSize;
    uint64_t bootMemStart, bootMemSize, physicalMemorySize, fsbFrequency, pciConfigSpaceBaseAddress;
    uint32_t pciConfigSpaceStartBusNumber, pciConfigSpaceEndBusNumber;
    uint32_t csrActiveConfig, csrCapabilities, bootSmcPlimit;
    uint16_t bootProgressMeterStart, bootProgressMeterEnd;
    Video video;
    uint32_t apfsDataStart, apfsDataSize;
    uint64_t kcHdrsVaddr;
    uint64_t arvRootHashStart, arvRootHashSize, arvManifestStart, arvManifestSize;
    uint64_t bsArvRootHashStart, bsArvRootHashSize, bsArvManifestStart, bsArvManifestSize;
    uint32_t reserved4[692];
};
static_assert(sizeof(BootArgs) == 4096, "boot_args is one page");
static_assert(offsetof(BootArgs, video) == 1192, "boot_args layout");

struct MemRange { uint32_t type, pad; uint64_t physStart, virtStart, pages, attr; };
static_assert(sizeof(MemRange) == 40, "EfiMemoryRange");
enum : uint32_t { LoaderData = 2, RuntimeCode = 5, RuntimeData = 6, Conventional = 7, AcpiReclaim = 9, Reserved = 0 };
constexpr uint64_t ATTR_WB = 8, ATTR_RUNTIME = 1ull << 63;

inline uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xffffffff;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

// the flattened device tree: a node is its property count, child count,
// properties (a 32-byte name, a length, the value padded to 4 bytes) and
// then its children
struct DtNode {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> props;
    std::vector<DtNode> kids;
    DtNode& prop(const std::string& n, const std::string& v) { props.push_back({n, std::vector<uint8_t>(v.begin(), v.end())}); props.back().second.push_back(0); return *this; }
    DtNode& prop64(const std::string& n, uint64_t v) { std::vector<uint8_t> b(8); memcpy(b.data(), &v, 8); props.push_back({n, b}); return *this; }
    void flatten(std::vector<uint8_t>& out) const {
        auto u32 = [&](uint32_t v) { const size_t at = out.size(); out.resize(at + 4); memcpy(&out[at], &v, 4); };
        u32((uint32_t)props.size());
        u32((uint32_t)kids.size());
        for (auto& p : props) {
            char name[32] = {};
            strncpy(name, p.first.c_str(), 31);
            out.insert(out.end(), name, name + 32);
            u32((uint32_t)p.second.size());
            out.insert(out.end(), p.second.begin(), p.second.end());
            while (out.size() % 4) out.push_back(0);
        }
        for (auto& k : kids) k.flatten(out);
    }
};

}  // namespace xnu

// Load the kernel, build what the boot loader would leave, and set the
// first processor at the entry point.
void xnuBoot(X86Board& b, const Options& o, const std::vector<uint8_t>& f, uint64_t rsdp, const std::string& path) {
    using namespace x86;
    using namespace xnu;
    x86::Machine& m = b.m;
    Cpu& c0 = *m.cpus[0];
    auto rd32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= f.size()) memcpy(&v, &f[at], 4); return v; };
    auto rd64 = [&](size_t at) { uint64_t v = 0; if (at + 8 <= f.size()) memcpy(&v, &f[at], 8); return v; };
    const uint32_t ncmds = rd32(16), sizeofcmds = rd32(20);
    if (32 + (uint64_t)sizeofcmds > f.size()) throw std::runtime_error(path + ": truncated Mach-O load commands");
    uint64_t kaddr = UINT64_MAX, kend = 0, entry = 0;
    size_t at = 32;
    for (uint32_t i = 0; i < ncmds; i++) {
        const uint32_t cmd = rd32(at), len = rd32(at + 4);
        if (len < 8 || at + len > 32 + (uint64_t)sizeofcmds) throw std::runtime_error(path + ": bad Mach-O load command");
        if (cmd == 0x19) {  // LC_SEGMENT_64
            const uint64_t va = rd64(at + 24), vsz = rd64(at + 32), off = rd64(at + 40), fsz = rd64(at + 48);
            if (vsz && va >= KERNEL_BASE) {
                const uint64_t pa = va - KERNEL_BASE;
                if (pa + vsz > b.ramLow) throw std::runtime_error(path + ": a segment ends at " + std::to_string((pa + vsz) >> 20) + " MiB, past the low RAM");
                if (off + fsz > f.size()) throw std::runtime_error(path + ": a segment runs past the end of the file");
                if (fsz) pokeX86(m, pa, &f[off], (size_t)std::min(fsz, vsz));
                kaddr = std::min(kaddr, pa);
                kend = std::max(kend, pa + vsz);
            }
        } else if (cmd == 0x5) {  // LC_UNIXTHREAD: x86_THREAD_STATE64, rip is register 16
            if (rd32(at + 8) == 4) entry = rd64(at + 16 + 16 * 8);
        }
        at += len;
    }
    if (kaddr == UINT64_MAX || !entry) throw std::runtime_error(path + ": no kernel segments or no LC_UNIXTHREAD entry");
    const uint64_t entryPa = entry >= KERNEL_BASE ? entry - KERNEL_BASE : entry;

    // after the kernel: boot_args, the memory map, the device tree (the
    // boot loader's data), then a runtime-services data page and code page
    const uint64_t A = (kend + 0xfff) & ~0xfffull;
    const uint64_t mapAt = A + 0x1000, dtAt = A + 0x2000, R = A + 0x6000, RC = R + 0x1000, top = RC + 0x1000;
    if (top > b.ramLow) throw std::runtime_error("the kernel does not fit in the low RAM");

    // the runtime code: every service returns EFI_UNSUPPORTED
    const uint8_t stub[] = {0x48, 0xb8, 3, 0, 0, 0, 0, 0, 0, 0x80, 0xc3};  // mov rax, 0x8000000000000003; ret
    pokeX86(m, RC, stub, sizeof stub);
    // the runtime data: system table at R, runtime services at R+0x100,
    // configuration table at R+0x200, the vendor name at R+0x300
    std::vector<uint8_t> rt(0x400, 0);
    auto put32 = [&](size_t o2, uint32_t v) { memcpy(&rt[o2], &v, 4); };
    auto put64 = [&](size_t o2, uint64_t v) { memcpy(&rt[o2], &v, 8); };
    put64(0x100, 0x56524553544e5552ull);  // "RUNTSERV"
    put32(0x108, 0x0002001f);
    put32(0x10c, 24 + 11 * 8);
    for (unsigned i = 0; i < 11; i++) put64(0x118 + 8 * i, KERNEL_BASE + RC);
    put32(0x110, crc32(&rt[0x100], 24 + 11 * 8));
    const uint8_t acpi20[16] = {0x71, 0xe8, 0x68, 0x88, 0xf1, 0xe4, 0xd3, 0x11, 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81};
    memcpy(&rt[0x200], acpi20, 16);
    put64(0x210, rsdp);
    const char* vendor = "mvplat";
    for (unsigned i = 0; vendor[i]; i++) rt[0x300 + 2 * i] = (uint8_t)vendor[i];
    put64(0x00, 0x5453595320494249ull);   // "IBI SYST"
    put32(0x08, 0x0002001f);              // UEFI 2.31
    put32(0x0c, 120);
    put64(0x18, KERNEL_BASE + R + 0x300);  // FirmwareVendor
    put32(0x20, 1);
    put64(0x58, KERNEL_BASE + R + 0x100);  // RuntimeServices
    put64(0x68, 1);                        // NumberOfTableEntries
    put64(0x70, R + 0x200);                // ConfigurationTable
    put32(0x10, crc32(&rt[0], 120));
    pokeX86(m, R, rt.data(), rt.size());

    // the memory map
    std::vector<MemRange> mm;
    auto range = [&](uint32_t type, uint64_t a, uint64_t end, uint64_t attr = ATTR_WB, uint64_t virt = 0) {
        if (end > a) mm.push_back({type, 0, a, virt, (end - a) >> 12, attr});
    };
    range(Conventional, 0, 0x9f000);
    range(Reserved, 0x9f000, 0xe0000, 0);
    range(AcpiReclaim, 0xe0000, 0x100000);
    range(Conventional, 0x100000, kaddr);
    range(LoaderData, kaddr, R);
    range(RuntimeData, R, RC, ATTR_WB | ATTR_RUNTIME, KERNEL_BASE + R);
    range(RuntimeCode, RC, top, ATTR_WB | ATTR_RUNTIME, KERNEL_BASE + RC);
    range(Conventional, top, b.ramLow);
    if (b.ramHigh) range(Conventional, 4ull << 30, (4ull << 30) + b.ramHigh);
    if (mm.size() * sizeof(MemRange) > 0x1000) throw std::runtime_error("the memory map is too long");
    pokeX86(m, mapAt, mm.data(), mm.size() * sizeof(MemRange));

    // the device tree
    const uint64_t hz = 1000000000000ull / m.cyclePs_;
    DtNode root;
    root.prop("name", "device-tree").prop("compatible", "mvplat,x86-64-pc").prop("model", "mvplat x86-64 PC");
    DtNode chosen;
    chosen.prop("name", "chosen");
    {   // the boot loader's entropy (the kernel panics without 64 bytes of
        // it); fixed, so that runs repeat
        std::vector<uint8_t> seed(64);
        uint64_t x = 0x6d76706c61742121ull;
        for (size_t i = 0; i < seed.size(); i += 8) {
            x += 0x9e3779b97f4a7c15ull;
            uint64_t z = x;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
            z ^= z >> 31;
            memcpy(&seed[i], &z, 8);
        }
        chosen.props.push_back({"random-seed", seed});
    }
    DtNode efi;
    efi.prop("name", "efi").prop("firmware-vendor", "mvplat").prop("firmware-abi", "EFI64");
    DtNode plat;
    plat.prop("name", "platform").prop64("FSBFrequency", hz);
    efi.kids.push_back(plat);
    root.kids.push_back(chosen);
    root.kids.push_back(efi);
    std::vector<uint8_t> dt;
    root.flatten(dt);
    if (dt.size() > R - dtAt) throw std::runtime_error("the device tree is too large");
    pokeX86(m, dtAt, dt.data(), dt.size());

    // boot_args
    BootArgs ba;
    memset(&ba, 0, sizeof ba);
    ba.revision = 0;
    ba.version = 2;
    ba.efiMode = 64;
    const std::string cmd = o.haveAppend ? o.append : "-v serial=3 debug=0x8 keepsyms=1";
    if (cmd.size() >= sizeof ba.commandLine) throw std::runtime_error("-append: the command line is too long (1023 bytes at most)");
    memcpy(ba.commandLine, cmd.c_str(), cmd.size() + 1);
    ba.memoryMap = (uint32_t)mapAt;
    ba.memoryMapSize = (uint32_t)(mm.size() * sizeof(MemRange));
    ba.memoryMapDescriptorSize = sizeof(MemRange);
    ba.memoryMapDescriptorVersion = 1;
    ba.deviceTreeP = (uint32_t)dtAt;
    ba.deviceTreeLength = (uint32_t)dt.size();
    ba.kaddr = (uint32_t)kaddr;
    ba.ksize = (uint32_t)(top - kaddr);
    ba.efiRuntimeServicesPageStart = (uint32_t)(R >> 12);
    ba.efiRuntimeServicesPageCount = (uint32_t)((top - R) >> 12);
    ba.efiRuntimeServicesVirtualPageStart = (KERNEL_BASE + R) >> 12;
    ba.efiSystemTable = (uint32_t)R;
    ba.bootMemStart = A;
    ba.bootMemSize = R - A;
    ba.physicalMemorySize = b.ramLow + b.ramHigh;
    ba.fsbFrequency = hz;
    ba.pciConfigSpaceBaseAddress = PciHost::ECAM;
    ba.pciConfigSpaceStartBusNumber = 0;
    ba.pciConfigSpaceEndBusNumber = (uint32_t)(PciHost::ECAM_SIZE >> 20) - 1;
    pokeX86(m, A, &ba, sizeof ba);

    // 32-bit protected mode, no paging: a GDT with flat code (0x08) and
    // data (0x10) at 0x6000
    const uint64_t gdt[3] = {0, 0x00cf9a000000ffffull, 0x00cf92000000ffffull};
    pokeX86(m, 0x6000, gdt, sizeof gdt);
    c0.gdtBase = 0x6000;
    c0.gdtLim = sizeof gdt - 1;
    c0.idtBase = 0;
    c0.idtLim = 0;
    c0.cr0 = CR0_PE | CR0_ET | CR0_NE;
    c0.cr3 = 0;
    c0.cr4 = 0;
    c0.efer = 0;
    c0.sg[CS] = x86::Machine::segFromDesc(0x08, gdt[1]);
    for (unsigned s : {ES, SS, DS, FS, GS}) c0.sg[s] = x86::Machine::segFromDesc(0x10, gdt[2]);
    c0.cpl = 0;
    c0.fl = 2;
    c0.waitSipi = false;
    c0.flushTlb();
    c0.rip = entryPa;
    c0.r[0] = A;
    if (!m.quiet) {
        char buf[200];
        snprintf(buf, sizeof buf, "mvplat: Mach-O kernel at 0x%llx..0x%llx, entry 0x%llx, boot_args at 0x%llx\n",
                 (unsigned long long)kaddr, (unsigned long long)kend, (unsigned long long)entryPa, (unsigned long long)A);
        std::cerr << buf;
    }
}
