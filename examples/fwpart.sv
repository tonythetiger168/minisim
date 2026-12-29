// Fields of more than 64 bits written into a very wide bus by comb logic
// (72-bit and 100-bit fields at odd offsets, crossing limbs). Each write
// compares and stores its own bits in place, not a copy of the whole bus.
// Before the first clock the fields are x (4-state runs); for the first
// cycles a process waits on the bus (@(bus)), which must see the changes. The hash
// must equal the interpreter's.
module fwpart;
  localparam int N = 9;
  logic clk = 0;
  logic [71:0] c_q [N];
  logic [99:0] d_q [3];
  logic [N*72+3*100+5-1:0] bus;
  for (genvar k = 0; k < N; k++) begin : g_px
    assign bus[5 + k*72 +: 72] = c_q[k];
  end
  for (genvar k = 0; k < 3; k++) begin : g_d
    assign bus[5 + N*72 + k*100 +: 100] = d_q[k];
  end
  assign bus[4:0] = c_q[0][4:0] ^ c_q[N-1][70:66];
  logic [31:0] fold;
  always_comb begin
    fold = 0;
    for (int i = 0; i < $bits(bus); i += 32) fold = {fold[26:0], fold[31:27]} ^ 32'(bus >> i);
  end
  logic [31:0] h = 0, r = 32'h9e3779b9, ev = 0;
  always @(posedge clk) h <= {h[28:0], h[31:29]} ^ fold;
  initial repeat (40) begin   // a waiter on the bus for the first cycles only
    @(bus);
    ev = ev + 1;
  end
  initial begin
    #1 $display("x before: %0d", $isunknown(bus));
    for (int k = 0; k < 300; k++) begin
      r = r ^ (r << 13); r = r ^ (r >> 17); r = r ^ (r << 5);
      // Most cycles change one field, some none (the same value again).
      if (r[3:0] != 0) c_q[r[7:4] % N] = {r[7:0], r, r ^ 32'(k)};
      if (r[9:8] == 0) d_q[r[11:10] % 3] = {r[3:0], r, ~r, r ^ 32'h55};
      if (k == 0) for (int i = 0; i < N; i++) c_q[i] = 72'(i) * 72'h123456789;
      if (k == 0) for (int i = 0; i < 3; i++) d_q[i] = 100'(i + 1) << 70;
      #1 clk = 1; #1 clk = 0;
    end
    $display("h=%08h ev=%0d", h, ev);
    $finish;
  end
endmodule
