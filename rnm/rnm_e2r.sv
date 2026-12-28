// rnm_e2r: an rnm_elec node's voltage as a real (RNM_Z while it floats).
module rnm_e2r import rnm_pkg::*; (inout rnm_elec e, output rnm_real v);
  assign v = e.v;
endmodule
