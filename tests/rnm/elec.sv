// rnm_elec: a divider of two 1 k resistors on a 1 V source of 100 ohm, a
// current source into a 2 k load, a floating node, a source that switches
// off, and a DAC driving a pin through an analog pad (50 ohm) into a 1 k
// load, clamped by the ESD diodes when the supply drops (0.1 V + 0.6 V,
// through 1 S against the pad's 50 ohm: 0.705191). Each value is the
// hand-solved node equation.
//! args: ../../rnm/rnm_pkg.sv -y ../../rnm +libext+.sv -top tb
//> divider 0.476190 g 0.0019
//> isrc 2.000000
//> float z
//> off 0.000000
//> pad 0.952381
//> clamp 0.705191
//> errors=0
module tb;
  timeunit 1ns; timeprecision 1fs;
  import rnm_pkg::*;
  rnm_elec s, m, n, fl, p0, core, pin;
  assign s = rnm_vsrc(1.0, 100.0);
  rnm_res #(.R(1e3)) r1 (.a(s), .b(m));
  assign m = rnm_rload(1e3);
  assign n = rnm_isrc(1e-3);
  assign n = rnm_rload(2e3);
  rnm_res #(.R(5e3)) rf (.a(fl), .b(fl));
  rnm_elec_t sw = rnm_vsrc(0.5);
  assign p0 = sw;
  assign p0 = rnm_rload(1e3);
  // DAC -> pad -> 1 k load on the pin
  logic [3:0] code = 4'hf;
  rnm_real dv;
  real vdd = 1.0, vss = 0.0;
  rnm_dac #(.BITS(4), .VREFP(16.0 / 15.0)) dac (.code, .vout(dv));
  rnm_r2e drv (.v(dv), .e(core));
  rnm_apad pad (.core, .pin, .vdd, .vss);
  assign pin = rnm_rload(1e3);
  int errors = 0;
  initial begin
    #1 $display("divider %0.6f g %0.4f", m.v, m.g);
    $display("isrc %0.6f", n.v);
    $display("float %s", is_z(fl.v) ? "z" : "?");
    sw = RNM_OFF;
    #1 $display("off %0.6f", p0.v);
    $display("pad %0.6f", pin.v);
    vdd = 0.1;
    #1 $display("clamp %0.6f", pin.v);
    $display("errors=%0d", errors);
  end
endmodule
