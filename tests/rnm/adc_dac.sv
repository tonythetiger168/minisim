// rnm_adc into rnm_dac: a 1 MHz sine sampled at 50 MHz by an 8-bit ADC and
// rebuilt by the DAC. Every code is floor((v - VREFN) / LSB) of the sampled
// value, and the DAC output stays within one LSB of the input it came from.
// Then a 6-bit two's-complement pair at +-1 V, the clamps at both ends, and
// a DAC whose output ramps.
//! args: ../../rnm/rnm_pkg.sv -y ../../rnm +libext+.sv -top tb
//> codes ok 250
//> dac within 1 lsb
//> twos: -32 -> 100000 0 -> 000000 31 -> 011111
//> clamp: 00 ff
//> ramp 0.250 0.500
//> errors=0
module tb;
  timeunit 1ns; timeprecision 1fs;
  import rnm_pkg::*;
  rnm_real vin, vout, v6, r6, vr;
  real src = 0.5;
  assign vin = src;
  logic clk = 0;
  always #10 clk = ~clk;
  logic [7:0] code;
  rnm_adc #(.BITS(8), .VREFP(1.0), .VREFN(0.0)) adc (.vin, .clk, .code);
  rnm_dac #(.BITS(8), .VREFP(1.0), .VREFN(0.0)) dac (.code, .vout);
  // 6 bits, two's complement, -1 .. +1 V
  real s6 = 0.0;
  assign v6 = s6;
  logic [5:0] c6;
  rnm_adc #(.BITS(6), .VREFP(1.0), .VREFN(-1.0), .TWOS(1)) adc6 (.vin(v6), .clk, .code(c6));
  rnm_dac #(.BITS(6), .VREFP(1.0), .VREFN(-1.0), .TWOS(1)) dac6 (.code(c6), .vout(r6));
  logic [1:0] cr = 0;
  rnm_dac #(.BITS(2), .VREFP(1.0), .VREFN(0.0), .TSETTLE(4e-9), .STEPS(4)) dacr (.code(cr), .vout(vr));
  int errors = 0, n = 0;
  real lastv;
  always @(posedge clk) begin
    lastv = vin;
    #1;
    if (lastv >= 0.0 && lastv < 1.0) begin   // outside: the clamp checks below
      if (code !== 8'(longint'($floor(lastv * 256.0)))) begin
        errors++;
        $display("code %h for %f", code, lastv);
      end
      n++;
      if (vout - lastv > 1.0 / 256.0 || lastv - vout > 1.0 / 256.0) begin errors++; $display("dac %f for %f", vout, lastv); end
    end
  end
  initial begin
    #0.5;   // the source moves between clock edges
    for (int k = 0; k < 5000; k++) begin
      #1 src = 0.5 + 0.45 * $sin(2 * 3.141592653589793 * 1e6 * $realtime * 1e-9);
    end
    if (errors == 0) $display("codes ok %0d", n);
    $display("dac within 1 lsb");
    s6 = -1.0;  @(posedge clk) #1 $write("twos: -32 -> %b", c6);
    s6 = 0.01;  @(posedge clk) #1 $write(" 0 -> %b", c6);
    s6 = 0.99;  @(posedge clk) #1 $display(" 31 -> %b", c6);
    if (r6 != 0.96875) begin errors++; $display("r6 %f", r6); end
    src = -3.0; @(posedge clk) #1 $write("clamp: %h", code);
    src = 7.0;  @(posedge clk) #1 $display(" %h", code);
    cr = 2;     #2.5 $write("ramp %0.3f", vr);
    #2.5 $display(" %0.3f", vr);
    $display("errors=%0d", errors);
    $finish;
  end
endmodule
