// rnm_pkg: real-number modelling (RNM) for msim (docs/RNM.md).
//
// Analog values as SystemVerilog reals on user-defined nettypes (IEEE
// 1800-2023 6.6.7): a net of one of these types takes any number of
// continuous drivers, and its resolution function combines them. A driver
// that drives `rnm_pkg::RNM_Z` is off (high impedance) and does not count;
// a net that no driver drives reads RNM_Z, which rnm_pkg::is_z() tells.
//
//   import rnm_pkg::*;
//   rnm_real v;           // one driver (more than one is an error)
//   rnm_sum  i;           // the drivers add up (currents into a node)
//   rnm_avg, rnm_max, rnm_min
package rnm_pkg;
  // High impedance: a quiet NaN with its own payload.
  localparam real RNM_Z = $bitstoreal(64'h7ff8_0000_0000_0d1e);
  function automatic bit is_z(real v);
    return v != v;   // NaN: only RNM_Z is ever driven
  endfunction

  // One active driver. More than one: an error, and the net reads their sum.
  function automatic real rnm_res_one(input real d[]);
    real r = RNM_Z;
    int n = 0;
    foreach (d[i])
      if (!is_z(d[i])) begin
        r = n ? r + d[i] : d[i];
        n++;
      end
    if (n > 1) $error("rnm_real: %0d drivers are on at once", n);
    return r;
  endfunction
  function automatic real rnm_res_sum(input real d[]);
    real r = RNM_Z;
    foreach (d[i]) if (!is_z(d[i])) r = is_z(r) ? d[i] : r + d[i];
    return r;
  endfunction
  function automatic real rnm_res_avg(input real d[]);
    real r = 0.0;
    int n = 0;
    foreach (d[i]) if (!is_z(d[i])) begin r += d[i]; n++; end
    return n ? r / n : RNM_Z;
  endfunction
  function automatic real rnm_res_max(input real d[]);
    real r = RNM_Z;
    foreach (d[i]) if (!is_z(d[i]) && (is_z(r) || d[i] > r)) r = d[i];
    return r;
  endfunction
  function automatic real rnm_res_min(input real d[]);
    real r = RNM_Z;
    foreach (d[i]) if (!is_z(d[i]) && (is_z(r) || d[i] < r)) r = d[i];
    return r;
  endfunction

  nettype real rnm_real with rnm_res_one;
  nettype real rnm_sum with rnm_res_sum;
  nettype real rnm_avg with rnm_res_avg;
  nettype real rnm_max with rnm_res_max;
  nettype real rnm_min with rnm_res_min;
endpackage
