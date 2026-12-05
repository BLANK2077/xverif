`timescale 1ns/1ps

module apb_vip_fixture_top;
  import uvm_pkg::*;
  import svt_uvm_pkg::*;
  import svt_apb_uvm_pkg::*;
  import apb_vip_pkg::*;

  bit clk;
  bit rst_n;

  initial begin
    clk = 0;
    forever #5 clk = ~clk;
  end

  initial begin
    rst_n = 0;
    repeat (10) @(posedge clk);
    rst_n = 1;
  end

  svt_apb_if apb_if();
  assign apb_if.pclk = clk;
  assign apb_if.presetn = rst_n;

  // Aggregate-shape probes for the SIGNAL_NOT_LEAF contract tests.
  logic [1:0][7:0] packed2d;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) packed2d <= '0;
    else packed2d <= packed2d + 1;
  end
  apb_aggregate_probe aggregates (.clk(clk), .rst_n(rst_n));

  initial begin
    uvm_config_db#(virtual svt_apb_if)::set(
        null,
        "uvm_test_top.env.apb_system_env",
        "vif",
        apb_if
    );
    run_test();
  end

  initial begin
    $fsdbDumpfile("waves.fsdb");
    $fsdbDumpvars("+all");
    $fsdbDumpMDA(0, apb_vip_fixture_top);
  end

  initial begin
    #5ms;
    `uvm_fatal("TIMEOUT", "APB VIP fixture timeout")
  end
endmodule
