// virtio.hpp - virtio devices over MMIO (OASIS Virtual I/O Device (VIRTIO)
// Version 1.2: 4.2 "Virtio Over MMIO", 2.7 "Split Virtqueues", 5.2 "Block
// Device"), the interface Linux and U-Boot drive on QEMU's virt board.
//
// The register file is the version 2 (non-legacy) layout. Requests are served
// at once, when the driver writes QueueNotify: the descriptors are read from
// guest memory, the request is done, the used ring is written and the
// interrupt raised before the store that notified retires. A virtual
// platform's point is the software, and an instant disk keeps a run
// deterministic: the same instructions, the same cycle counts, every time.
//
//   virtio-blk  a disk backed by an image file (raw). Writes go to a private
//               copy unless the platform says "write": true.
//   virtio-net  an Ethernet interface: a built-in gateway that answers ARP and
//               ping, or Unix datagram sockets to another platform.
//   virtio-console  a console port (Linux's hvc0).
//   virtio-rng  random bytes, the same every run for a seed (Linux's hw_random).
//   virtio-gpu  a 2D display (5.7): one scanout the guest draws into; the
//               last frame can be written to a picture file.
#pragma once

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "vp/bus.hpp"
#include "vp/gfxstream.hpp"

namespace vp {

// socket(2) with close-on-exec (and non-blocking), also where the type
// flags SOCK_CLOEXEC / SOCK_NONBLOCK do not exist (macOS)
inline int socketCloexec(int domain, int type, bool nonblock) {
#if defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
    return ::socket(domain, type | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0), 0);
#else
    const int fd = ::socket(domain, type, 0);
    if (fd >= 0) {
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        if (nonblock) ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
    return fd;
#endif
}


class VirtioMmio : public Device {
public:
    unsigned irq = 0;

    Acc read(uint64_t off, unsigned n, uint64_t& v, const Who& w) override {
        if (!w.serial) return Acc::Pending;
        v = 0;
        if (off >= 0x100) {
            uint64_t t = 0;
            for (unsigned i = 0; i < n; i++) t |= (uint64_t)configByte(off - 0x100 + i) << (8 * i);
            v = t;
            return Acc::Ok;
        }
        if (n != 4) return Acc::Fault;  // registers are 32-bit (4.2.2)
        const Queue& q = queues_[sel_ < queues_.size() ? sel_ : 0];
        bool qok = sel_ < queues_.size();
        switch (off) {
            case 0x000: v = 0x74726976; break;  // "virt"
            case 0x004: v = 2; break;           // version 2: not legacy
            case 0x008: v = deviceId(); break;
            case 0x00c: v = 0x4d56504c; break;  // vendor "LPVM"
            case 0x010: v = featSel_ < 2 ? (uint32_t)(features() >> (32 * featSel_)) : 0; break;
            case 0x034: v = qok ? QMAX : 0; break;
            case 0x044: v = qok && q.ready; break;
            case 0x060: v = intStatus_; break;
            case 0x070: v = status_; break;
            case 0x0fc: v = configGen_; break;
            default: v = 0; break;
        }
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned n, uint64_t v, const Who& w) override {
        if (!w.serial) return Acc::Pending;
        if (off >= 0x100) {
            for (unsigned i = 0; i < n; i++) configWrite(off - 0x100 + i, (uint8_t)(v >> (8 * i)));
            return Acc::Ok;
        }
        if (n != 4) return Acc::Fault;
        uint32_t x = (uint32_t)v;
        Queue* q = sel_ < queues_.size() ? &queues_[sel_] : nullptr;
        switch (off) {
            case 0x014: featSel_ = x; break;
            case 0x020: if (drvSel_ < 2) driverFeat_ = (driverFeat_ & ~(0xffffffffull << (32 * drvSel_))) | ((uint64_t)x << (32 * drvSel_)); break;
            case 0x024: drvSel_ = x; break;
            case 0x030: sel_ = x; break;
            case 0x038: if (q) q->num = x; break;
            case 0x044: if (q) { q->ready = x & 1; if (q->ready) q->lastAvail = 0; } break;
            case 0x050: if (x < queues_.size() && usable(x)) notify(x); break;
            case 0x064: intStatus_ &= ~x; update(); break;
            case 0x070:
                if (x == 0) reset();
                else status_ = x;
                break;
            case 0x080: if (q) q->desc = (q->desc & ~0xffffffffull) | x; break;
            case 0x084: if (q) q->desc = (q->desc & 0xffffffffull) | (uint64_t)x << 32; break;
            case 0x090: if (q) q->avail = (q->avail & ~0xffffffffull) | x; break;
            case 0x094: if (q) q->avail = (q->avail & 0xffffffffull) | (uint64_t)x << 32; break;
            case 0x0a0: if (q) q->used = (q->used & ~0xffffffffull) | x; break;
            case 0x0a4: if (q) q->used = (q->used & 0xffffffffull) | (uint64_t)x << 32; break;
            default: break;
        }
        return Acc::Ok;
    }
    void start() override { update(); }
    void save(Writer& w) const override {
        w.u32(status_); w.u32(intStatus_); w.u32(sel_); w.u32(featSel_); w.u32(drvSel_); w.u32(configGen_);
        w.u64(driverFeat_);
        w.u64(queues_.size());
        for (auto& q : queues_) {
            w.u32(q.num); w.u32(q.ready); w.u32(q.lastAvail);
            w.u64(q.desc); w.u64(q.avail); w.u64(q.used);
        }
        saveDevice(w);
    }
    void load(Reader& r) override {
        status_ = r.u32(); intStatus_ = r.u32(); sel_ = r.u32(); featSel_ = r.u32(); drvSel_ = r.u32();
        configGen_ = r.u32();
        driverFeat_ = r.u64();
        if (r.u64() != queues_.size()) throw std::runtime_error("the checkpoint has another virtio queue count");
        for (auto& q : queues_) {
            q.num = r.u32(); q.ready = r.u32(); q.lastAvail = (uint16_t)r.u32();
            q.desc = r.u64(); q.avail = r.u64(); q.used = r.u64();
        }
        loadDevice(r);
        update();
    }
    uint64_t requests() const { return requests_; }
    uint32_t deviceIdPublic() const { return deviceId(); }
    // Shared memory regions (2.10): the length of region `id` (0: there is
    // none), and where the transport placed it in host memory (nullptr while
    // the driver has not placed it). Only the PCI transport offers them.
    virtual uint64_t shmLen(unsigned /*id*/) const { return 0; }
    std::function<uint8_t*()> shmHost;
    unsigned queueCount() const { return (unsigned)queues_.size(); }

protected:
    static constexpr uint32_t QMAX = 256;
    static constexpr uint64_t F_VERSION_1 = 1ull << 32;

    // One chain of descriptors: what the driver gave, in order.
    struct Buf { uint64_t addr; uint32_t len; bool write; };

    explicit VirtioMmio(unsigned nqueues) : queues_(nqueues) { size = 0x200; }
    virtual uint32_t deviceId() const = 0;
    virtual uint64_t features() const = 0;
    virtual uint8_t configByte(uint64_t) const { return 0; }
    virtual void configWrite(uint64_t, uint8_t) {}
    // Serve one request; returns the bytes written into the driver's buffers.
    virtual uint32_t request(unsigned queue, const std::vector<Buf>& chain) = 0;
    // The driver notified queue `qi`. By default every chain it made
    // available is served now, through request(); a device that keeps
    // buffers for later (a network device's receive queue) overrides this
    // and uses pop/push/kick itself.
    virtual void notify(unsigned qi) {
        uint16_t head;
        std::vector<Buf> chain;
        while (pop(qi, head, chain)) {
            uint32_t written = request(qi, chain);
            if (status_ & 0x40) return;
            push(qi, head, written);
        }
        kick(qi);
    }
    virtual void saveDevice(Writer&) const {}
    virtual void loadDevice(Reader&) {}
    virtual void resetDevice() {}
    // DEVICE_NEEDS_RESET: a bad chain stopped the device.
    bool broken() const { return status_ & 0x40; }

    // Guest memory, through the platform (plain memory directly).
    bool readMem(uint64_t a, void* dst, uint64_t n) {
        if (uint8_t* p = this->p->memSpan(a, n, false)) { memcpy(dst, p, n); return true; }
        uint8_t* d = static_cast<uint8_t*>(dst);
        for (uint64_t i = 0; i < n; i++) if (!this->p->masterRead(a + i, d[i], this)) return false;
        return true;
    }
    bool writeMem(uint64_t a, const void* src, uint64_t n) {
        if (uint8_t* p = this->p->memSpan(a, n, true)) { memcpy(p, src, n); return true; }
        const uint8_t* s = static_cast<const uint8_t*>(src);
        for (uint64_t i = 0; i < n; i++) if (!this->p->masterWrite(a + i, s[i], this)) return false;
        return true;
    }
    template <class T> T rd(uint64_t a) { T v{}; readMem(a, &v, sizeof v); return v; }
    template <class T> void wr(uint64_t a, T v) { writeMem(a, &v, sizeof v); }

    // Is queue `qi` set up, with a size that is a power of 2 (2.7)?
    bool usable(unsigned qi) const {
        const Queue& q = queues_[qi];
        return q.ready && q.num && q.num <= QMAX && !(q.num & (q.num - 1)) && !(status_ & 0x40);
    }
    // The next chain the driver made available on queue `qi`, if any. A bad
    // chain sets DEVICE_NEEDS_RESET and gives none.
    bool pop(unsigned qi, uint16_t& head, std::vector<Buf>& chain) {
        if (!usable(qi)) return false;
        Queue& q = queues_[qi];
        if (q.lastAvail == rd<uint16_t>(q.avail + 2)) return false;
        head = rd<uint16_t>(q.avail + 4 + 2ull * (q.lastAvail % q.num));
        chain.clear();
        uint16_t i = head;
        for (unsigned hops = 0;; hops++) {
            if (i >= q.num || hops >= q.num) { needsReset(); return false; }
            uint64_t d = q.desc + 16ull * i;
            uint64_t addr = rd<uint64_t>(d);
            uint32_t len = rd<uint32_t>(d + 8);
            uint16_t flags = rd<uint16_t>(d + 12), next = rd<uint16_t>(d + 14);
            if (flags & 4) { needsReset(); return false; }  // INDIRECT: not offered
            chain.push_back({addr, len, (flags & 2) != 0});
            if (!(flags & 1)) break;
            i = next;
        }
        q.lastAvail++;
        return true;
    }
    // Give a chain back through the used ring, with the bytes written into it.
    void push(unsigned qi, uint16_t head, uint32_t written) {
        Queue& q = queues_[qi];
        uint16_t usedIdx = rd<uint16_t>(q.used + 2);
        uint64_t e = q.used + 4 + 8ull * (usedIdx % q.num);
        wr<uint32_t>(e, head);
        wr<uint32_t>(e + 4, written);
        wr<uint16_t>(q.used + 2, (uint16_t)(usedIdx + 1));  // after the element (2.7.8.2)
        q.pushed = true;
        requests_++;
    }
    // Interrupt for what push() gave back, unless the driver asked for none
    // (VIRTQ_AVAIL_F_NO_INTERRUPT).
    void kick(unsigned qi) {
        Queue& q = queues_[qi];
        if (!q.pushed) return;
        q.pushed = false;
        if (!(rd<uint16_t>(q.avail) & 1)) { intStatus_ |= 1; update(); }
    }
    // Copy `n` bytes into a chain's writable buffers, in order.
    uint32_t fill(const std::vector<Buf>& chain, const uint8_t* src, uint32_t n) {
        uint32_t done = 0;
        for (const Buf& b : chain) {
            if (!b.write || done == n) continue;
            uint32_t k = std::min(b.len, n - done);
            if (!writeMem(b.addr, src + done, k)) break;
            done += k;
        }
        return done;
    }
    // Gather a chain's readable buffers.
    std::vector<uint8_t> gather(const std::vector<Buf>& chain) {
        std::vector<uint8_t> out;
        for (const Buf& b : chain) {
            if (b.write) continue;
            size_t o = out.size();
            out.resize(o + b.len);
            if (!readMem(b.addr, out.data() + o, b.len)) { out.resize(o); break; }
        }
        return out;
    }

    // A device that has gone wrong (a bad descriptor) says so, as 2.1.2 asks,
    // and waits for a reset.
    void needsReset() {
        status_ |= 0x40;  // DEVICE_NEEDS_RESET
        intStatus_ |= 2;  // configuration change
        configGen_++;
        update();
    }

private:
    struct Queue {
        uint32_t num = 0, ready = 0;
        uint16_t lastAvail = 0;
        uint64_t desc = 0, avail = 0, used = 0;
        bool pushed = false;
    };

    void reset() {
        status_ = 0; intStatus_ = 0; sel_ = 0; featSel_ = 0; drvSel_ = 0; driverFeat_ = 0;
        for (auto& q : queues_) q = Queue{};
        resetDevice();
        update();
    }
    void update() {
        if (irq && p) p->setIrq(irq, intStatus_ != 0);
    }

    std::vector<Queue> queues_;
    uint32_t status_ = 0, intStatus_ = 0, sel_ = 0, featSel_ = 0, drvSel_ = 0, configGen_ = 0;
    uint64_t driverFeat_ = 0;
    uint64_t requests_ = 0;
};

// virtio-blk (5.2): one request queue; capacity in 512-byte sectors.
class VirtioBlk : public VirtioMmio {
public:
    VirtioBlk() : VirtioMmio(1) { type = "virtio-blk"; }
    ~VirtioBlk() override {
        if (img_) munmap(img_, mapped_);
    }
    // Map the image: shared (writes reach the file) or private (writes stay in
    // the run; no swap is reserved for them, so an image larger than the
    // host's memory maps too, as Android's 16 GiB disks do). A size that is not a whole number of sectors is cut down.
    void open(const std::string& path, bool writeBack, bool readOnly) {
        int fd = ::open(path.c_str(), writeBack && !readOnly ? O_RDWR : O_RDONLY);
        if (fd < 0) throw std::runtime_error("cannot open the disk image " + path);
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size < 512) {
            ::close(fd);
            throw std::runtime_error("the disk image " + path + " is smaller than one sector");
        }
        bytes_ = (uint64_t)st.st_size & ~511ull;
        mapped_ = (size_t)st.st_size;
        void* m = mmap(nullptr, mapped_, PROT_READ | PROT_WRITE, writeBack && !readOnly ? MAP_SHARED : MAP_PRIVATE | MAP_NORESERVE, fd, 0);
        ::close(fd);
        if (m == MAP_FAILED) throw std::runtime_error("cannot map the disk image " + path);
        img_ = static_cast<uint8_t*>(m);
        ro_ = readOnly;
        path_ = path;
    }
    uint64_t capacity() const { return bytes_ / 512; }
    bool readOnly() const { return ro_; }

protected:
    uint32_t deviceId() const override { return 2; }
    uint64_t features() const override {
        return F_VERSION_1 | (1ull << 9) /* FLUSH */ | (ro_ ? 1ull << 5 : 0) /* RO */;
    }
    uint8_t configByte(uint64_t off) const override {
        // capacity (le64) at 0; the rest (size_max, seg_max, geometry, ...)
        // belongs to features that are not offered and reads 0.
        uint64_t cap = capacity();
        if (off < 8) return (uint8_t)(cap >> (8 * off));
        if (off >= 20 && off < 24) return (uint8_t)(512u >> (8 * (off - 20)));  // blk_size (BLK_SIZE not offered)
        return 0;
    }
    uint32_t request(unsigned, const std::vector<Buf>& c) override {
        enum : uint32_t { IN = 0, OUT = 1, FLUSH = 4, GET_ID = 8 };
        enum : uint8_t { OK = 0, IOERR = 1, UNSUPP = 2 };
        // header (16 bytes, readable) ... status (1 byte, writable, last)
        if (c.size() < 2 || c.front().write || c.front().len < 16 || !c.back().write || c.back().len < 1) {
            needsReset();
            return 0;
        }
        uint32_t typ = rd<uint32_t>(c.front().addr);
        uint64_t sector = rd<uint64_t>(c.front().addr + 8);
        uint8_t st = OK;
        uint32_t written = 0;
        uint64_t pos = sector * 512;
        for (size_t i = 1; i + 1 < c.size() && st == OK; i++) {
            const Buf& b = c[i];
            if (typ == IN || typ == OUT) {
                if (b.write != (typ == IN) || pos + b.len > bytes_ || pos + b.len < pos) { st = IOERR; break; }
                if (typ == IN) {
                    if (!writeMem(b.addr, img_ + pos, b.len)) st = IOERR;
                    else written += b.len;
                } else if (ro_) {
                    st = IOERR;
                } else if (!readMem(b.addr, img_ + pos, b.len)) {
                    st = IOERR;
                }
                pos += b.len;
            } else if (typ == GET_ID) {
                char id[20] = {};
                strncpy(id, "mvplat-virtio-blk", sizeof id);
                uint32_t k = std::min<uint32_t>(b.len, sizeof id);
                if (!b.write || !writeMem(b.addr, id, k)) st = IOERR;
                else written += k;
            }
        }
        if (typ == FLUSH) {
            if (!ro_ && msync(img_, mapped_, MS_SYNC) != 0) st = IOERR;
        } else if (typ != IN && typ != OUT && typ != GET_ID) {
            st = UNSUPP;
        }
        wr<uint8_t>(c.back().addr, st);
        return written + 1;
    }
    // The whole image goes into a checkpoint, so a restored run sees the disk
    // as it was.
    void saveDevice(Writer& w) const override {
        w.u64(bytes_);
        w.bytes(img_, bytes_);
    }
    void loadDevice(Reader& r) override {
        if (r.u64() != bytes_) throw std::runtime_error("the checkpoint has a disk of another size");
        r.read(img_, bytes_);
    }

private:
    uint8_t* img_ = nullptr;
    uint64_t bytes_ = 0;
    size_t mapped_ = 0;
    bool ro_ = false;
    std::string path_;
};


// virtio-net (5.1): queue 0 receives, queue 1 transmits; the MAC address is
// in the configuration space. What the guest sends goes to a back end:
//   user   a built-in gateway at 10.0.2.2 (MAC 52:54:00:12:35:02) that
//          answers ARP and ICMP echo, so a guest can bring its interface up
//          and ping, with nothing on the host (deterministic);
//   dgram  Unix datagram sockets, one frame per datagram: bind LOCAL, send
//          to REMOTE, so two platforms (or a program on the host) share a
//          link. Frames that arrive are taken between quanta.
// Every frame both ways can also go to a pcap file.
class VirtioNet : public VirtioMmio {
public:
    VirtioNet() : VirtioMmio(2) { type = "virtio-net"; }
    ~VirtioNet() override {
        if (fd_ >= 0) { ::close(fd_); ::unlink(local_.c_str()); }
        if (pcap_) fclose(pcap_);
    }
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

    void useDgram(const std::string& local, const std::string& remote) {
        if (local.size() >= sizeof(sockaddr_un{}.sun_path) || remote.size() >= sizeof(sockaddr_un{}.sun_path))
            throw std::runtime_error("virtio-net: a socket path is too long");
        fd_ = socketCloexec(AF_UNIX, SOCK_DGRAM, true);
        if (fd_ < 0) throw std::runtime_error("virtio-net: cannot make a socket");
        ::unlink(local.c_str());
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        memcpy(a.sun_path, local.c_str(), local.size());
        if (::bind(fd_, (sockaddr*)&a, sizeof a) != 0) throw std::runtime_error("virtio-net: cannot bind " + local);
        local_ = local;
        remote_ = remote;
    }
    void capture(const std::string& path) {
        pcap_ = fopen(path.c_str(), "wb");
        if (!pcap_) throw std::runtime_error("cannot write " + path);
        // pcap global header: version 2.4, LINKTYPE_ETHERNET, microseconds
        uint32_t h[6] = {0xa1b2c3d4, 0x00040002, 0, 0, 65535, 1};
        fwrite(h, 4, 6, pcap_);
    }
    bool dgram() const { return fd_ >= 0; }
    uint64_t sent() const { return sent_; }
    uint64_t received() const { return received_; }

    bool live() const override { return fd_ >= 0; }
    uint64_t nextEventPs(uint64_t now) const override {
        // Look at the socket every 100 us of simulated time.
        return fd_ >= 0 ? now + 100000000ull : UINT64_MAX;
    }
    void advance(uint64_t now) override {
        now_ = now;
        if (fd_ < 0) return;
        uint8_t b[65536];
        for (;;) {
            ssize_t n = ::recv(fd_, b, sizeof b, 0);
            if (n <= 0) break;
            if (n >= 14) incoming(std::vector<uint8_t>(b, b + n));
        }
        deliver();
    }
    bool checkpointable() const override { return fd_ < 0; }

protected:
    static constexpr uint32_t HDR = 12;  // struct virtio_net_hdr with VERSION_1
    uint32_t deviceId() const override { return 1; }
    uint64_t features() const override { return F_VERSION_1 | (1ull << 5) /* MAC */ | (1ull << 16) /* STATUS */; }
    uint8_t configByte(uint64_t off) const override {
        if (off < 6) return mac[off];
        if (off == 6) return 1;  // status: VIRTIO_NET_S_LINK_UP
        return 0;
    }
    uint32_t request(unsigned, const std::vector<Buf>&) override { return 0; }
    void notify(unsigned qi) override {
        if (qi == 1) {
            uint16_t head;
            std::vector<Buf> chain;
            while (pop(1, head, chain)) {
                std::vector<uint8_t> pkt = gather(chain);
                push(1, head, 0);
                if (pkt.size() > HDR) send(std::vector<uint8_t>(pkt.begin() + HDR, pkt.end()));
            }
            kick(1);
        }
        deliver();
    }
    void resetDevice() override { rx_.clear(); }
    void saveDevice(Writer& w) const override {
        w.u64(rx_.size());
        for (auto& f : rx_) w.str(std::string(f.begin(), f.end()));
    }
    void loadDevice(Reader& r) override {
        rx_.clear();
        for (uint64_t n = r.u64(); n; n--) {
            std::string f = r.str();
            rx_.emplace_back(f.begin(), f.end());
        }
    }

private:
    void record(const std::vector<uint8_t>& f) {
        if (!pcap_) return;
        uint64_t us = now_ / 1000000;
        uint32_t h[4] = {(uint32_t)(us / 1000000), (uint32_t)(us % 1000000), (uint32_t)f.size(), (uint32_t)f.size()};
        fwrite(h, 4, 4, pcap_);
        fwrite(f.data(), 1, f.size(), pcap_);
        fflush(pcap_);
    }
    void incoming(std::vector<uint8_t> f) {
        record(f);
        if (rx_.size() < 1024) rx_.push_back(std::move(f));
    }
    // Frames waiting for the guest go into its receive buffers while there are
    // some; the rest wait for the driver to add more (it notifies queue 0).
    void deliver() {
        uint16_t head;
        std::vector<Buf> chain;
        while (!rx_.empty() && pop(0, head, chain)) {
            std::vector<uint8_t> b(HDR, 0);
            b[10] = 1;  // num_buffers
            b.insert(b.end(), rx_.front().begin(), rx_.front().end());
            rx_.pop_front();
            push(0, head, fill(chain, b.data(), (uint32_t)b.size()));
            received_++;
        }
        kick(0);
    }
    void send(std::vector<uint8_t> f) {
        record(f);
        sent_++;
        if (fd_ >= 0) {
            sockaddr_un a{};
            a.sun_family = AF_UNIX;
            memcpy(a.sun_path, remote_.c_str(), remote_.size());
            ::sendto(fd_, f.data(), f.size(), 0, (sockaddr*)&a, sizeof a);  // a lost frame is a lost frame
            return;
        }
        gateway(f);
    }

    // The user back end's gateway: ARP for its address, and ICMP echo.
    static constexpr uint8_t GW_MAC[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x02};
    static constexpr uint8_t GW_IP[4] = {10, 0, 2, 2};
    static uint16_t csum(const uint8_t* p, size_t n) {
        uint32_t s = 0;
        for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)p[i] << 8 | p[i + 1];
        if (n & 1) s += (uint32_t)p[n - 1] << 8;
        while (s >> 16) s = (s & 0xffff) + (s >> 16);
        return (uint16_t)~s;
    }
    void gateway(const std::vector<uint8_t>& f) {
        if (f.size() < 14) return;
        uint16_t et = (uint16_t)(f[12] << 8 | f[13]);
        if (et == 0x0806 && f.size() >= 42 && f[20] == 0 && f[21] == 1 && !memcmp(&f[38], GW_IP, 4)) {
            std::vector<uint8_t> r(42);
            memcpy(&r[0], &f[6], 6);       // to the asker
            memcpy(&r[6], GW_MAC, 6);
            r[12] = 0x08; r[13] = 0x06;
            memcpy(&r[14], &f[14], 6);     // htype, ptype, hlen, plen
            r[20] = 0; r[21] = 2;          // reply
            memcpy(&r[22], GW_MAC, 6);
            memcpy(&r[28], GW_IP, 4);
            memcpy(&r[32], &f[22], 10);    // the asker's MAC and IP
            incoming(std::move(r));
            return;
        }
        if (et != 0x0800 || f.size() < 34) return;
        unsigned ihl = (f[14] & 15) * 4;
        size_t tot = (size_t)(f[16] << 8 | f[17]);
        if (ihl < 20 || 14 + tot > f.size() || tot < ihl + 8) return;
        if (f[23] != 1 || memcmp(&f[30], GW_IP, 4)) return;  // ICMP to the gateway
        size_t ic = 14 + ihl;
        if (f[ic] != 8) return;                                 // echo request
        std::vector<uint8_t> r(f.begin(), f.begin() + 14 + tot);
        memcpy(&r[0], &f[6], 6);
        memcpy(&r[6], GW_MAC, 6);
        memcpy(&r[26], &f[30], 4);  // source: the gateway
        memcpy(&r[30], &f[26], 4);  // destination: the asker
        r[22] = 64;                 // TTL
        r[24] = r[25] = 0;
        uint16_t c = csum(&r[14], ihl);
        r[24] = (uint8_t)(c >> 8); r[25] = (uint8_t)c;
        r[ic] = 0;                  // echo reply
        r[ic + 2] = r[ic + 3] = 0;
        c = csum(&r[ic], tot - ihl);
        r[ic + 2] = (uint8_t)(c >> 8); r[ic + 3] = (uint8_t)c;
        incoming(std::move(r));
    }

    std::deque<std::vector<uint8_t>> rx_;
    int fd_ = -1;
    std::string local_, remote_;
    FILE* pcap_ = nullptr;
    uint64_t now_ = 0, sent_ = 0, received_ = 0;
};


// virtio-console (5.3): one port, queue 0 receives, queue 1 transmits; no
// multiport, no size. What the guest writes goes to the platform's console
// output (Linux: console=hvc0). `held` is what it receives: like a person
// at a terminal, the device types it once the guest has printed something
// and then been quiet for 100 ms of simulated time (a prompt waiting), since
// characters that arrive while a system is still starting are lost to it.
// `rx` goes to the driver as soon as it has buffers for it.
class VirtioConsole : public VirtioMmio {
public:
    VirtioConsole() : VirtioMmio(2) { type = "virtio-console"; }
    ~VirtioConsole() override {
        if (outFd_ >= 0 && outFd_ != sockFd_) ::close(outFd_);
        if (sockFd_ >= 0) ::close(sockFd_);
    }
    std::deque<uint8_t> rx, held;
    uint64_t transmitted() const { return tx_; }

    // Where the guest's output goes: the run's output (the default), nowhere
    // ("none"), or a file.
    void outputTo(const std::string& where) {
        if (where == "none") { outFd_ = -1; return; }
        outFd_ = ::open(where.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (outFd_ < 0) throw std::runtime_error("'" + name + "': cannot write '" + where + "': " + strerror(errno));
    }
    // A Unix stream socket another program listens on: the guest's output is
    // sent to it and what it sends is the guest's input, whenever it comes
    // (read between quanta: a run is not the same twice). A host side for
    // the guest's services (Android's emulated HALs talk to their host over
    // console ports).
    void connectTo(const std::string& path) {
        sockFd_ = socketCloexec(AF_UNIX, SOCK_STREAM, false);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        if (sockFd_ < 0 || path.size() >= sizeof a.sun_path) throw std::runtime_error("'" + name + "': bad socket path '" + path + "'");
        memcpy(a.sun_path, path.c_str(), path.size());
        if (::connect(sockFd_, (sockaddr*)&a, sizeof a) != 0)
            throw std::runtime_error("'" + name + "': cannot connect to '" + path + "': " + strerror(errno));
        ::fcntl(sockFd_, F_SETFL, ::fcntl(sockFd_, F_GETFL) | O_NONBLOCK);
        outFd_ = sockFd_;
    }

    bool live() const override { return !held.empty() || sockFd_ >= 0; }
    uint64_t nextEventPs(uint64_t now) const override {
        if (held.empty() || !tx_) return held.empty() ? UINT64_MAX : now + IDLE_PS;
        return std::max(now + 1, lastTxPs_ + IDLE_PS);
    }
    void advance(uint64_t now) override {
        now_ = now;
        if (!held.empty() && tx_ && now >= lastTxPs_ + IDLE_PS) {
            rx.insert(rx.end(), held.begin(), held.end());
            held.clear();
            deliver();
        }
        if (sockFd_ >= 0) {
            uint8_t b[4096];
            bool got = false;
            for (;;) {
                ssize_t k = ::read(sockFd_, b, sizeof b);
                if (k > 0) { rx.insert(rx.end(), b, b + k); got = true; continue; }
                if (k == 0) { ::close(sockFd_); if (outFd_ == sockFd_) outFd_ = -1; sockFd_ = -1; }
                break;
            }
            if (got) deliver();
        }
    }

protected:
    uint32_t deviceId() const override { return 3; }
    uint64_t features() const override { return F_VERSION_1; }
    uint32_t request(unsigned, const std::vector<Buf>&) override { return 0; }
    void notify(unsigned qi) override {
        if (qi == 1) {
            uint16_t head;
            std::vector<Buf> chain;
            while (pop(1, head, chain)) {
                std::vector<uint8_t> b = gather(chain);
                push(1, head, 0);
                if (!b.empty()) { emit(b); lastTxPs_ = now_; }
                tx_ += b.size();
            }
            kick(1);
        }
        deliver();
    }
    void saveDevice(Writer& w) const override {
        w.u64(tx_);
        w.u64(lastTxPs_);
        w.str(std::string(rx.begin(), rx.end()));
        w.str(std::string(held.begin(), held.end()));
    }
    void loadDevice(Reader& r) override {
        tx_ = r.u64();
        lastTxPs_ = r.u64();
        std::string s = r.str();
        rx.assign(s.begin(), s.end());
        s = r.str();
        held.assign(s.begin(), s.end());
    }

private:
    void emit(const std::vector<uint8_t>& b) {
        if (outFd_ == -2) { p->out(std::string(b.begin(), b.end())); return; }
        if (outFd_ < 0) return;
        if (outFd_ == sockFd_) ::fcntl(sockFd_, F_SETFL, ::fcntl(sockFd_, F_GETFL) & ~O_NONBLOCK);
        for (size_t o = 0; o < b.size();) {
            ssize_t k = ::write(outFd_, b.data() + o, b.size() - o);
            if (k <= 0) break;
            o += (size_t)k;
        }
        if (outFd_ == sockFd_) ::fcntl(sockFd_, F_SETFL, ::fcntl(sockFd_, F_GETFL) | O_NONBLOCK);
    }
    void deliver() {
        uint16_t head;
        std::vector<Buf> chain;
        while (!rx.empty() && pop(0, head, chain)) {
            uint32_t room = 0;
            for (const Buf& b : chain) if (b.write) room += b.len;
            std::vector<uint8_t> d;
            while (!rx.empty() && d.size() < room) { d.push_back(rx.front()); rx.pop_front(); }
            push(0, head, fill(chain, d.data(), (uint32_t)d.size()));
        }
        kick(0);
    }
    static constexpr uint64_t IDLE_PS = 100000000000ull;  // 100 ms
    uint64_t tx_ = 0, lastTxPs_ = 0, now_ = 0;
    int outFd_ = -2;   // -2: the run's output; -1: nowhere
    int sockFd_ = -1;
};

// virtio-rng (5.4): one request queue, filled with random bytes. The bytes
// come from a generator seeded by `seed`, so a run is the same every time
// (a guest's entropy pool, a test that logs keys); a different seed gives
// different bytes.
class VirtioRng : public VirtioMmio {
public:
    VirtioRng() : VirtioMmio(1) { type = "virtio-rng"; }
    uint64_t seed = 0x6d76706c6174726eull;

protected:
    uint32_t deviceId() const override { return 4; }
    uint64_t features() const override { return F_VERSION_1; }
    uint32_t request(unsigned, const std::vector<Buf>& chain) override {
        uint32_t room = 0;
        for (const Buf& b : chain) if (b.write) room += b.len;
        room = std::min<uint32_t>(room, 65536);
        std::vector<uint8_t> d(room);
        for (uint32_t i = 0; i < room; i += 8) {
            uint64_t x = next();
            memcpy(d.data() + i, &x, std::min<uint32_t>(8, room - i));
        }
        return fill(chain, d.data(), room);
    }
    void saveDevice(Writer& w) const override { w.u64(state_); }
    void loadDevice(Reader& r) override { state_ = r.u64(); }
    void resetDevice() override {}

private:
    uint64_t next() {  // splitmix64
        uint64_t z = (state_ += 0x9e3779b97f4a7c15ull) ^ seed;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    uint64_t state_ = 0;
};

// virtio-gpu (5.7): a control queue and a cursor queue, one scanout of
// `width` x `height`.
//
// 2D (the default): no capability sets, no blobs. The guest makes resources
// (2D images held by the device), backs them with its own pages, copies
// pages into them (TRANSFER_TO_HOST_2D), shows one on the scanout
// (SET_SCANOUT) and says when a rectangle changed (RESOURCE_FLUSH). Linux's
// virtio_gpu driver (DRM, dumb buffers) works on it, which is what Android's
// minigbm allocator and hardware composer need for software rendering.
//
// 3D (`renderer` = "gfxstream"): the device also offers VIRGL (3D commands),
// RESOURCE_BLOB and CONTEXT_INIT, and passes contexts, 3D resources, command
// buffers, blobs and fences to the gfxstream host renderer (gfxstream.hpp),
// which runs the guest's Vulkan (and, with GLES on, OpenGL ES) on the host:
// on the host's GPU, or on lavapipe without one. Android's own gfxstream
// guest drivers (vulkan.ranchu, libEGL_emulation) talk to it, as on
// Cuttlefish. Host-visible memory, which the guest maps (RESOURCE_MAP_BLOB),
// is shared memory region 1 (5.7.5 "host visible"): the PCI transport puts
// it in a 64-bit BAR inside the host's 64-bit window, and a mapped blob is
// the renderer's own memory, mapped there (mmap of its file descriptor), so
// the guest's CPUs and the renderer share it without copies. A fenced
// command's reply waits for the renderer to reach the fence (5.7.6.7).
// The renderer works on host threads, at host speed, so a 3D run is not
// repeatable instruction for instruction and cannot be checkpointed.
//
// The device keeps the scanout's image; `screen` names a PPM file it is
// written to when the run ends; `frames` names a file prefix the image is
// also written to every `framePs` of simulated time while it changes
// (PREFIX-SSSSSS.ppm, the name holding the simulated time in milliseconds),
// for watching a boot.
class VirtioGpu : public VirtioMmio {
public:
    VirtioGpu() : VirtioMmio(2) { type = "virtio-gpu"; }
    ~VirtioGpu() override {
        for (auto& [id, h] : host_) unmapBlob(h);
    }
    uint32_t width = 720, height = 1280;
    std::string screen;          // PPM written by finish(), if set
    std::string frames;          // prefix of the PPMs written while running
    uint64_t framePs = 1000000000000ull;  // one frame a simulated second
    uint64_t maxBytes = 512ull << 20;  // host memory all 2D resources may use
    // 3D: the renderer ("" for 2D, "gfxstream"), its library ("" for the
    // default search), its flags (gfx::FLAGS_*: Vulkan by default; GLES adds
    // the host OpenGL ES the guest's libEGL_emulation needs), gfxstream
    // feature overrides ("Name:enabled,..."), and the size of the
    // host-visible region.
    std::string renderer, rendererLib, rendererFeatures;
    uint32_t rendererFlags = gfx::FLAGS_USE_VK | gfx::FLAGS_USE_EXTERNAL_BLOB | gfx::FLAGS_USE_SURFACELESS;
    uint64_t shmSize = 1ull << 30;
    bool is3d() const { return !renderer.empty(); }
    uint64_t flushes() const { return flushes_; }
    uint64_t shmLen(unsigned id) const override { return is3d() && id == 1 ? shmSize : 0; }

    // The scanout as RGB, row by row (black while nothing is shown).
    std::vector<uint8_t> rgb() const {
        std::vector<uint8_t> o((size_t)width * height * 3, 0);
        const Res* rp = nullptr;
        auto it = res_.find(scanoutRes_);
        if (it != res_.end()) rp = &it->second;
        else if (host_.count(scanoutRes_)) rp = &hostPix_;
        if (!rp) return o;
        const Res& r = *rp;
        int ri, gi, bi;
        order(r.format, ri, gi, bi);
        for (uint32_t y = 0; y < height; y++) {
            uint32_t sy = sy_ + y;
            if (sy >= r.h || y >= sh_) break;
            for (uint32_t x = 0; x < width && x < sw_; x++) {
                uint32_t sx = sx_ + x;
                if (sx >= r.w) break;
                const uint8_t* px = &r.pix[((size_t)sy * r.w + sx) * 4];
                uint8_t* d = &o[((size_t)y * width + x) * 3];
                d[0] = px[ri]; d[1] = px[gi]; d[2] = px[bi];
            }
        }
        return o;
    }
    void writePpm(const std::string& path) {
        readBack();
        FILE* f = fopen(path.c_str(), "wb");
        if (!f) throw std::runtime_error("cannot write " + path);
        fprintf(f, "P6\n%u %u\n255\n", width, height);
        std::vector<uint8_t> o = rgb();
        fwrite(o.data(), 1, o.size(), f);
        fclose(f);
    }
    void start() override {
        VirtioMmio::start();
        if (is3d()) startRenderer();
    }
    void finish() override {
        if (!screen.empty()) writePpm(screen);
        frame(now_);  // and the last picture, if it is new
    }
    void advance(uint64_t now) override {
        now_ = now;
        if (is3d()) completeFences();
        if (frames.empty() || now < nextFrame_) return;
        nextFrame_ = (now / framePs + 1) * framePs;
        frame(now);
    }
    // While a fenced reply waits for the renderer, time has to go on.
    bool live() const override { return !held_.empty(); }
    bool checkpointable() const override { return !is3d(); }

protected:
    uint32_t deviceId() const override { return 16; }
    uint64_t nextFrame_ = 0, framed_ = 0, now_ = 0;
    void frame(uint64_t now) {
        if (frames.empty() || flushes_ == framed_) return;  // nothing new on the screen
        framed_ = flushes_;
        char n[32];
        snprintf(n, sizeof n, "-%09llu.ppm", (unsigned long long)(now / 1000000000ull));
        writePpm(frames + n);
    }
    // VIRTIO_GPU_F_VIRGL, F_RESOURCE_BLOB, F_CONTEXT_INIT in 3D.
    uint64_t features() const override {
        return F_VERSION_1 | (is3d() ? (1ull << 0) | (1ull << 3) | (1ull << 4) : 0);
    }
    // events_read, events_clear, num_scanouts, num_capsets (5.7.4)
    uint8_t configByte(uint64_t o) const override {
        uint32_t f[4] = {0, 0, 1, (uint32_t)caps_.size()};
        return o < 16 ? (uint8_t)(f[o / 4] >> (8 * (o % 4))) : 0;
    }
    // Every chain is answered at once but a fenced one in 3D, whose reply is
    // held until the renderer reaches its fence (completeFences).
    void notify(unsigned qi) override {
        uint16_t head;
        std::vector<Buf> chain;
        while (pop(qi, head, chain)) {
            bool hold = false;
            Held h;
            uint32_t written = request(qi, chain, &hold, &h);
            if (broken()) return;
            if (hold) { h.qi = qi; h.head = head; h.written = written; held_.push_back(h); continue; }
            push(qi, head, written);
        }
        kick(qi);
    }
    uint32_t request(unsigned qi, const std::vector<Buf>& chain) override { return request(qi, chain, nullptr, nullptr); }
    void saveDevice(Writer& w) const override {
        w.u64(flushes_); w.u32(scanoutRes_); w.u32(sx_); w.u32(sy_); w.u32(sw_); w.u32(sh_);
        w.u64(res_.size());
        for (auto& [id, r] : res_) {
            w.u32(id); w.u32(r.format); w.u32(r.w); w.u32(r.h);
            w.u64(r.backing.size());
            for (auto& b : r.backing) { w.u64(b.first); w.u32(b.second); }
            w.str(std::string(r.pix.begin(), r.pix.end()));
        }
    }
    void loadDevice(Reader& rd) override {
        res_.clear(); used_ = 0;
        flushes_ = rd.u64(); scanoutRes_ = rd.u32(); sx_ = rd.u32(); sy_ = rd.u32(); sw_ = rd.u32(); sh_ = rd.u32();
        for (uint64_t n = rd.u64(); n; n--) {
            uint32_t id = rd.u32();
            Res& r = res_[id];
            r.format = rd.u32(); r.w = rd.u32(); r.h = rd.u32();
            for (uint64_t k = rd.u64(); k; k--) { uint64_t a = rd.u64(); r.backing.push_back({a, rd.u32()}); }
            std::string s = rd.str();
            r.pix.assign(s.begin(), s.end());
            used_ += r.pix.size();
        }
    }
    void resetDevice() override {
        res_.clear(); used_ = 0; scanoutRes_ = 0; sx_ = sy_ = sw_ = sh_ = 0;
        held_.clear();
        if (gx_) {
            for (auto& [id, h] : host_) { unmapBlob(h); gx_->resource_unref(id); }
            for (uint32_t c : ctxs_) gx_->context_destroy(c);
        }
        host_.clear(); ctxs_.clear(); hostDirty_ = false;
    }

private:
    struct Res {
        uint32_t format = 0, w = 0, h = 0;
        std::vector<std::pair<uint64_t, uint32_t>> backing;  // guest address, length
        std::vector<uint8_t> pix;                            // w x h x 4 bytes
    };
    // A resource the renderer holds: a 3D one (format, size) or a blob.
    struct HostRes {
        uint32_t format = 0, w = 0, h = 0;
        bool blob = false;
        uint32_t blobMem = 0;
        uint64_t size = 0;
        std::vector<iovec> iov;           // its guest backing, in host memory
        uint8_t* mapped = nullptr;        // where it is mapped in the region
        uint64_t mappedLen = 0;
        // SET_SCANOUT_BLOB: the scanout's stride and offset in the blob
        uint32_t stride = 0, offset = 0;
    };
    // A reply waiting for its fence.
    struct Held {
        unsigned qi = 0;
        uint16_t head = 0;
        uint32_t written = 0;
        uint32_t ctx = 0;
        uint8_t ring = 0;
        uint64_t fence = 0;
    };
    struct Cap { uint32_t id, maxVer, maxSize; };
    enum : uint32_t {
        OK = 0x1100, OK_DISPLAY_INFO = 0x1101, OK_CAPSET_INFO = 0x1102, OK_CAPSET = 0x1103, OK_MAP_INFO = 0x1106,
        ERR_UNSPEC = 0x1200, ERR_OOM = 0x1201, ERR_SCANOUT = 0x1202, ERR_RES = 0x1203, ERR_CTX = 0x1204,
        ERR_PARAM = 0x1205,
    };
    static constexpr uint32_t MAP_CACHE_CACHED = 0x01;

    static uint32_t u32(const std::vector<uint8_t>& b, size_t o) {
        uint32_t v = 0;
        if (o + 4 <= b.size()) memcpy(&v, &b[o], 4);
        return v;
    }
    static uint64_t u64(const std::vector<uint8_t>& b, size_t o) {
        uint64_t v = 0;
        if (o + 8 <= b.size()) memcpy(&v, &b[o], 8);
        return v;
    }
    static void put32(std::vector<uint8_t>& b, size_t o, uint32_t v) {
        if (b.size() < o + 4) b.resize(o + 4, 0);
        memcpy(&b[o], &v, 4);
    }
    // Byte positions of red, green and blue in a pixel of a format (5.7.6.8:
    // the names give the bytes' order in memory). Virgl's format numbers
    // for these are the same.
    static bool order(uint32_t f, int& r, int& g, int& b) {
        switch (f) {
            case 1: case 2: r = 2; g = 1; b = 0; return true;      // B8G8R8A8, B8G8R8X8
            case 3: case 4: r = 1; g = 2; b = 3; return true;      // A8R8G8B8, X8R8G8B8
            case 67: case 134: r = 0; g = 1; b = 2; return true;   // R8G8B8A8, R8G8B8X8
            case 68: case 121: r = 3; g = 2; b = 1; return true;   // X8B8G8R8, A8B8G8R8
            default: r = 0; g = 1; b = 2; return false;
        }
    }
    // Copy `n` bytes at `off` of a resource's backing pages into dst.
    bool fromBacking(const Res& r, uint64_t off, uint8_t* dst, uint64_t n) {
        for (auto& [a, len] : r.backing) {
            if (!n) break;
            if (off >= len) { off -= len; continue; }
            uint64_t k = std::min<uint64_t>(len - off, n);
            if (!readMem(a + off, dst, k)) return false;
            dst += k; n -= k; off = 0;
        }
        return n == 0;
    }

    uint32_t request(unsigned qi, const std::vector<Buf>& chain, bool* hold, Held* h) {
        std::vector<uint8_t> in = gather(chain);
        if (qi == 1) return 0;  // cursor: no image to draw it on, no reply
        std::vector<uint8_t> out(24, 0);
        uint32_t resp = command(in, out);
        // The reply's header: its type, and the request's fence (5.7.6.7).
        uint32_t flags = in.size() >= 24 ? u32(in, 4) & 3 : 0;
        put32(out, 0, resp);
        put32(out, 4, flags);
        if (flags & 1) for (int i = 8; i < 24; i++) out[i] = in[i];  // fence_id, ctx_id, ring_idx
        if ((flags & 1) && gx_ && hold) {
            // The renderer signals the fence when the work before it is done.
            gfx::Fence f{};
            f.flags = gfx::FENCE_FLAG | ((flags & 2) ? gfx::FENCE_FLAG_RING_IDX : 0);
            f.fence_id = u64(in, 8);
            f.ctx_id = (flags & 2) ? u32(in, 16) : 0;
            f.ring_idx = (flags & 2) ? in[20] : 0;
            if (gx_->create_fence(&f) == 0) {
                *hold = true;
                h->ctx = f.ctx_id; h->ring = f.ring_idx; h->fence = f.fence_id;
            }
        }
        return fill(chain, out.data(), (uint32_t)out.size());
    }

    uint32_t command(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
        if (in.size() < 24) return ERR_UNSPEC;
        const uint32_t type = u32(in, 0);
        const size_t B = 24;  // after the header
        auto rect = [&](size_t o, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) {
            x = u32(in, o); y = u32(in, o + 4); w = u32(in, o + 8); h = u32(in, o + 12);
        };
        if (gx_) {
            uint32_t r = command3d(type, in, out);
            if (r) return r;
        }
        switch (type) {
            case 0x0100: {  // GET_DISPLAY_INFO: 16 pmodes; scanout 0 enabled
                out.assign(24 + 16 * 24, 0);
                put32(out, 24 + 8, width);
                put32(out, 24 + 12, height);
                put32(out, 24 + 16, 1);
                return OK_DISPLAY_INFO;
            }
            case 0x0101: {  // RESOURCE_CREATE_2D
                uint32_t id = u32(in, B), fmt = u32(in, B + 4), w = u32(in, B + 8), h = u32(in, B + 12);
                int a, b, c;
                if (!id || res_.count(id) || host_.count(id)) return ERR_RES;
                if (!order(fmt, a, b, c) || !w || !h || w > 16384 || h > 16384) return ERR_PARAM;
                uint64_t bytes = (uint64_t)w * h * 4;
                if (used_ + bytes > maxBytes) return ERR_OOM;
                Res& r = res_[id];
                r.format = fmt; r.w = w; r.h = h;
                r.pix.assign(bytes, 0);
                used_ += bytes;
                return OK;
            }
            case 0x0102: {  // RESOURCE_UNREF
                auto it = res_.find(u32(in, B));
                if (it == res_.end()) return ERR_RES;
                used_ -= it->second.pix.size();
                if (scanoutRes_ == it->first) scanoutRes_ = 0;
                res_.erase(it);
                return OK;
            }
            case 0x0103: {  // SET_SCANOUT
                uint32_t x, y, w, h;
                rect(B, x, y, w, h);
                uint32_t sid = u32(in, B + 16), id = u32(in, B + 20);
                if (sid != 0) return ERR_SCANOUT;
                if (id == 0) { scanoutRes_ = 0; return OK; }  // display off
                auto it = res_.find(id);
                if (it == res_.end()) return ERR_RES;
                if ((uint64_t)x + w > it->second.w || (uint64_t)y + h > it->second.h) return ERR_PARAM;
                scanoutRes_ = id; sx_ = x; sy_ = y; sw_ = w; sh_ = h;
                return OK;
            }
            case 0x0104: {  // RESOURCE_FLUSH
                if (!res_.count(u32(in, B + 16))) return ERR_RES;
                if (u32(in, B + 16) == scanoutRes_) flushes_++;
                return OK;
            }
            case 0x0105: {  // TRANSFER_TO_HOST_2D: rows of the backing into the image
                uint32_t x, y, w, h;
                rect(B, x, y, w, h);
                uint64_t off = u64(in, B + 16);
                auto it = res_.find(u32(in, B + 24));
                if (it == res_.end()) return ERR_RES;
                Res& r = it->second;
                if ((uint64_t)x + w > r.w || (uint64_t)y + h > r.h) return ERR_PARAM;
                const uint64_t stride = (uint64_t)r.w * 4;
                for (uint32_t row = 0; row < h; row++) {
                    uint8_t* d = &r.pix[(size_t)((y + row) * stride + (uint64_t)x * 4)];
                    if (!fromBacking(r, off + row * stride, d, (uint64_t)w * 4)) return ERR_PARAM;
                }
                return OK;
            }
            case 0x0106: {  // RESOURCE_ATTACH_BACKING
                auto it = res_.find(u32(in, B));
                uint32_t n = u32(in, B + 4);
                if (it == res_.end()) return ERR_RES;
                if (in.size() < B + 8 + 16ull * n) return ERR_PARAM;
                it->second.backing.clear();
                for (uint32_t i = 0; i < n; i++)
                    it->second.backing.push_back({u64(in, B + 8 + 16 * i), u32(in, B + 16 + 16 * i)});
                return OK;
            }
            case 0x0107: {  // RESOURCE_DETACH_BACKING
                auto it = res_.find(u32(in, B));
                if (it == res_.end()) return ERR_RES;
                it->second.backing.clear();
                return OK;
            }
            default:
                return ERR_UNSPEC;
        }
    }

    // ---- 3D --------------------------------------------------------------

    void startRenderer() {
        gx_ = &gfx::load(rendererLib);
        static VirtioGpu* owner = nullptr;
        if (owner) throw std::runtime_error("virtio-gpu: one 3D virtio-gpu a run (the renderer is one per process)");
        owner = this;
        std::vector<gfx::Param> ps = {
            {gfx::PARAM_USER_DATA, (uint64_t)(uintptr_t)this},
            {gfx::PARAM_RENDERER_FLAGS, rendererFlags},
            {gfx::PARAM_FENCE_CALLBACK, (uint64_t)(uintptr_t)&VirtioGpu::fenceCb},
            {gfx::PARAM_DEBUG_CALLBACK, (uint64_t)(uintptr_t)&VirtioGpu::debugCb},
        };
        if (!rendererFeatures.empty()) ps.push_back({gfx::PARAM_RENDERER_FEATURES, (uint64_t)(uintptr_t)rendererFeatures.c_str()});
        if (int e = gx_->init(ps.data(), ps.size()))
            throw std::runtime_error("virtio-gpu: gfxstream did not start (" + std::to_string(e) +
                                     "); is there a Vulkan driver (lavapipe: mesa-vulkan-drivers)?");
        // The capability sets it has: gfxstream's Vulkan (3), GLES (8) and
        // composer (9) among the virtio-gpu capset numbers.
        for (uint32_t id = 1; id < 16; id++) {
            uint32_t v = 0, n = 0;
            gx_->get_cap_set(id, &v, &n);
            if (n) caps_.push_back({id, v, n});
        }
    }
    static void fenceCb(void* user, gfx::Fence* f) {
        auto* g = static_cast<VirtioGpu*>(user);
        std::lock_guard<std::mutex> l(g->fmu_);
        bool rg = (f->flags & gfx::FENCE_FLAG_RING_IDX) != 0;
        g->signalled_.push_back({rg ? f->ctx_id : 0u, (f->flags & gfx::FENCE_FLAG_RING_IDX) ? f->ring_idx : (uint8_t)0, f->fence_id,
                                 (f->flags & gfx::FENCE_FLAG_RING_IDX) != 0});
    }
    static void debugCb(void*, gfx::Debug* d) {
        if (d && d->message && d->debug_type <= 2 && getenv("MVPLAT_GFX_DEBUG")) fprintf(stderr, "gfxstream: %s\n", d->message);
    }
    // Give back the replies whose fences the renderer has reached: a fence
    // on a timeline (context, ring) passes every earlier one on it.
    void completeFences() {
        std::vector<Signal> s;
        {
            std::lock_guard<std::mutex> l(fmu_);
            s.swap(signalled_);
        }
        if (s.empty() || held_.empty()) return;
        bool any[2] = {false, false};
        for (auto it = held_.begin(); it != held_.end();) {
            bool done = false;
            for (auto& x : s)
                if (x.ctx == it->ctx && x.ring == it->ring && x.fence >= it->fence) { done = true; break; }
            if (done) {
                push(it->qi, it->head, it->written);
                any[it->qi & 1] = true;
                it = held_.erase(it);
            } else
                ++it;
        }
        for (unsigned q = 0; q < 2; q++) if (any[q]) kick(q);
    }
    // Guest memory as host iovecs (RAM is plain host memory).
    bool iovs(const std::vector<uint8_t>& in, size_t at, uint32_t n, std::vector<iovec>& v) {
        v.clear();
        if (in.size() < at + 16ull * n) return false;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t a = u64(in, at + 16 * i);
            uint32_t len = u32(in, at + 8 + 16 * i);
            uint8_t* p = this->p->memSpan(a, len, true);
            if (!p) return false;
            v.push_back({p, len});
        }
        return true;
    }
    void unmapBlob(HostRes& h) {
        if (!h.mapped) return;
        // back to empty pages, so the region stays plain memory
        mmap(h.mapped, h.mappedLen, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
        h.mapped = nullptr; h.mappedLen = 0;
    }
    // A 3D-mode command, or 0 for the 2D ones (served by command()).
    uint32_t command3d(uint32_t type, const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
        const size_t B = 24;
        const uint32_t ctx = u32(in, 16);
        auto hres = [&](uint32_t id) -> HostRes* { auto it = host_.find(id); return it == host_.end() ? nullptr : &it->second; };
        auto box = [&](size_t o) { return gfx::Box{u32(in, o), u32(in, o + 4), u32(in, o + 8), u32(in, o + 12), u32(in, o + 16), u32(in, o + 20)}; };
        switch (type) {
            case 0x0108: {  // GET_CAPSET_INFO
                uint32_t i = u32(in, B);
                out.assign(24 + 16, 0);
                if (i >= caps_.size()) return ERR_PARAM;
                put32(out, 24, caps_[i].id); put32(out, 28, caps_[i].maxVer); put32(out, 32, caps_[i].maxSize);
                return OK_CAPSET_INFO;
            }
            case 0x0109: {  // GET_CAPSET
                uint32_t id = u32(in, B), ver = u32(in, B + 4);
                for (auto& c : caps_)
                    if (c.id == id) {
                        out.assign(24 + c.maxSize, 0);
                        gx_->fill_caps(id, ver, out.data() + 24);
                        return OK_CAPSET;
                    }
                return ERR_PARAM;
            }
            case 0x0200: {  // CTX_CREATE: nlen, context_init (the capset), debug_name
                uint32_t nlen = std::min<uint32_t>(u32(in, B), 64), init = u32(in, B + 4);
                std::string name(in.size() >= B + 8 + nlen ? std::string((const char*)&in[B + 8], nlen) : std::string());
                if (!ctx || ctxs_.count(ctx)) return ERR_CTX;
                if (gx_->context_create(ctx, (uint32_t)name.size(), name.c_str(), init)) return ERR_CTX;
                ctxs_.insert(ctx);
                return OK;
            }
            case 0x0201:  // CTX_DESTROY
                if (!ctxs_.erase(ctx)) return ERR_CTX;
                gx_->context_destroy(ctx);
                return OK;
            case 0x0202: case 0x0203: {  // CTX_ATTACH_RESOURCE, CTX_DETACH_RESOURCE
                uint32_t id = u32(in, B);
                if (!ctxs_.count(ctx)) return ERR_CTX;
                if (!hres(id)) return res_.count(id) ? OK : ERR_RES;  // a 2D image: nothing to share
                if (type == 0x0202) gx_->ctx_attach_resource((int)ctx, (int)id);
                else gx_->ctx_detach_resource((int)ctx, (int)id);
                return OK;
            }
            case 0x0204: {  // RESOURCE_CREATE_3D
                gfx::ResourceCreateArgs a{};
                a.handle = u32(in, B); a.target = u32(in, B + 4); a.format = u32(in, B + 8); a.bind = u32(in, B + 12);
                a.width = u32(in, B + 16); a.height = u32(in, B + 20); a.depth = u32(in, B + 24);
                a.array_size = u32(in, B + 28); a.last_level = u32(in, B + 32); a.nr_samples = u32(in, B + 36);
                a.flags = u32(in, B + 40);
                if (!a.handle || res_.count(a.handle) || host_.count(a.handle)) return ERR_RES;
                if (gx_->resource_create(&a, nullptr, 0)) return ERR_PARAM;
                HostRes& h = host_[a.handle];
                h.format = a.format; h.w = a.width; h.h = a.height;
                return OK;
            }
            case 0x0102: {  // RESOURCE_UNREF
                uint32_t id = u32(in, B);
                HostRes* h = hres(id);
                if (!h) return 0;
                unmapBlob(*h);
                gx_->resource_unref(id);
                host_.erase(id);
                if (scanoutRes_ == id) scanoutRes_ = 0;
                return OK;
            }
            case 0x0106: {  // RESOURCE_ATTACH_BACKING
                HostRes* h = hres(u32(in, B));
                if (!h) return 0;
                if (!iovs(in, B + 8, u32(in, B + 4), h->iov)) return ERR_PARAM;
                return gx_->resource_attach_iov((int)u32(in, B), h->iov.data(), (int)h->iov.size()) ? ERR_UNSPEC : OK;
            }
            case 0x0107: {  // RESOURCE_DETACH_BACKING
                HostRes* h = hres(u32(in, B));
                if (!h) return 0;
                iovec* v = nullptr;
                int n = 0;
                gx_->resource_detach_iov((int)u32(in, B), &v, &n);
                h->iov.clear();
                return OK;
            }
            case 0x0105: {  // TRANSFER_TO_HOST_2D on a 3D resource
                uint32_t id = u32(in, B + 24);
                if (!hres(id)) return 0;
                gfx::Box b{u32(in, B), u32(in, B + 4), 0, u32(in, B + 8), u32(in, B + 12), 1};
                return gx_->transfer_write_iov(id, 0, 0, 0, 0, &b, u64(in, B + 16), nullptr, 0) ? ERR_PARAM : OK;
            }
            case 0x0205: case 0x0206: {  // TRANSFER_TO_HOST_3D, TRANSFER_FROM_HOST_3D
                gfx::Box b = box(B);
                uint64_t off = u64(in, B + 24);
                uint32_t id = u32(in, B + 32), level = u32(in, B + 36), stride = u32(in, B + 40), lstride = u32(in, B + 44);
                if (!hres(id)) return ERR_RES;
                int e = type == 0x0205 ? gx_->transfer_write_iov(id, ctx, (int)level, stride, lstride, &b, off, nullptr, 0)
                                       : gx_->transfer_read_iov(id, ctx, level, stride, lstride, &b, off, nullptr, 0);
                return e ? ERR_PARAM : OK;
            }
            case 0x0207: {  // SUBMIT_3D: size, then the command buffer
                uint32_t n = u32(in, B);
                if (in.size() < B + 8 + (uint64_t)n) return ERR_PARAM;
                if (!ctxs_.count(ctx)) return ERR_CTX;
                gfx::Command c{};
                c.ctx_id = ctx; c.cmd_size = n; c.cmd = const_cast<uint8_t*>(in.data() + B + 8);
                return gx_->submit_cmd(&c) ? ERR_PARAM : OK;
            }
            case 0x010c: {  // RESOURCE_CREATE_BLOB
                uint32_t id = u32(in, B), mem = u32(in, B + 4), fl = u32(in, B + 8), n = u32(in, B + 12);
                if (!id || res_.count(id) || host_.count(id)) return ERR_RES;
                gfx::CreateBlob cb{mem, fl, u64(in, B + 16), u64(in, B + 24)};
                std::vector<iovec> v;
                if (!iovs(in, B + 32, n, v)) return ERR_PARAM;
                if (gx_->create_blob(ctx, id, &cb, v.empty() ? nullptr : v.data(), (uint32_t)v.size(), nullptr))
                    return ERR_PARAM;
                HostRes& h = host_[id];
                h.blob = true; h.blobMem = mem; h.size = cb.size; h.iov = std::move(v);
                return OK;
            }
            case 0x0208: {  // RESOURCE_MAP_BLOB: resource, offset in the region
                uint32_t id = u32(in, B);
                uint64_t off = u64(in, B + 8);
                out.assign(24 + 8, 0);
                HostRes* h = hres(id);
                if (!h || !h->blob || h->mapped) return ERR_RES;
                uint8_t* base = shmHost ? shmHost() : nullptr;
                uint64_t len = (h->size + 4095) & ~4095ull;
                if (!base || off & 4095 || off + len > shmSize || off + len < off) return ERR_PARAM;
                gfx::Handle hd{-1, 0};
                if (gx_->export_blob(id, &hd) || hd.os_handle < 0) {
                    warnOnce("virtio-gpu: the renderer gave a blob without a file descriptor; "
                             "give it \"renderer_flags\" with the external blob bit (64)");
                    return ERR_UNSPEC;
                }
                const off_t fo = dataOffset((int)hd.os_handle, h->size);
                void* m = mmap(base + off, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, (int)hd.os_handle, fo);
                close((int)hd.os_handle);
                if (m == MAP_FAILED) return ERR_UNSPEC;
                h->mapped = base + off; h->mappedLen = len;
                uint32_t info = MAP_CACHE_CACHED;
                if (gx_->resource_map_info) gx_->resource_map_info(id, &info);
                put32(out, 24, info);
                return OK_MAP_INFO;
            }
            case 0x0209: {  // RESOURCE_UNMAP_BLOB
                HostRes* h = hres(u32(in, B));
                if (!h || !h->mapped) return ERR_RES;
                unmapBlob(*h);
                return OK;
            }
            case 0x0103: {  // SET_SCANOUT with a 3D resource
                uint32_t id = u32(in, B + 20);
                HostRes* h = hres(id);
                if (!h) return 0;
                if (u32(in, B + 16) != 0) return ERR_SCANOUT;
                scanoutRes_ = id; sx_ = u32(in, B); sy_ = u32(in, B + 4); sw_ = u32(in, B + 8); sh_ = u32(in, B + 12);
                h->stride = h->w * 4; h->offset = 0;
                hostDirty_ = true;
                return OK;
            }
            case 0x010d: {  // SET_SCANOUT_BLOB: r, scanout_id, resource_id, width, height, format, padding, strides[4], offsets[4]
                uint32_t sid = u32(in, B + 16), id = u32(in, B + 20);
                if (sid != 0) return ERR_SCANOUT;
                if (id == 0) { scanoutRes_ = 0; return OK; }
                HostRes* h = hres(id);
                if (!h) return ERR_RES;
                h->w = u32(in, B + 24); h->h = u32(in, B + 28); h->format = u32(in, B + 32);
                h->stride = u32(in, B + 40); h->offset = u32(in, B + 56);
                scanoutRes_ = id; sx_ = u32(in, B); sy_ = u32(in, B + 4); sw_ = u32(in, B + 8); sh_ = u32(in, B + 12);
                hostDirty_ = true;
                return OK;
            }
            case 0x0104: {  // RESOURCE_FLUSH of a 3D resource
                uint32_t id = u32(in, B + 16);
                if (!hres(id)) return 0;
                if (gx_->flush) gx_->flush(id);
                if (id == scanoutRes_) { flushes_++; hostDirty_ = true; }
                return OK;
            }
            default:
                return 0;
        }
    }
    // The scanout's pixels, when it shows a resource the renderer holds:
    // read back once a picture is wanted, not at every flush.
    void readBack() {
        if (!gx_ || !hostDirty_) return;
        HostRes* h = nullptr;
        auto it = host_.find(scanoutRes_);
        if (it != host_.end()) h = &it->second;
        if (!h || !h->w || !h->h) return;
        hostDirty_ = false;
        hostPix_.format = h->format; hostPix_.w = h->w; hostPix_.h = h->h;
        hostPix_.pix.assign((size_t)h->w * h->h * 4, 0);
        const size_t row = (size_t)h->w * 4;
        if (h->blob) {
            // a blob: its rows, from where the guest or the renderer has it
            const uint32_t stride = h->stride ? h->stride : (uint32_t)row;
            for (uint32_t y = 0; y < h->h; y++) {
                uint64_t o = h->offset + (uint64_t)y * stride;
                uint8_t* d = &hostPix_.pix[y * row];
                if (h->mapped) { if (o + row <= h->mappedLen) memcpy(d, h->mapped + o, row); continue; }
                uint64_t k = o, left = row;
                for (auto& v : h->iov) {
                    if (!left) break;
                    if (k >= v.iov_len) { k -= v.iov_len; continue; }
                    uint64_t c = std::min<uint64_t>(v.iov_len - k, left);
                    memcpy(d + (row - left), (uint8_t*)v.iov_base + k, c);
                    left -= c; k = 0;
                }
            }
            return;
        }
        iovec v{hostPix_.pix.data(), hostPix_.pix.size()};
        gfx::Box b{0, 0, 0, h->w, h->h, 1};
        gx_->transfer_read_iov(scanoutRes_, 0, 0, (uint32_t)row, 0, &b, 0, &v, 1);
    }
    // Where a blob's data start in the file it was exported as. An opaque
    // descriptor may hold more than the data: lavapipe's has a header page
    // in front of them. The data are the file's last `size` bytes, from a
    // page boundary; a file no longer than the blob (shared memory, a
    // dma-buf) starts with them.
    static off_t dataOffset(int fd, uint64_t size) {
        struct stat st;
        if (fstat(fd, &st) || (uint64_t)st.st_size <= size) return 0;
        return (off_t)(((uint64_t)st.st_size - size) & ~4095ull);
    }
    static void warnOnce(const char* m) {
        static bool said = false;
        if (!said) { said = true; fprintf(stderr, "%s\n", m); }
    }

    std::map<uint32_t, Res> res_;
    uint64_t used_ = 0, flushes_ = 0;
    uint32_t scanoutRes_ = 0, sx_ = 0, sy_ = 0, sw_ = 0, sh_ = 0;

    // 3D
    struct Signal { uint32_t ctx; uint8_t ring; uint64_t fence; bool ringed; };
    const gfx::Api* gx_ = nullptr;
    std::vector<Cap> caps_;
    std::map<uint32_t, HostRes> host_;
    std::set<uint32_t> ctxs_;
    std::deque<Held> held_;
    std::mutex fmu_;
    std::vector<Signal> signalled_;  // from the renderer's threads, under fmu_
    Res hostPix_;                    // the scanout's last read-back picture
    bool hostDirty_ = false;
};

}  // namespace vp
