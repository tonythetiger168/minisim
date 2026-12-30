// mplan rank -next (tests/mplan.cmake): easy fills its 4 bins with any seed,
// hard needs many seeds for its 256, so new seeds should all go to hard.
module cg_tb;
  bit [1:0] e; bit [7:0] h;
  covergroup cg_easy; coverpoint e { bins b[] = {[0:3]}; } endgroup
  covergroup cg_hard; coverpoint h { bins b[] = {[0:255]}; } endgroup
  cg_easy ce = new; cg_hard ch = new;
  initial begin
    if ($test$plusargs("HARD")) repeat (16) begin h = $urandom; ch.sample(); end
    else repeat (16) begin e = $urandom; ce.sample(); end
    $display("done");
    $finish;
  end
endmodule
