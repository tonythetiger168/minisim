// A testbench's clocked $display prints a port that copies 64 bits of a
// queue RAM's read data (firtool's Queue2 and ram_2x73, as in Rocket
// Chip). The read data is cut into private pieces in the cycle domain, and
// the copy is read at its source elsewhere, but the kernel prints from
// S.sigs, so the $display keeps naming the copy. Run with -x-assign 0
// -x-initial 0.
module ram_2x73(input R0_addr, R0_en, R0_clk, output [72:0] R0_data, input W0_addr, W0_en, W0_clk, input [72:0] W0_data);
  reg [72:0] Memory[0:1];
  always @(posedge W0_clk) if (W0_en & 1'h1) Memory[W0_addr] <= W0_data;
  assign R0_data = R0_en ? Memory[R0_addr] : 73'bx;
endmodule
module q(input clock, input reset, input io_enq_valid, input [63:0] io_enq_bits_data, input [7:0] io_enq_bits_strb, input io_enq_bits_last,
         input io_deq_ready, output io_deq_valid, output [63:0] io_deq_bits_data, output [7:0] io_deq_bits_strb, output io_deq_bits_last);
  wire [72:0] _ram_ext_R0_data;
  reg wrap, wrap_1, maybe_full;
  wire ptr_match = wrap == wrap_1;
  wire empty = ptr_match & ~maybe_full;
  wire full = ptr_match & maybe_full;
  wire do_enq = ~full & io_enq_valid;
  wire do_deq = io_deq_ready & ~empty;
  always @(posedge clock)
    if (reset) begin wrap <= 0; wrap_1 <= 0; maybe_full <= 0; end
    else begin
      if (do_enq) wrap <= wrap - 1'h1;
      if (do_deq) wrap_1 <= wrap_1 - 1'h1;
      if (~(do_enq == do_deq)) maybe_full <= do_enq;
    end
  ram_2x73 ram_ext(.R0_addr(wrap_1), .R0_en(1'h1), .R0_clk(clock), .R0_data(_ram_ext_R0_data), .W0_addr(wrap), .W0_en(do_enq), .W0_clk(clock),
                   .W0_data({io_enq_bits_last, io_enq_bits_strb, io_enq_bits_data}));
  assign io_deq_valid = ~empty;
  assign io_deq_bits_data = _ram_ext_R0_data[63:0];
  assign io_deq_bits_strb = _ram_ext_R0_data[71:64];
  assign io_deq_bits_last = _ram_ext_R0_data[72];
endmodule
module th(input clock, input reset, output [63:0] w_bits_data_o);
  wire [63:0] _ldut_w_bits_data; wire v; wire [7:0] s; wire l;
  reg [63:0] acc; reg [7:0] cnt;
  always @(posedge clock) if (reset) begin acc <= 1; cnt <= 0; end else begin cnt <= cnt + 1; acc <= acc * 64'd6364136223846793005 + (v ? _ldut_w_bits_data + s + l : 0); end
  q u(.clock(clock), .reset(reset), .io_enq_valid(cnt[0]), .io_enq_bits_data(acc), .io_enq_bits_strb(acc[15:8]), .io_enq_bits_last(acc[3]),
      .io_deq_ready(cnt[1]), .io_deq_valid(v), .io_deq_bits_data(_ldut_w_bits_data), .io_deq_bits_strb(s), .io_deq_bits_last(l));
endmodule
module widecopy;
  reg clock = 0, reset = 1; integer cyc = 0;
  th th(.clock(clock), .reset(reset), .w_bits_data_o());
  always #1 clock = ~clock;
  always @(posedge clock) begin cyc <= cyc + 1; if (cyc == 3) reset <= 0;
    if (cyc == 1000) begin $display("DONE result=%h cycles=%0d", th._ldut_w_bits_data, cyc); $finish; end end
endmodule
