// A net driven bit by bit from a generate loop, in a design that also has
// a gate primitive and a delayed continuous assign. The bit-by-bit net is
// merged into one value (msim.cpp mergePartialDrivers); the gate and the
// delayed assign keep their own drivers. OpenC910's SRAM write enables
// are such nets, and its testbench has `assign #1`: the merge used to be
// off for the whole design then. t has a constant field next to computed
// ones, as C910's dispatch buses do.
module mergegate;
  reg clk = 0; always #5 clk = ~clk;
  reg [7:0] cyc = 0, a = 0; reg [15:0] chk = 0;
  wire [7:0] w; wire g; wire [7:0] d; wire [11:0] t;
  assign t[3:0] = 4'd9;
  assign t[11:4] = w ^ a;
  for (genvar i = 0; i < 8; i++) begin : bits
    assign w[i] = a[i] ^ cyc[(i + 1) % 8];
  end
  and u_and(g, a[0], cyc[1]);
  assign #1 d = w + {7'd0, g};
  always @(posedge clk) begin
    cyc <= cyc + 1; a <= a * 5 + 3;
    chk <= chk * 7 + w + d + g + t;
  end
  always @(posedge clk) if (cyc == 40) begin $display("chk=%0d w=%0d d=%0d t=%0d", chk, w, d, t); $finish; end
endmodule
