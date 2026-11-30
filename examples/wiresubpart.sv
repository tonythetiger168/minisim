// A port bound to a whole vector by a part select (.q(state[3:0])) is a
// copy like any other: msim -compile reads it through its source with the
// rest (msim.cpp substituteWires). Kept alone it would change a delta
// after the copies around it, and the state machine below, woken by its
// other input first, would read its new inputs with the old state and
// stop at "unknown state" (as OpenPiton's instruction-miss FSM did).
module dffw #(parameter W = 1) (input [W-1:0] din, input clk, output reg [W-1:0] q);
  always @(posedge clk) q <= din;
endmodule

module fsm (input [3:0] state, input adv, output reg [3:0] next);
  always @(adv or state) begin
    case (state)
      4'b0000: next = adv ? 4'b1000 : 4'b0000;
      4'b1000: next = 4'b0000;
      default: begin
        if ($time > 20) begin
          $display("unknown state %b at %0t", state, $time);
          $finish;
        end
        next = state;
      end
    endcase
  end
endmodule

module ctl (input clk, input rst, output [3:0] state);
  wire [3:0] st, nx;
  wire adv_ff, adv1, adv2;
  dffw #(4) sr (.din(rst ? 4'b0000 : nx[3:0]), .clk(clk), .q(st[3:0]));
  dffw #(1) af (.din(1'b1), .clk(clk), .q(adv_ff));
  assign adv1 = adv_ff;
  assign adv2 = adv1;
  fsm m (.state(st), .adv(adv2), .next(nx));
  assign state = st;
endmodule

module wiresubpart;
  reg clk = 0, rst = 1;
  initial #25 forever #5 clk = ~clk;   // the first edge after the check below starts
  wire [3:0] state;
  ctl c (.clk(clk), .rst(rst), .state(state));
  initial begin
    #37 rst = 0;
    #60 $display("state %b at %0t", state, $time);
    $finish;
  end
endmodule
