// -x-assign 0 -x-initial 0 on Chisel-style Verilog (Rocket Chip's queues and
// TileLink monitors): a wide register read in slices that nothing writes
// yet, and a table read past its end. Both must be 0, as in Verilator,
// so the cycle domain runs in 2-state mode (tests/msim_compile.cmake
// checks MSIM_WHY4 names no signal).
module q(input clock, input reset, input en, input [7:0] d, output [2:0] op, output [3:0] sz, output v);
  reg [101:0] ram;
  reg full;
  always @(posedge clock) begin
    if (en & ~full) ram <= {94'h0, d};
    if (reset) full <= 1'b0; else if (en) full <= ~full;
  end
  assign op = ram[2:0];
  assign sz = ram[9:6];
  assign v = full;
endmodule
module xinit2state;
  reg clock = 0, reset = 1;
  reg [31:0] n;
  wire [2:0] op; wire [3:0] sz; wire v;
  q u(clock, reset, 1'b0, n[7:0], op, sz, v);
  wire [7:0] tbl [0:2];
  assign tbl[0] = 8'h11; assign tbl[1] = 8'h22; assign tbl[2] = 8'h33;
  wire [7:0] pick = tbl[n[1:0]];        // n[1:0] == 3: past the end
  wire [26:0] dec = 27'hFFF << {23'h0, sz};
  wire last = op[2] ? 1'b0 : ~dec[3];
  reg [7:0] acc;
  always #5 clock = ~clock;
  always @(posedge clock) begin
    if (reset) begin n <= 0; acc <= 0; end
    else begin n <= n + 1; acc <= acc + pick + {7'h0, last}; end
    if (n == 2000) begin $display("acc=%h pick=%h last=%b", acc, pick, last); $finish; end
  end
  initial #22 reset = 0;
endmodule
