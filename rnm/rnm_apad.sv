// rnm_apad: an analog I/O pad (docs/RNM.md). The core-side node and the
// pin connect through RON; ESD diodes clamp the pin to VD above vdd and
// VD below vss, each a conductance GCLAMP once the pin would otherwise go
// past it. An ADC's input or a DAC's output reaches a package pin through
// it.
module rnm_apad import rnm_pkg::*; #(parameter real RON = 50.0, parameter real VD = 0.6,
                                      parameter real GCLAMP = 1.0)
  (inout rnm_elec core, inout rnm_elec pin, input real vdd, input real vss);
  rnm_res #(.R(RON)) ron (.a(core), .b(pin));
  rnm_elec_t dc = RNM_OFF;
  assign pin = dc;
  always @(pin.v or pin.g or pin.i or vdd or vss) begin
    // The pin's voltage without the clamp's own share.
    automatic real g = pin.g - dc.g;
    automatic real v = g > 0 ? (pin.v * pin.g - dc.g * dc.v - dc.i) / g : RNM_Z;
    automatic rnm_elec_t n = RNM_OFF;
    if (!is_z(v) && v > vdd + VD) n = '{vdd + VD, 0.0, GCLAMP};
    else if (!is_z(v) && v < vss - VD) n = '{vss - VD, 0.0, GCLAMP};
    if (n != dc) dc = n;
  end
endmodule
