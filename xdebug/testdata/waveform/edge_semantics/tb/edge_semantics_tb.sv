`timescale 1ns/1ps

// Edge-semantics fixture: one deliberately weird clock per detection case.
//   clk       : clean 10ns clock starting at 0 (strict == level1 edges)
//   clk_gated : 10ns clock with a long gap (edge rank != time/period)
//   clk_x     : 0 -> 1 -> x -> 1 -> 0 (strict ignores x->1, level1 counts it)
//   clk_high0 : starts high at t0 (level1 counts the initial value as posedge)
module edge_semantics_tb;
  reg clk;
  reg clk_gated;
  reg clk_x;
  reg clk_high0;
  reg [7:0] data_a;
  reg [7:0] data_b;

  initial begin
    clk = 1'b0;
    forever #5 clk = ~clk;
  end

  initial begin
    clk_gated = 1'b0;
    #5   clk_gated = 1'b1;   // 5
    #10  clk_gated = 1'b0;   // 15
    #10  clk_gated = 1'b1;   // 25
    #10  clk_gated = 1'b0;   // 35
    #10  clk_gated = 1'b1;   // 45
    #10  clk_gated = 1'b0;   // 55
    #10  clk_gated = 1'b1;   // 65
    #300 clk_gated = 1'b0;   // 365
    forever #10 clk_gated = ~clk_gated;
  end

  initial begin
    clk_x = 1'b0;
    #50  clk_x = 1'b1;       // 50 : 0 -> 1
    #20  clk_x = 1'bx;       // 70 : 1 -> x
    #20  clk_x = 1'b1;       // 90 : x -> 1
    #20  clk_x = 1'b0;       // 110: 1 -> 0
    #10  clk_x = 1'b1;       // 120
    forever #10 clk_x = ~clk_x;
  end

  initial begin
    clk_high0 = 1'b1;        // t0 is high with no earlier value
    #10 clk_high0 = 1'b0;    // 10
    #10 clk_high0 = 1'b1;    // 20
    #10 clk_high0 = 1'b0;    // 30
    forever #10 clk_high0 = ~clk_high0;
  end

  initial begin
    data_a = 8'h00;
    data_b = 8'h00;
    forever begin
      @(posedge clk);
      #1 data_a = data_a + 8'h01;  // posedge + 1ns
      #4 data_b = data_b + 8'h01;  // posedge + 5ns
    end
  end

  initial begin
    $fsdbDumpfile("waves.fsdb");
    $fsdbDumpvars(0, edge_semantics_tb);
  end

  initial begin
    #1000 $finish;
  end
endmodule
