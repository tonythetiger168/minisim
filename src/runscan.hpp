// msim's run-state scanner, shared by msim and a compiled simv (msim
// -compile passes simv -runstate FILE, and simv writes what it saw there).
#pragma once
#include <cstdio>
#include <fstream>
#include <streambuf>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace runres {

struct Result {
    std::string path;              // -result FILE
    bool uvmStatus = false;        // -uvm-error-status
    bool limitStatus = false;      // -maxtime-status
    int phase = 0;                 // 0: options and compilation, 1: simulation started, 2: simulation ended
    bool compiledMode = false;     // -compile: the run's output is not read here
    bool scanned = false;          // standard output was read
    long long msg[4] = {0, 0, 0, 0};   // UVM_INFO, UVM_WARNING, UVM_ERROR, UVM_FATAL messages seen
    long long sum[4] = {-1, -1, -1, -1};   // the report summary's counts, -1 until printed
    bool limitHit = false;         // -maxtime stopped the run
    bool finishCalled = false;     // $finish (or $fatal) ended the run
    int fatalStatus = 0;           // $fatal's status, 0 when not called
    std::string endTime;           // simulation time at the end, with its unit
    long long count(int k) const { return sum[k] >= 0 ? sum[k] : msg[k]; }
    bool uvmFailed() const { return count(2) > 0 || count(3) > 0; }
};
inline Result& R() { static Result r; return r; }

// A stream buffer in front of std::cout: passes everything on and looks at
// the start of each line.
struct ScanBuf : std::streambuf {
    std::streambuf* out = nullptr;
    std::string line;   // the current line, up to its first 64 characters
    bool full = false;
    void endLine() {
        static const char* sev[4] = {"UVM_INFO", "UVM_WARNING", "UVM_ERROR", "UVM_FATAL"};
        for (int k = 0; k < 4; k++) {
            size_t n = std::char_traits<char>::length(sev[k]);
            if (line.compare(0, n, sev[k]) != 0 || line.size() == n) continue;
            char c = line[n];
            if (c != ' ' && c != '\t') continue;
            size_t p = line.find_first_not_of(" \t", n);
            if (p != std::string::npos && line[p] == ':') {   // the summary: "UVM_ERROR :    2"
                size_t q = line.find_first_not_of(" \t", p + 1);
                if (q != std::string::npos && std::isdigit((unsigned char)line[q]))
                    R().sum[k] = std::atoll(line.c_str() + q);
            } else R().msg[k]++;
        }
        line.clear();
        full = false;
    }
    void take(const char* s, std::streamsize n) {
        for (std::streamsize i = 0; i < n; i++) {
            if (s[i] == '\n') { endLine(); continue; }
            if (!full) {
                line.push_back(s[i]);
                full = line.size() >= 64;
            }
        }
    }
    int_type overflow(int_type c) override {
        if (traits_type::eq_int_type(c, traits_type::eof())) return out->pubsync() == 0 ? 0 : traits_type::eof();
        char ch = traits_type::to_char_type(c);
        take(&ch, 1);
        return out->sputc(ch);
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        take(s, n);
        return out->sputn(s, n);
    }
    int sync() override { return out->pubsync(); }
};

// Start reading standard output (at the start of simulation).
inline void scanStdout() {
    static ScanBuf buf;
    if (buf.out) return;
    buf.out = std::cout.rdbuf();
    std::cout.rdbuf(&buf);
    R().scanned = true;
}

// "250ns" from a time in ticks and the tick ("1ns", "10ps").
inline std::string timeText(uint64_t t, const std::string& tick) {
    size_t d = 0;
    while (d < tick.size() && std::isdigit((unsigned char)tick[d])) d++;
    uint64_t mult = d ? std::stoull(tick.substr(0, d)) : 1;
    return std::to_string(t * mult) + tick.substr(d);
}

// simv -runstate FILE: the counts and the end of the run, for msim.
inline bool writeState(const std::string& path) {
    const Result& r = R();
    std::ofstream f(path);
    f << "msimrun 1\n";
    for (int k = 0; k < 4; k++) f << r.msg[k] << " " << r.sum[k] << "\n";
    f << r.finishCalled << " " << r.limitHit << " " << r.fatalStatus << "\n" << r.endTime << "\n";
    return (bool)f;
}
inline bool readState(const std::string& path) {
    Result& r = R();
    std::ifstream f(path);
    std::string tag;
    int ver = 0;
    if (!(f >> tag >> ver) || tag != "msimrun" || ver != 1) return false;
    Result t;
    for (int k = 0; k < 4; k++) if (!(f >> t.msg[k] >> t.sum[k])) return false;
    if (!(f >> t.finishCalled >> t.limitHit >> t.fatalStatus)) return false;
    f >> std::ws;
    std::getline(f, t.endTime);
    for (int k = 0; k < 4; k++) { r.msg[k] = t.msg[k]; r.sum[k] = t.sum[k]; }
    r.finishCalled = t.finishCalled;
    r.limitHit = t.limitHit;
    r.fatalStatus = t.fatalStatus;
    r.endTime = t.endTime;
    r.scanned = true;
    return true;
}

}  // namespace runres
