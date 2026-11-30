// A combinational block written with nonblocking assignments and a full
// sensitivity list (OpenPiton's credit counters: always @(count_f or up
// or down) count_temp <= ...). msim -compile ranks it as comb logic, its
// writes made blocking as Verilator does (msim.cpp rotateAtStar), so the
// clocked block reading it stays in one clock group with the rest.
module combdly;
  reg clk = 0, rst = 1;
  reg [3:0] count_f;
  reg [3:0] count_temp;
  reg up, down;
  wire [3:0] count_plus_1 = count_f + 1'b1, count_minus_1 = count_f - 1'b1;
  always @(count_f or count_plus_1 or count_minus_1 or up or down)
    case ({up, down})
      2'b10: count_temp <= count_plus_1;
      2'b01: count_temp <= count_minus_1;
      default: count_temp <= count_f;
    endcase
  always @(posedge clk) count_f <= rst ? 4'd8 : count_temp;
  always #5 clk = ~clk;
  integer i;
  initial begin
    up = 0; down = 0;
    #12 rst = 0;
    for (i = 0; i < 30; i = i + 1) begin
      @(negedge clk) {up, down} = $random;
      $display("%0t count=%0d", $time, count_f);
    end
    $finish;
  end
endmodule
