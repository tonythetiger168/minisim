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
//   rnm_elec e;           // voltage, current and conductance together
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

  // ---------------------------------------------------------------- rnm_elec
  // A node that knows its load. Each driver is a Norton source: it pushes
  // current i into the node plus g (v - V) for the node voltage V, so a
  // voltage source of resistance r is {v, 0, 1/r}, a current source {0, i, 0},
  // a resistor to ground {0, 0, 1/r} and a driver that is off {0, 0, 0}.
  // The node's value is V = (sum g v + sum i) / sum g, with i the sum of the
  // drivers' currents and g the total conductance (what a new load sees,
  // with V, as the Thevenin source of the rest). No conductance at all:
  // the node floats and v is RNM_Z.
  typedef struct {
    real v;   // volts
    real i;   // amperes into the node
    real g;   // siemens
  } rnm_elec_t;
  localparam real RNM_GIDEAL = 1e9;   // the conductance of an "ideal" source (1 nanohm)

  function automatic rnm_elec_t rnm_res_elec(input rnm_elec_t d[]);
    real gs = 0.0, ivs = 0.0, is = 0.0;
    foreach (d[k]) begin
      gs += d[k].g;
      ivs += d[k].g * d[k].v;
      is += d[k].i;
    end
    return '{gs > 0 ? (ivs + is) / gs : RNM_Z, is, gs};
  endfunction
  nettype rnm_elec_t rnm_elec with rnm_res_elec;

  function automatic rnm_elec_t rnm_vsrc(real v, real r = 0.0);
    return '{v, 0.0, r > 0 ? 1.0 / r : RNM_GIDEAL};
  endfunction
  function automatic rnm_elec_t rnm_isrc(real i);
    return '{0.0, i, 0.0};
  endfunction
  function automatic rnm_elec_t rnm_rload(real r, real vref = 0.0);   // a resistor to vref
    return '{vref, 0.0, 1.0 / r};
  endfunction
  localparam rnm_elec_t RNM_OFF = '{0.0, 0.0, 0.0};
endpackage
