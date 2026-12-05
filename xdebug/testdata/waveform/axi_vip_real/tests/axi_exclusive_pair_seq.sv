`ifndef GUARD_AXI_EXCLUSIVE_PAIR_SEQ_SV
`define GUARD_AXI_EXCLUSIVE_PAIR_SEQ_SV

//=======================================================================
// Exclusive access sequence.
//
// Emits protocol-legal exclusive read/write pairs: a single beat, a
// power-of-two total size, a non-cacheable attribute and an address aligned to
// the transfer size. Each read is immediately followed by a write to the same
// address so the VIP exclusive monitor can complete the pair.
//=======================================================================
class axi_exclusive_pair_seq extends svt_axi_master_base_sequence;

  `uvm_object_utils(axi_exclusive_pair_seq)

  int num_ids = 16;
  int pairs_per_id = 2;
  bit [31:0] base_addr = 32'h0001_0000;

  function new(string name = "axi_exclusive_pair_seq");
    super.new(name);
  endfunction

  virtual task body();
    svt_axi_master_transaction xact;
    bit [31:0] addr;
    integer status;

    for (int id = 0; id < num_ids; id++) begin
      for (int pair = 0; pair < pairs_per_id; pair++) begin
        addr = base_addr + (id * 64) + (pair * 8);

        xact = svt_axi_master_transaction::type_id::create(
            $sformatf("excl_read_%0d_%0d", id, pair));
        xact.set_cfg(cfg);
        status = xact.randomize() with {
          xact_type == svt_axi_transaction::READ;
          id == local::id;
          addr == local::addr;
          burst_length == 1;
          burst_type == svt_axi_transaction::INCR;
          burst_size == svt_axi_transaction::BURST_SIZE_64BIT;
          atomic_type == svt_axi_transaction::EXCLUSIVE;
          cache_type == 4'b0000;
          data.size() == 1;
          rresp.size() == 1;
          rready_delay.size() == 1;
          addr_valid_delay == 0;
          foreach (rready_delay[j]) rready_delay[j] == 0;
        };
        if (!status)
          `uvm_fatal("EXCL_SEQ", "Exclusive read randomization failed")
        start_item(xact);
        finish_item(xact);
        get_response(xact);

        xact = svt_axi_master_transaction::type_id::create(
            $sformatf("excl_write_%0d_%0d", id, pair));
        xact.set_cfg(cfg);
        status = xact.randomize() with {
          xact_type == svt_axi_transaction::WRITE;
          id == local::id;
          addr == local::addr;
          burst_length == 1;
          burst_type == svt_axi_transaction::INCR;
          burst_size == svt_axi_transaction::BURST_SIZE_64BIT;
          atomic_type == svt_axi_transaction::EXCLUSIVE;
          cache_type == 4'b0000;
          data.size() == 1;
          wstrb.size() == 1;
          wvalid_delay.size() == 1;
          addr_valid_delay == 0;
          data_before_addr == 0;
          foreach (wvalid_delay[j]) wvalid_delay[j] == 0;
          foreach (wstrb[j]) wstrb[j] == 8'hFF;
        };
        if (!status)
          `uvm_fatal("EXCL_SEQ", "Exclusive write randomization failed")
        start_item(xact);
        finish_item(xact);
        get_response(xact);
      end
    end
  endtask
endclass

`endif
