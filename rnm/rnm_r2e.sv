// rnm_r2e: a real voltage onto an rnm_elec node, as a source of
// resistance R (0: ideal). A high-impedance input (RNM_Z) switches it off.
module rnm_r2e import rnm_pkg::*; #(parameter real R = 0.0)
  (input rnm_real v, inout rnm_elec e);
  assign e = is_z(v) ? RNM_OFF : rnm_vsrc(v, R);
endmodule
