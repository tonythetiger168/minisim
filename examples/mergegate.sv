// A net driven bit by bit from a generate loop, in a design that also has
// a gate primitive and a delayed continuous assign. The bit-by-bit net is
// merged into one value (msim.cpp mergePartialDrivers); the gate and the
// delayed assign keep their own drivers. OpenC910's SRAM write enables
// are such nets, and its testbench has `assign #1`: the merge used to be
// off for the whole design then.
module mergegate;
  reg clk = 0; always #5 clk = ~clk;
  reg [7:0] cyc = 0, a = 0; reg [15:0] chk = 0;
  wire [7:0] w; wire g; wire [7:0] d;
  for (genvar i = 0; i < 8; i++) begin : bits
    assign w[i] = a[i] ^ cyc[(i + 1) % 8];
  end
  and u_and(g, a[0], cyc[1]);
  assign #1 d = w + {7'd0, g};
  always @(posedge clk) begin
    cyc <= cyc + 1; a <= a * 5 + 3;
    chk <= chk * 7 + w + d + g;
  end
  always @(posedge clk) if (cyc == 40) begin $display("chk=%0d w=%0d d=%0d", chk, w, d); $finish; end
endmodule
