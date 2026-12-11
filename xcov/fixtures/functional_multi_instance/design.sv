module top;
  logic clk = 0;
  logic [7:0] d_same1, d_same2, d_small, d_big;

  covergroup cg_same(ref logic [7:0] d) @(posedge clk);
    option.per_instance = 1;
    cp_d: coverpoint d {
      bins b0 = {0};
      bins b1 = {1};
      bins b2 = {2};
      bins b3 = {3};
    }
  endgroup
  covergroup cg_small @(posedge clk);
    option.per_instance = 1;
    cp_d: coverpoint d_small {
      bins b0 = {0};
      bins b1 = {1};
    }
  endgroup
  covergroup cg_big @(posedge clk);
    option.per_instance = 1;
    cp_d: coverpoint d_big {
      bins b[] = {[0:7]};
    }
  endgroup

  cg_same  same1 = new(d_same1);
  cg_same  same2 = new(d_same2);
  cg_small small_i = new;
  cg_big   big_i   = new;

  a_clk_alive: assert property (@(posedge clk) 1'b1);

  always #5 clk = ~clk;

  initial begin
    d_same1 = 0; d_same2 = 0; d_small = 0; d_big = 0;
    @(negedge clk);
    d_same2 = 1; d_big = 1;
    @(negedge clk);
    d_same2 = 2; d_big = 2;
    @(negedge clk);
    d_big = 3;
    @(negedge clk);
    d_big = 4;
    @(negedge clk);
    d_big = 5;
    @(negedge clk);
    d_big = 6;
    repeat (3) @(negedge clk);
    $finish;
  end
endmodule
