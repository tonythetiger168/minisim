// msim -compile also leaves out a constant part-select NBA (q[3:0] <= d,
// one bit per statement) that would not change those bits, when the
// register is written only by NBAs of one clocked process
// (msim.cpp soleNbaTargets, Sim::nbaKeepPart; MSIM_NONBASKIP=1: off).
// OpenPiton writes most of its flops bit by bit: 99% of those NBAs change
// nothing.
//  - p: one bit per statement (disjoint parts on one path): checked,
//  - h: halves of a 100-bit register: checked,
//  - o: overlapping parts on one path (a default, then an override of some
//    bits): left alone, the override must win even when it equals the old value,
//  - g: its process runs twice in one time slot (a clock glitch): the second
//    run's NBA equals the old bits but must replace the first run's.
module nbaskippart;
  reg clk = 0, clk2 = 0, d = 0;
  reg [3:0] cnt = 0;
  reg [7:0] p, o, g;
  reg [99:0] h;
  always @(posedge clk) begin p[0] <= cnt[0]; p[1] <= cnt[1]; p[2] <= cnt[2]; p[7:3] <= {5{cnt[3]}}; end
  always @(posedge clk) begin h[49:0] <= {48'h0, cnt[1:0]}; h[99:50] <= {cnt[3:2], 48'h1}; end
  always @(posedge clk) begin o[7:0] <= 8'hff; if (cnt[0]) o[3:0] <= 4'h0; end
  always @(posedge clk2) g[0] <= d;
  always @(posedge clk) cnt <= cnt + 4'd1;
  initial begin
    repeat (12) begin #5 clk = 1; #5 clk = 0; end
    #1 clk2 = 1; #1 clk2 = 0; d = 1;
    #1 clk2 = 1; #0 clk2 = 0; d = 0; #0 clk2 = 1;
    #1 $display("p=%h o=%h g0=%b h=%h (g0: want 0)", p, o, g[0], h);
    $finish;
  end
  always @(p or o or h) $display("%0t p=%h o=%h h=%h", $time, p, o, h);
endmodule
