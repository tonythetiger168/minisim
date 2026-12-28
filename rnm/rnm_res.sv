// rnm_res: a resistor between two rnm_elec nodes (docs/RNM.md). It drives
// each end with the other end's Thevenin source seen through R: the
// voltage the other node would have without this resistor, and the
// conductance of the rest of that node in series with 1/R. Each end is
// updated only when it moves by more than RELTOL, so a loop of resistors
// settles in a few zero-delay steps.
module rnm_res import rnm_pkg::*; #(parameter real R = 1e3, parameter real RELTOL = 1e-12)
  (inout rnm_elec a, inout rnm_elec b);
  rnm_elec_t da = RNM_OFF, db = RNM_OFF;
  assign a = da;
  assign b = db;
  localparam real G = 1.0 / R;
  // The node without this resistor's own share: take it out of the sums.
  function automatic rnm_elec_t through(rnm_elec_t n, rnm_elec_t own);
    automatic real g = n.g - own.g;
    automatic real v;
    if (g <= 0) return RNM_OFF;   // nothing else on that end: no current flows
    v = (n.v * n.g - own.g * own.v - own.i) / g;
    return '{v, 0.0, g * G / (g + G)};
  endfunction
  function automatic bit moved(rnm_elec_t x, rnm_elec_t y);
    return x.g != y.g || (x.v - y.v) > RELTOL * (1.0 + (x.v < 0 ? -x.v : x.v))
                      || (y.v - x.v) > RELTOL * (1.0 + (x.v < 0 ? -x.v : x.v));
  endfunction
  always @(a.v or a.g or a.i or b.v or b.g or b.i) begin
    automatic rnm_elec_t na = through(b, db), nb = through(a, da);
    if (moved(na, da)) da = na;
    if (moved(nb, db)) db = nb;
  end
endmodule
