// vnc.hpp - a VNC server for mvplat's display and input: the Remote
// Framebuffer protocol, version 3.8 (and 3.3 / 3.7 clients), as RFC 6143
// describes it. Written from the RFC, not from another server.
//
// One client at a time, security type None, so it listens on 127.0.0.1 by
// default (reach it from elsewhere through an SSH tunnel). Updates use the
// Raw encoding for the 64 x 64 tiles that changed, in the pixel format the
// client asks for (true colour, 8, 16 or 32 bits); a client that knows the
// DesktopSize pseudo-encoding is told when the resolution changes.
//
// The simulator's thread hands frames in (setFrame, RGB rows) and takes the
// keyboard and pointer events out (takeEvents); the server's own thread
// does the networking, so a slow client never stalls the simulation.
#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vp {

class VncServer {
public:
    struct Event {
        bool key;           // a key (else the pointer)
        bool down;          // key pressed
        uint32_t keysym;    // X11 keysym
        int x, y;           // pointer position
        unsigned buttons;   // pointer buttons: 1 left, 2 middle, 4 right, 8 / 16 wheel up / down
    };

    ~VncServer() { stop(); }

    // Listens on HOST:PORT, :PORT or PORT (host 127.0.0.1 by default).
    // Display numbers below 100 mean port 5900 + n, as VNC viewers count.
    bool start(const std::string& spec, std::string& err) {
        std::string host = "127.0.0.1", port = spec;
        if (size_t c = spec.rfind(':'); c != std::string::npos) {
            if (c) host = spec.substr(0, c);
            port = spec.substr(c + 1);
        }
        char* e = nullptr;
        long p = strtol(port.c_str(), &e, 10);
        if (port.empty() || *e || p < 0 || p > 65535) { err = "-vnc wants [HOST:]PORT, not '" + spec + "'"; return false; }
        if (p < 100) p += 5900;
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_PASSIVE;
        if (getaddrinfo(host.c_str(), std::to_string(p).c_str(), &hints, &res) || !res) { err = "-vnc: cannot resolve " + host; return false; }
        lfd_ = socket(res->ai_family, SOCK_STREAM, 0);
        const int one = 1;
        if (lfd_ >= 0) setsockopt(lfd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (lfd_ < 0 || bind(lfd_, res->ai_addr, res->ai_addrlen) || listen(lfd_, 1)) {
            err = "-vnc: cannot listen on " + host + ":" + std::to_string(p) + ": " + strerror(errno);
            freeaddrinfo(res);
            if (lfd_ >= 0) close(lfd_);
            lfd_ = -1;
            return false;
        }
        freeaddrinfo(res);
        fcntl(lfd_, F_SETFD, FD_CLOEXEC);
        where_ = host + ":" + std::to_string(p);
        run_ = true;
        thr_ = std::thread([this] { loop(); });
        return true;
    }
    void stop() {
        if (!run_) return;
        run_ = false;
        if (thr_.joinable()) thr_.join();
        if (lfd_ >= 0) close(lfd_);
        lfd_ = -1;
    }
    const std::string& where() const { return where_; }
    bool connected() const { return connected_; }

    // From the simulator: the picture as RGB rows.
    void setFrame(unsigned w, unsigned h, std::vector<uint8_t>&& rgb) {
        std::lock_guard<std::mutex> g(mu_);
        if (w == w_ && h == h_ && rgb == rgb_) return;
        w_ = w; h_ = h;
        rgb_ = std::move(rgb);
        seq_++;
    }
    std::vector<Event> takeEvents() {
        std::lock_guard<std::mutex> g(mu_);
        std::vector<Event> e;
        e.swap(ev_);
        return e;
    }
    bool pending() const { return evCount_.load(std::memory_order_relaxed) != evTaken_; }
    void taken() { evTaken_ = evCount_.load(std::memory_order_relaxed); }

private:
    struct Fmt { unsigned bpp = 32, depth = 24; bool big = false, tc = true; unsigned rmax = 255, gmax = 255, bmax = 255, rs = 16, gs = 8, bs = 0; };

    void loop() {
        while (run_) {
            pollfd p{lfd_, POLLIN, 0};
            if (poll(&p, 1, 100) <= 0) continue;
            const int fd = accept(lfd_, nullptr, nullptr);
            if (fd < 0) continue;
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            const int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            connected_ = true;
            client(fd);
            connected_ = false;
            close(fd);
        }
    }

    // reads exactly n bytes, waiting while the server runs
    bool rd(int fd, void* b, size_t n) {
        uint8_t* p = static_cast<uint8_t*>(b);
        while (n) {
            pollfd q{fd, POLLIN, 0};
            const int r = poll(&q, 1, 100);
            if (!run_) return false;
            if (r <= 0) continue;
            const ssize_t k = recv(fd, p, n, 0);
            if (k <= 0) return false;
            p += k; n -= (size_t)k;
        }
        return true;
    }
    bool wr(int fd, const void* b, size_t n) {
        const uint8_t* p = static_cast<const uint8_t*>(b);
        while (n) {
            const ssize_t k = send(fd, p, n, MSG_NOSIGNAL);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) return false;
            p += k; n -= (size_t)k;
        }
        return true;
    }
    static void be16(std::vector<uint8_t>& o, unsigned v) { o.push_back((uint8_t)(v >> 8)); o.push_back((uint8_t)v); }
    static void be32(std::vector<uint8_t>& o, uint32_t v) { for (int s = 24; s >= 0; s -= 8) o.push_back((uint8_t)(v >> s)); }
    static unsigned g16(const uint8_t* p) { return (unsigned)p[0] << 8 | p[1]; }
    static uint32_t g32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

    void client(int fd) {
        // version
        const char ver[] = "RFB 003.008\n";
        char cv[13] = {};
        if (!wr(fd, ver, 12) || !rd(fd, cv, 12)) return;
        const int minor = (cv[8] - '0') * 100 + (cv[9] - '0') * 10 + (cv[10] - '0');
        if (memcmp(cv, "RFB 003.", 8) != 0) return;
        if (minor >= 7) {
            const uint8_t types[2] = {1, 1};  // one type: None
            uint8_t pick = 0;
            if (!wr(fd, types, 2) || !rd(fd, &pick, 1) || pick != 1) return;
            if (minor >= 8) { const uint8_t ok[4] = {0, 0, 0, 0}; if (!wr(fd, ok, 4)) return; }
        } else {
            const uint8_t none[4] = {0, 0, 0, 1};
            if (!wr(fd, none, 4)) return;
        }
        uint8_t shared = 0;
        if (!rd(fd, &shared, 1)) return;
        Fmt f;
        unsigned w, h;
        {
            std::lock_guard<std::mutex> g(mu_);
            w = w_ ? w_ : 640; h = h_ ? h_ : 480;
        }
        std::vector<uint8_t> o;
        be16(o, w); be16(o, h);
        o.insert(o.end(), {32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0});
        const std::string name = "mvplat";
        be32(o, (uint32_t)name.size());
        o.insert(o.end(), name.begin(), name.end());
        if (!wr(fd, o.data(), o.size())) return;

        bool want = false, full = true, desktopSize = false;
        unsigned sentW = w, sentH = h;
        uint64_t sentSeq = ~0ull;
        std::vector<uint8_t> last;  // the picture the client has (RGB)
        while (run_) {
            // send an update when one is asked for and there is something new
            if (want) {
                std::vector<uint8_t> cur;
                unsigned cw, ch;
                uint64_t seq;
                {
                    std::lock_guard<std::mutex> g(mu_);
                    seq = seq_; cw = w_ ? w_ : 640; ch = h_ ? h_ : 480;
                    if (seq != sentSeq || full) cur = rgb_;
                }
                if (seq != sentSeq || full) {
                    if (cur.size() != (size_t)cw * ch * 3) cur.assign((size_t)cw * ch * 3, 0);
                    std::vector<uint8_t> msg;
                    const bool resized = cw != sentW || ch != sentH;
                    if (resized) { full = true; last.clear(); }
                    std::vector<unsigned> rects;  // x, y, w, h
                    if (resized && desktopSize) { rects.insert(rects.end(), {0, 0, cw, ch, 1}); }
                    for (unsigned ty = 0; ty < ch; ty += 64)
                        for (unsigned tx = 0; tx < cw; tx += 64) {
                            const unsigned tw = std::min(64u, cw - tx), th = std::min(64u, ch - ty);
                            bool changed = full || last.size() != cur.size();
                            for (unsigned y = 0; !changed && y < th; y++)
                                changed = memcmp(&cur[((size_t)(ty + y) * cw + tx) * 3], &last[((size_t)(ty + y) * cw + tx) * 3], (size_t)tw * 3) != 0;
                            if (changed) rects.insert(rects.end(), {tx, ty, tw, th, 0});
                        }
                    if (!rects.empty()) {
                        msg.push_back(0); msg.push_back(0);
                        be16(msg, (unsigned)(rects.size() / 5));
                        for (size_t r = 0; r < rects.size(); r += 5) {
                            be16(msg, rects[r]); be16(msg, rects[r + 1]); be16(msg, rects[r + 2]); be16(msg, rects[r + 3]);
                            if (rects[r + 4]) { be32(msg, (uint32_t)-223); continue; }  // DesktopSize
                            be32(msg, 0);  // Raw
                            for (unsigned y = 0; y < rects[r + 3]; y++)
                                for (unsigned x = 0; x < rects[r + 2]; x++) {
                                    const uint8_t* s = &cur[((size_t)(rects[r + 1] + y) * cw + rects[r] + x) * 3];
                                    pixel(msg, f, s[0], s[1], s[2]);
                                }
                        }
                        if (!wr(fd, msg.data(), msg.size())) return;
                        want = false;
                    }
                    last.swap(cur);
                    sentSeq = seq; sentW = cw; sentH = ch;
                    full = false;
                }
            }
            // a message from the client
            pollfd q{fd, POLLIN, 0};
            const int r = poll(&q, 1, 30);
            if (r < 0) return;
            if (r == 0) continue;
            uint8_t t;
            if (!rd(fd, &t, 1)) return;
            uint8_t b[24];
            switch (t) {
                case 0:  // SetPixelFormat
                    if (!rd(fd, b, 19)) return;
                    f.bpp = b[3]; f.depth = b[4]; f.big = b[5]; f.tc = b[6];
                    f.rmax = g16(b + 7); f.gmax = g16(b + 9); f.bmax = g16(b + 11);
                    f.rs = b[13]; f.gs = b[14]; f.bs = b[15];
                    if (!f.tc || (f.bpp != 8 && f.bpp != 16 && f.bpp != 32)) f = Fmt{};  // colour maps: keep ours
                    full = true;
                    break;
                case 2: {  // SetEncodings
                    if (!rd(fd, b, 3)) return;
                    const unsigned n = g16(b + 1);
                    for (unsigned i = 0; i < n; i++) {
                        if (!rd(fd, b, 4)) return;
                        if ((int32_t)g32(b) == -223) desktopSize = true;
                    }
                    break;
                }
                case 3:  // FramebufferUpdateRequest
                    if (!rd(fd, b, 9)) return;
                    want = true;
                    if (!b[0]) full = true;
                    break;
                case 4: {  // KeyEvent
                    if (!rd(fd, b, 7)) return;
                    push({true, b[0] != 0, g32(b + 3), 0, 0, 0});
                    break;
                }
                case 5: {  // PointerEvent
                    if (!rd(fd, b, 5)) return;
                    const int x = (int)g16(b + 1), y = (int)g16(b + 3);
                            push({false, false, 0, x, y, b[0]});
                    break;
                }
                case 6: {  // ClientCutText: not used
                    if (!rd(fd, b, 7)) return;
                    uint32_t n = g32(b + 3);
                    while (n) { const uint32_t k = std::min<uint32_t>(n, sizeof b); if (!rd(fd, b, k)) return; n -= k; }
                    break;
                }
                default: return;  // a message this server does not know: the stream cannot be followed
            }
        }
    }
    static void pixel(std::vector<uint8_t>& o, const Fmt& f, uint8_t r, uint8_t g, uint8_t b) {
        const uint32_t v = (uint32_t)(r * f.rmax / 255) << f.rs | (uint32_t)(g * f.gmax / 255) << f.gs | (uint32_t)(b * f.bmax / 255) << f.bs;
        const unsigned n = f.bpp / 8;
        for (unsigned i = 0; i < n; i++) o.push_back((uint8_t)(v >> 8 * (f.big ? n - 1 - i : i)));
    }
    void push(const Event& e) {
        std::lock_guard<std::mutex> g(mu_);
        ev_.push_back(e);
        evCount_.fetch_add(1, std::memory_order_relaxed);
    }

    int lfd_ = -1;
    std::string where_;
    std::atomic<bool> run_{false}, connected_{false};
    std::thread thr_;
    std::mutex mu_;
    unsigned w_ = 0, h_ = 0;
    std::vector<uint8_t> rgb_;
    uint64_t seq_ = 0;
    std::vector<Event> ev_;
    std::atomic<uint64_t> evCount_{0};
    uint64_t evTaken_ = 0;
};

}  // namespace vp
