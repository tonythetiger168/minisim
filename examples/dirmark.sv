// Clocked registers stored at their NBA (codegen.hpp directNba) feed
// combinational logic run by activity (actQ): each store marks a change
// (PDM), and only the marked registers wake their readers.
module lane(input logic clk, input logic rst, input logic [7:0] seed, output logic [15:0] mix);
  logic [7:0] lfsr, slow, hold;
  logic [3:0] div;
  always_ff @(posedge clk)
    if (rst) lfsr <= seed; else lfsr <= {lfsr[6:0], lfsr[7] ^ lfsr[5] ^ lfsr[4] ^ lfsr[3]};
  always_ff @(posedge clk)
    if (rst) div <= 0; else div <= div + 1;
  // Changes once in 16 cycles: its readers sleep in between.
  always_ff @(posedge clk)
    if (rst) slow <= 8'h5a; else if (div == 4'hf) slow <= slow + lfsr;
  // Written every cycle with the value it already holds most of the time.
  always_ff @(posedge clk)
    if (rst) hold <= 0; else hold <= (div[3:2] == 2'b11) ? lfsr : hold;
  assign mix = {slow, 8'h0} ^ {8'h0, hold} ^ {lfsr, lfsr};
endmodule

module dirmark;
  logic clk = 0, rst = 1;
  logic [15:0] m0, m1, m2, m3;
  logic [31:0] acc;
  lane l0(clk, rst, 8'h1d, m0);
  lane l1(clk, rst, 8'h33, m1);
  lane l2(clk, rst, 8'h71, m2);
  lane l3(clk, rst, 8'hc5, m3);
  always_ff @(posedge clk) if (rst) acc <= 0; else acc <= {acc[30:0], acc[31]} ^ {m0 ^ m1, m2 + m3};
  always #5 clk = ~clk;
  initial begin
    repeat (3) @(posedge clk);
    rst <= 0;
    repeat (400) @(posedge clk);
    $display("acc=%h m0=%h m3=%h", acc, m0, m3);
    $finish;
  end
endmodule
