// msim's verdict for one run, for regression scripts (included by msim.cpp).
//
// - UVM report counts: msim reads its own standard output as it is written
//   and counts the UVM_INFO / UVM_WARNING / UVM_ERROR / UVM_FATAL messages.
//   When the report server prints its summary ("UVM_ERROR :    2"), the
//   summary's numbers are used instead, since a report catcher can demote
//   or drop messages.
// - -uvm-error-status: exit status 3 when that count of UVM_ERROR or
//   UVM_FATAL is above zero (and nothing gave a non-zero status first).
// - -maxtime: when the limit stops a run that still has events pending,
//   msim says so on standard error; with -maxtime-status it also exits
//   with status 4 (without it the status stays 0, as before).
// - -compile: simv scans its own standard output the same way and writes
//   what it saw to a file msim reads back (-runstate, runscan.hpp), so the
//   counts, $finish and -maxtime are known in both modes. When simv dies
//   before writing it, the counts are unknown: "uvm" is null, not zeros.
// - -result FILE: a JSON object with the verdict and each cause on its own.
#pragma once
#include "runscan.hpp"

namespace runres {

inline std::string jsonStr(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += c;
    }
    return o + "\"";
}

// The final exit status from the one main returned, and the -result file.
inline int finish(int rc) {
    Result& r = R();
    if (r.phase >= 1) std::cout.flush();
    if (rc == 0 && r.phase == 2 && r.uvmStatus && r.scanned && r.uvmFailed()) rc = 3;
    if (rc == 0 && r.limitHit && r.limitStatus) rc = 4;
    if (r.path.empty()) return rc;
    std::string status;
    if (r.phase == 0) status = rc == 0 ? "pass" : rc == 2 ? "usage_error" : "compile_error";
    else if (r.fatalStatus) status = "fatal";
    else if (r.scanned && r.uvmFailed()) status = "uvm_error";
    else if (r.limitHit) status = "timeout";
    else status = rc == 0 ? "pass" : "error";
    std::ofstream f(r.path);
    if (!f) {
        std::cerr << "msim: cannot write " << r.path << "\n";
        return rc ? rc : 1;
    }
    auto b = [](bool v) { return v ? "true" : "false"; };
    f << "{\n"
      << "  \"tool\": \"msim\",\n"
      << "  \"version\": " << jsonStr(MINISIM_VERSION) << ",\n"
      << "  \"status\": \"" << status << "\",\n"
      << "  \"exit_status\": " << rc << ",\n"
      << "  \"compile_error\": " << b(r.phase == 0 && rc != 0 && rc != 2) << ",\n"
      << "  \"simulated\": " << b(r.phase >= 1) << ",\n"
      << "  \"fatal\": " << b(r.fatalStatus != 0) << ",\n"
      << "  \"finish_called\": " << b(r.finishCalled) << ",\n"
      << "  \"maxtime_reached\": " << b(r.limitHit) << ",\n"
      << "  \"end_time\": " << (r.endTime.empty() ? std::string("null") : jsonStr(r.endTime)) << ",\n";
    if (r.scanned) {
        f << "  \"uvm\": {\"info\": " << r.count(0) << ", \"warning\": " << r.count(1) << ", \"error\": " << r.count(2)
          << ", \"fatal\": " << r.count(3) << ", \"summary_seen\": " << b(r.sum[2] >= 0) << "}\n";
    } else f << "  \"uvm\": null\n";
    f << "}\n";
    return rc;
}

}  // namespace runres
