`timescale 1ns/1ps

module ahb_vip_fixture_top;
  import uvm_pkg::*;
  import svt_uvm_pkg::*;
  import svt_ahb_uvm_pkg::*;
  import ahb_vip_pkg::*;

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

  svt_ahb_if ahb_if();
  assign ahb_if.hclk = clk;
  assign ahb_if.hresetn = rst_n;

  ahb_dut_wrapper wrapper (.clk(clk), .rst_n(rst_n), .ahb_if(ahb_if));

  initial begin
    uvm_config_db#(svt_ahb_vif)::set(
        null,
        "uvm_test_top.env.ahb_system_env",
        "vif",
        ahb_if
    );
    run_test();
  end

  initial begin
    $fsdbDumpfile("waves.fsdb");
    $fsdbDumpvars("+all");
    $fsdbDumpMDA(0, ahb_vip_fixture_top);
  end

  initial begin
    #5ms;
    `uvm_fatal("TIMEOUT", "AHB VIP fixture timeout")
  end
endmodule
