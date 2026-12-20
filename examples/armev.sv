// `always @*` blocks whose inputs are private registers of the cycle
// domain: each arms (runs for the first time) only when one of its inputs
// changes, so an output keeps its initial value until then. Some inputs
// change early, one late, one never; one changes and changes back within
// the same time step. Run with -x-initial 0.
module armev;
    reg clk = 0;
    reg [7:0] cnt, late, never, blip;   // 0 at -x-initial 0
    reg [7:0] o_cnt = 8'h11, o_late = 8'h22, o_never = 8'h33, o_blip = 8'h44, o_mix = 8'h55;
    always @(posedge clk) begin
        cnt <= cnt + 1;
        if (cnt == 200) late <= 8'h7;
    end
    always @(posedge clk) blip <= blip;
    always @* o_cnt = cnt ^ 8'h3c;
    always @* o_late = late + 8'd9;
    always @* o_never = never + 8'd1;
    always @* o_blip = blip | 8'h80;
    always @* o_mix = late ^ never;
    reg [31:0] acc = 0;
    initial begin
        repeat (300) begin
            #5 clk = 1;
            #5 clk = 0;
            acc = acc * 33 + {o_cnt, o_late, o_never, o_blip} + o_mix;
        end
        $display("acc=%0d o=%h %h %h %h %h", acc, o_cnt, o_late, o_never, o_blip, o_mix);
        $finish;
    end
endmodule
