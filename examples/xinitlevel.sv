// -x-initial 0: a level-sensitive always block runs once at time 0, as
// Verilator settles its combinational logic before the first edge. Every
// variable starts at 0, so when the block's inputs are reset to 0 none of
// them ever changes and the block would never run: OpenPiton's io_xbar
// output control (always @(current_route_f or planned_f) with nonblocking
// writes) kept its route masks at 0 and dropped the IOB's wake-up packet.
// tests/msim_compile.cmake checks the printed values in every mode.
module xinitlevel;
  reg clk = 0, rst = 1;
  reg [1:0] cur;
  reg planned;
  reg m0, m1, b0;
  reg [3:0] s;
  reg [7:0] acc;
  always @(cur or planned)        // nonblocking writes (COMBDLY in -compile)
    if (planned) begin m0 <= 0; m1 <= 1; end
    else begin m0 <= 1; m1 <= cur == 2'd0; end
  always @(cur or planned)        // blocking writes
    b0 = !planned && cur == 2'd0;
  always @* s = {2'b10, cur} + 4'd3;
  always @(posedge clk)
    if (rst) begin cur <= 0; planned <= 0; acc <= 0; end
    else acc <= acc + {m0, m1, b0} + s;
  always #5 clk = ~clk;
  initial begin
    #22 rst = 0;
    #50 $display("m0=%b m1=%b b0=%b s=%0d acc=%0d", m0, m1, b0, s, acc);
    $finish;
  end
endmodule
