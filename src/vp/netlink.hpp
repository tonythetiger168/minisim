// netlink.hpp - the far end of an emulated network interface: where the
// frames a guest sends go, and where the frames it receives come from.
//
//   user   a built-in gateway at 10.0.2.2 (MAC 52:54:00:12:35:02) on the
//          network 10.0.2.0/24. It answers ARP for its address and ICMP
//          echo; gives the guest 10.0.2.15 by DHCP (RFC 2131); and forwards
//          TCP connections made to ports on the host (forward()) to ports of
//          the guest, with a small TCP of its own (RFC 9293) towards the
//          guest and a socket towards the host. Without forwards nothing
//          touches the host, and a run is the same every time.
//   dgram  Unix datagram sockets, one frame per datagram: bind LOCAL, send
//          to REMOTE, so two platforms (or a program on the host) share a
//          link.
// Frames for the guest wait in `rx` until its device takes them. Every
// frame both ways can also go to a pcap file.
#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace vp {

class NetLink {
public:
    std::deque<std::vector<uint8_t>> rx;  // frames for the guest

    ~NetLink() {
        if (fd_ >= 0) { ::close(fd_); ::unlink(local_.c_str()); }
        for (auto& l : fwd_) if (l.fd >= 0) ::close(l.fd);
        for (auto& c : tcp_) if (c->fd >= 0) ::close(c->fd);
        if (pcap_) fclose(pcap_);
    }

    void useDgram(const std::string& local, const std::string& remote) {
        if (local.size() >= sizeof(sockaddr_un{}.sun_path) || remote.size() >= sizeof(sockaddr_un{}.sun_path))
            throw std::runtime_error("network: a socket path is too long");
        fd_ = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd_ < 0) throw std::runtime_error("network: cannot make a socket");
        ::unlink(local.c_str());
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        memcpy(a.sun_path, local.c_str(), local.size());
        if (::bind(fd_, (sockaddr*)&a, sizeof a) != 0) throw std::runtime_error("network: cannot bind " + local);
        local_ = local;
        remote_ = remote;
    }
    // A TCP port on the host ("[HOST:]PORT:GUESTPORT", host 127.0.0.1 unless
    // given) whose connections go to GUESTPORT of the guest (user back end).
    void forward(const std::string& spec) {
        if (fd_ >= 0) throw std::runtime_error("-net-fwd needs the user back end");
        std::string s = spec, host = "127.0.0.1";
        if (s.rfind("tcp:", 0) == 0) s = s.substr(4);
        const size_t c2 = s.rfind(':');
        if (c2 == std::string::npos) throw std::runtime_error("-net-fwd wants [HOST:]PORT:GUESTPORT, not '" + spec + "'");
        std::string hp = s.substr(0, c2), gp = s.substr(c2 + 1);
        if (size_t c1 = hp.rfind(':'); c1 != std::string::npos) { host = hp.substr(0, c1); hp = hp.substr(c1 + 1); }
        char* e1 = nullptr; char* e2 = nullptr;
        const long port = strtol(hp.c_str(), &e1, 10), gport = strtol(gp.c_str(), &e2, 10);
        if (hp.empty() || gp.empty() || *e1 || *e2 || port < 0 || port > 65535 || gport < 1 || gport > 65535)
            throw std::runtime_error("-net-fwd wants [HOST:]PORT:GUESTPORT, not '" + spec + "'");
        addrinfo hints{}, *res = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_PASSIVE;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) || !res) throw std::runtime_error("-net-fwd: cannot resolve " + host);
        const int fd = ::socket(res->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        const int one = 1;
        if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (fd < 0 || ::bind(fd, res->ai_addr, res->ai_addrlen) || ::listen(fd, 4)) {
            const std::string err = strerror(errno);
            freeaddrinfo(res);
            if (fd >= 0) ::close(fd);
            throw std::runtime_error("-net-fwd: cannot listen on " + host + ":" + std::to_string(port) + ": " + err);
        }
        freeaddrinfo(res);
        fwd_.push_back({fd, (uint16_t)gport});
    }
    void capture(const std::string& path) {
        pcap_ = fopen(path.c_str(), "wb");
        if (!pcap_) throw std::runtime_error("cannot write " + path);
        // pcap global header: version 2.4, LINKTYPE_ETHERNET, microseconds
        uint32_t h[6] = {0xa1b2c3d4, 0x00040002, 0, 0, 65535, 1};
        fwrite(h, 4, 6, pcap_);
    }
    bool dgram() const { return fd_ >= 0; }
    // Something outside the simulation may send a frame at any time.
    bool live() const { return fd_ >= 0 || !fwd_.empty(); }
    bool checkpointable() const { return fd_ < 0 && fwd_.empty(); }
    uint64_t sent() const { return sent_; }
    uint64_t received() const { return received_; }
    void delivered() { received_++; }

    // Looks at the sockets: every 100 us of simulated time while any is open.
    uint64_t nextEventPs(uint64_t now) const { return live() ? now + 100000000ull : UINT64_MAX; }
    void poll(uint64_t now) {
        now_ = now;
        if (fd_ >= 0) {
            uint8_t b[65536];
            for (;;) {
                const ssize_t n = ::recv(fd_, b, sizeof b, 0);
                if (n <= 0) break;
                if (n >= 14) incoming(std::vector<uint8_t>(b, b + n));
            }
        }
        for (auto& l : fwd_) {
            for (;;) {
                const int c = ::accept4(l.fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (c < 0) break;
                auto t = std::make_unique<Tcp>();
                t->fd = c;
                t->guestPort = l.guestPort;
                t->port = nextPort_++;
                if (nextPort_ < 49152) nextPort_ = 49152;
                t->iss = t->sndUna = t->sndNxt = 0x10000000u + (uint32_t)nextPort_ * 7919u;
                tcp_.push_back(std::move(t));
            }
        }
        for (size_t i = 0; i < tcp_.size();) {
            tcpPoll(*tcp_[i]);
            if (tcp_[i]->dead) { ::close(tcp_[i]->fd); tcp_.erase(tcp_.begin() + (long)i); }
            else i++;
        }
    }

    // A frame from the guest.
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

    static constexpr uint8_t GW_MAC[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x02};
    static constexpr uint8_t GW_IP[4] = {10, 0, 2, 2};
    static constexpr uint8_t GUEST_IP[4] = {10, 0, 2, 15};

private:
    struct Fwd { int fd; uint16_t guestPort; };
    // A forwarded connection: the gateway's end, from 10.0.2.2:port to the
    // guest's guestPort. No segment is lost on the link, but the guest may
    // drop one, so what it has not acknowledged is sent again after 300 ms.
    struct Tcp {
        int fd = -1;
        uint16_t port = 0, guestPort = 0;
        enum { SynSent, Open } st = SynSent;
        uint32_t iss = 0, sndUna = 0, sndNxt = 0, rcvNxt = 0;
        uint32_t wnd = 0;                 // the guest's window
        std::vector<uint8_t> unacked;     // from sndUna
        std::vector<uint8_t> toHost;      // received, not yet written to the host
        bool hostEof = false, finSent = false, finRcvd = false, shutWr = false, dead = false;
        uint64_t lastSend = 0;
    };

    void record(const std::vector<uint8_t>& f) {
        if (!pcap_) return;
        const uint64_t us = now_ / 1000000;
        uint32_t h[4] = {(uint32_t)(us / 1000000), (uint32_t)(us % 1000000), (uint32_t)f.size(), (uint32_t)f.size()};
        fwrite(h, 4, 4, pcap_);
        fwrite(f.data(), 1, f.size(), pcap_);
        fflush(pcap_);
    }
    void incoming(std::vector<uint8_t> f) {
        if (f.size() < 60) f.resize(60, 0);  // the shortest Ethernet frame
        record(f);
        if (rx.size() < 4096) rx.push_back(std::move(f));
    }

    static uint32_t sum(const uint8_t* p, size_t n, uint32_t s = 0) {
        for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)p[i] << 8 | p[i + 1];
        if (n & 1) s += (uint32_t)p[n - 1] << 8;
        return s;
    }
    static uint16_t fold(uint32_t s) {
        while (s >> 16) s = (s & 0xffff) + (s >> 16);
        return (uint16_t)~s;
    }
    static void put16(uint8_t* p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
    static void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); }
    static uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
    static uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

    // An IPv4 packet from the gateway (or SRC) to DST, with its transport
    // checksum (TCP, UDP) filled in.
    void ipSend(const uint8_t* dstMac, const uint8_t* src, const uint8_t* dst, uint8_t proto, const std::vector<uint8_t>& l4) {
        std::vector<uint8_t> f(34 + l4.size());
        memcpy(&f[0], dstMac, 6);
        memcpy(&f[6], GW_MAC, 6);
        f[12] = 0x08; f[13] = 0x00;
        uint8_t* ip = &f[14];
        ip[0] = 0x45;
        put16(ip + 2, (unsigned)(20 + l4.size()));
        put16(ip + 4, ipId_++);
        ip[6] = 0x40;  // don't fragment
        ip[8] = 64;
        ip[9] = proto;
        memcpy(ip + 12, src, 4);
        memcpy(ip + 16, dst, 4);
        put16(ip + 10, fold(sum(ip, 20)));
        memcpy(&f[34], l4.data(), l4.size());
        const unsigned co = proto == 6 ? 16 : proto == 17 ? 6 : 0;
        if (co) {
            uint8_t ph[12];
            memcpy(ph, src, 4);
            memcpy(ph + 4, dst, 4);
            ph[8] = 0; ph[9] = proto;
            put16(ph + 10, (unsigned)l4.size());
            uint16_t c = fold(sum(&f[34], l4.size(), sum(ph, 12)));
            if (proto == 17 && !c) c = 0xffff;
            put16(&f[34 + co], c);
        }
        incoming(std::move(f));
    }

    void gateway(const std::vector<uint8_t>& f) {
        if (f.size() < 14) return;
        const uint16_t et = get16(&f[12]);
        if (et == 0x0806 && f.size() >= 42) {
            if (!memcmp(&f[28], GUEST_IP, 4) && !(f[6] & 1)) { memcpy(guestMac_, &f[22], 6); haveMac_ = true; }
            if (f[20] != 0 || f[21] != 1 || memcmp(&f[38], GW_IP, 4)) return;  // a request for the gateway
            std::vector<uint8_t> r(42);
            memcpy(&r[0], &f[6], 6);
            memcpy(&r[6], GW_MAC, 6);
            r[12] = 0x08; r[13] = 0x06;
            memcpy(&r[14], &f[14], 6);  // htype, ptype, hlen, plen
            r[20] = 0; r[21] = 2;       // reply
            memcpy(&r[22], GW_MAC, 6);
            memcpy(&r[28], GW_IP, 4);
            memcpy(&r[32], &f[22], 10);  // the asker's MAC and IP
            incoming(std::move(r));
            return;
        }
        if (et != 0x0800 || f.size() < 34) return;
        const uint8_t* ip = &f[14];
        const unsigned ihl = (ip[0] & 15) * 4;
        const size_t tot = get16(ip + 2);
        if ((ip[0] >> 4) != 4 || ihl < 20 || tot < ihl || 14 + tot > f.size()) return;
        if (!memcmp(ip + 12, GUEST_IP, 4)) { memcpy(guestMac_, &f[6], 6); haveMac_ = true; }
        const uint8_t* l4 = ip + ihl;
        const size_t n = tot - ihl;
        if (ip[9] == 17 && n >= 8 && get16(l4 + 2) == 67) { dhcp(f, l4 + 8, n - 8); return; }
        if (memcmp(ip + 16, GW_IP, 4)) return;  // only the gateway answers
        if (ip[9] == 1 && n >= 8 && l4[0] == 8) {  // ICMP echo
            std::vector<uint8_t> r(l4, l4 + n);
            r[0] = 0;
            r[2] = r[3] = 0;
            put16(&r[2], fold(sum(r.data(), r.size())));
            ipSend(&f[6], GW_IP, ip + 12, 1, r);
            return;
        }
        if (ip[9] == 6 && n >= 20) tcpIn(ip + 12, l4, n);
    }

    // DHCP (RFC 2131, options RFC 2132): the guest gets 10.0.2.15/24, the
    // gateway as its router.
    void dhcp(const std::vector<uint8_t>& f, const uint8_t* b, size_t n) {
        if (n < 240 || b[0] != 1 || get32(b + 236) != 0x63825363) return;
        unsigned type = 0;
        const uint8_t* want = nullptr;
        for (size_t i = 240; i < n && b[i] != 255;) {
            if (b[i] == 0) { i++; continue; }
            if (i + 1 >= n || i + 2 + b[i + 1] > n) break;
            if (b[i] == 53 && b[i + 1] >= 1) type = b[i + 2];
            if (b[i] == 50 && b[i + 1] == 4) want = b + i + 2;
            i += 2 + b[i + 1];
        }
        unsigned reply;
        if (type == 1) reply = 2;                                         // DISCOVER: OFFER
        else if (type == 3) reply = want && memcmp(want, GUEST_IP, 4) ? 6 : 5;  // REQUEST: ACK, or NAK for another address
        else if (type == 8) reply = 5;                                    // INFORM: ACK
        else return;
        std::vector<uint8_t> d(8 + 240);
        uint8_t* p = &d[8];
        p[0] = 2; p[1] = b[1]; p[2] = b[2];
        memcpy(p + 4, b + 4, 4);    // xid
        memcpy(p + 10, b + 10, 2);  // flags
        if (type == 8) memcpy(p + 12, b + 12, 4);
        else if (reply == 5 || reply == 2) memcpy(p + 16, GUEST_IP, 4);
        memcpy(p + 20, GW_IP, 4);
        memcpy(p + 28, b + 28, 16);  // chaddr
        put32(p + 236, 0x63825363);
        auto opt = [&](uint8_t code, std::initializer_list<uint8_t> v) { d.push_back(code); d.push_back((uint8_t)v.size()); d.insert(d.end(), v); };
        opt(53, {(uint8_t)reply});
        opt(54, {10, 0, 2, 2});
        if (reply != 6) {
            if (type != 8) {
                opt(51, {0, 1, 0x51, 0x80});  // a day
                opt(58, {0, 0, 0xa8, 0xc0});
                opt(59, {0, 1, 0x27, 0x50});
            }
            opt(1, {255, 255, 255, 0});
            opt(3, {10, 0, 2, 2});
        }
        d.push_back(255);
        while (d.size() < 8 + 300) d.push_back(0);
        put16(&d[0], 67);
        put16(&d[2], 68);
        put16(&d[4], (unsigned)d.size());
        static const uint8_t all[4] = {255, 255, 255, 255}, bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        ipSend(bcast, GW_IP, all, 17, d);
        (void)f;
    }

    // ------------------------------------------------------------ TCP
    enum : uint8_t { FIN = 1, SYN = 2, RST = 4, PSH = 8, ACK = 16 };
    void seg(Tcp& t, uint32_t seq, uint8_t flags, const uint8_t* data, size_t n) {
        const bool syn = flags & SYN;
        std::vector<uint8_t> s((syn ? 24 : 20) + n);
        put16(&s[0], t.port);
        put16(&s[2], t.guestPort);
        put32(&s[4], seq);
        put32(&s[8], (flags & ACK) ? t.rcvNxt : 0);
        s[12] = (uint8_t)((syn ? 6 : 5) << 4);
        s[13] = flags;
        const size_t room = 65535 > t.toHost.size() ? 65535 - t.toHost.size() : 0;
        put16(&s[14], (unsigned)room);
        if (syn) { s[20] = 2; s[21] = 4; put16(&s[22], 1460); }  // MSS
        if (n) memcpy(&s[syn ? 24 : 20], data, n);
        ipSend(guestMac_, GW_IP, GUEST_IP, 6, s);
        t.lastSend = now_;
    }
    void tcpIn(const uint8_t* src, const uint8_t* s, size_t n) {
        if (memcmp(src, GUEST_IP, 4)) return;
        const uint16_t sport = get16(s), dport = get16(s + 2);
        Tcp* t = nullptr;
        for (auto& c : tcp_) if (c->port == dport && c->guestPort == sport) t = c.get();
        if (!t) return;  // the gateway opens no other ports
        const uint32_t seq = get32(s + 4), ack = get32(s + 8);
        const unsigned off = (s[12] >> 4) * 4;
        const uint8_t fl = s[13];
        if (off < 20 || off > n) return;
        const uint8_t* data = s + off;
        size_t len = n - off;
        if (fl & RST) { t->dead = true; return; }
        if (t->st == Tcp::SynSent) {
            if ((fl & (SYN | ACK)) != (SYN | ACK) || ack != t->iss + 1) return;
            t->rcvNxt = seq + 1;
            t->sndUna = t->sndNxt = ack;
            t->wnd = get16(s + 14);
            t->st = Tcp::Open;
            seg(*t, t->sndNxt, ACK, nullptr, 0);
            return;
        }
        if (fl & ACK) {
            const uint32_t acked = ack - t->sndUna;
            const uint32_t flight = t->sndNxt - t->sndUna;
            if (acked && acked <= flight) {
                const size_t d = std::min<size_t>(acked, t->unacked.size());
                t->unacked.erase(t->unacked.begin(), t->unacked.begin() + (long)d);
                t->sndUna = ack;
            }
            t->wnd = get16(s + 14);
        }
        bool reply = false;
        if (len || (fl & FIN)) {
            uint32_t at = seq;
            if ((int32_t)(t->rcvNxt - at) > 0) {  // some of it came before
                const uint32_t skip = t->rcvNxt - at;
                if (skip >= len) { len = 0; at = t->rcvNxt; }
                else { data += skip; len -= skip; at = t->rcvNxt; }
            }
            if (at == t->rcvNxt) {
                t->toHost.insert(t->toHost.end(), data, data + len);
                t->rcvNxt += (uint32_t)len;
                if ((fl & FIN) && !t->finRcvd) { t->finRcvd = true; t->rcvNxt++; }
            }
            reply = true;
        }
        flushHost(*t);
        if (reply) seg(*t, t->sndNxt, ACK, nullptr, 0);
        if (t->finRcvd && t->finSent && t->sndUna == t->sndNxt) t->dead = true;
    }
    void flushHost(Tcp& t) {
        while (!t.toHost.empty()) {
            const ssize_t k = ::send(t.fd, t.toHost.data(), t.toHost.size(), MSG_NOSIGNAL);
            if (k <= 0) { if (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) t.dead = true; break; }
            t.toHost.erase(t.toHost.begin(), t.toHost.begin() + k);
        }
        if (t.finRcvd && t.toHost.empty() && !t.shutWr) { ::shutdown(t.fd, SHUT_WR); t.shutWr = true; }
    }
    void tcpPoll(Tcp& t) {
        if (!haveMac_) {  // ask who the guest is first
            if (now_ - arpAsked_ >= 100000000000ull || !arpAsked_) { arpAsked_ = now_ ? now_ : 1; arpRequest(); }
            return;
        }
        if (t.st == Tcp::SynSent) {
            if (!t.lastSend || now_ - t.lastSend >= 1000000000000ull) seg(t, t.iss, SYN, nullptr, 0);
            return;
        }
        flushHost(t);
        // resend what the guest has not acknowledged, after 300 ms
        const bool waiting = t.sndNxt != t.sndUna;
        if (waiting && now_ - t.lastSend >= 300000000000ull) {
            t.sndNxt = t.sndUna;
            if (t.finSent && t.unacked.empty()) { seg(t, t.sndUna, FIN | ACK, nullptr, 0); t.sndNxt = t.sndUna + 1; return; }
            t.finSent = false;
        }
        // send what the host has, as far as the guest's window goes
        for (;;) {
            const uint32_t flight = t.sndNxt - t.sndUna;
            const size_t have = t.unacked.size();
            if (flight < have) {
                const size_t k = std::min<size_t>({1460, have - flight, t.wnd > flight ? t.wnd - flight : 0});
                if (!k) break;
                seg(t, t.sndNxt, ACK | PSH, t.unacked.data() + flight, k);
                t.sndNxt += (uint32_t)k;
                continue;
            }
            if (t.hostEof || have >= 256 * 1024) break;
            uint8_t b[16384];
            const ssize_t k = ::recv(t.fd, b, sizeof b, 0);
            if (k > 0) { t.unacked.insert(t.unacked.end(), b, b + k); continue; }
            if (k == 0) t.hostEof = true;
            else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) t.hostEof = true;
            break;
        }
        if (t.hostEof && !t.finSent && t.sndNxt - t.sndUna == t.unacked.size()) {
            seg(t, t.sndNxt, FIN | ACK, nullptr, 0);
            t.sndNxt++;
            t.finSent = true;
        }
        if (t.finRcvd && t.finSent && t.sndUna == t.sndNxt && t.toHost.empty()) t.dead = true;
    }
    void arpRequest() {
        std::vector<uint8_t> r(42);
        memset(&r[0], 0xff, 6);
        memcpy(&r[6], GW_MAC, 6);
        r[12] = 0x08; r[13] = 0x06;
        r[15] = 1; r[16] = 0x08; r[18] = 6; r[19] = 4;
        r[21] = 1;  // request
        memcpy(&r[22], GW_MAC, 6);
        memcpy(&r[28], GW_IP, 4);
        memcpy(&r[38], GUEST_IP, 4);
        incoming(std::move(r));
    }

    int fd_ = -1;
    std::string local_, remote_;
    FILE* pcap_ = nullptr;
    uint64_t now_ = 0, sent_ = 0, received_ = 0, arpAsked_ = 0;
    std::vector<Fwd> fwd_;
    std::vector<std::unique_ptr<Tcp>> tcp_;
    uint16_t nextPort_ = 49152, ipId_ = 1;
    uint8_t guestMac_[6] = {};
    bool haveMac_ = false;
};

}  // namespace vp
