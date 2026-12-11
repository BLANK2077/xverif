// APB master stimulus.
//
// The first ten accesses are the pinned functional headline: five writes
// (including one partial-strobe write) and five reads including the PSLVERR
// window. Everything after that is a deterministic bulk block that reaches the
// configured transaction budget while cycling PSTRB and PPROT so the waveform
// carries both security states.
class apb_vip_sequence extends svt_apb_master_base_sequence;
  `uvm_object_utils(apb_vip_sequence)

  int unsigned write_count;
  int unsigned read_count;
  int unsigned error_count;

  bit [31:0] headline_error_address = 32'hF0;

  function new(string name = "apb_vip_sequence");
    super.new(name);
    write_count = 0;
    read_count = 0;
    error_count = 0;
  endfunction

  virtual task body();
    int unsigned total_transactions = 5000;
    int unsigned bulk_transactions;
    bit [31:0] address;
    bit [31:0] data;
    bit [3:0] strobe;

    super.body();
    void'($value$plusargs("apb_num_trans=%0d", total_transactions));
    if (total_transactions < 10) total_transactions = 10;

    // ---- functional headline (byte-for-byte stable) ----
    apb_write(32'h00, 32'h1122_3344, 4'b1111, 0);
    apb_write(32'h04, 32'h5566_7788, 4'b1111, 0);
    apb_write(32'h08, 32'hA5A5_5A5A, 4'b1111, 0);
    apb_write(32'h0C, 32'hDEAD_BEEF, 4'b1111, 0);
    apb_write(32'h04, 32'h0000_ABCD, 4'b0011, 1);

    apb_read_check(32'h00, 32'h1122_3344, 1'b0, 1, 0);
    apb_read_check(32'h04, 32'h5566_ABCD, 1'b0, 1, 0);
    apb_read_check(32'h08, 32'hA5A5_5A5A, 1'b0, 1, 0);
    apb_read_check(32'h0C, 32'hDEAD_BEEF, 1'b0, 1, 0);
    apb_read_check(headline_error_address, 32'hBAD0_00F0, 1'b1, 0, 1);

    // ---- bulk block: reach the configured transaction budget ----
    bulk_transactions = total_transactions - 10;
    for (int unsigned index = 0; index < bulk_transactions; index++) begin
      address = 32'h4000 + ((index / 2) * 16);
      strobe = index % 4 == 0 ? 4'b1111 :
               index % 4 == 1 ? 4'b0011 :
               index % 4 == 2 ? 4'b1100 : 4'b1111;
      data = 32'hA000_0000 ^ (index * 32'h0001_0101);
      if (index % 2 == 0) begin
        apb_write(address, data, strobe, index % 4 >= 2);
      end else if (index % 97 == 1) begin
        apb_read_check(headline_error_address, 32'hBAD0_00F0, 1'b1, 0, 1);
      end else begin
        apb_read_check(address, 32'h0, 1'b0, 0, index % 4 >= 2);
      end
    end

    `uvm_info(
        "APB_FIXTURE",
        $sformatf(
            "APB VIP fixture completed: writes=%0d reads=%0d errors=%0d total=%0d",
            write_count,
            read_count,
            error_count,
            write_count + read_count
        ),
        UVM_LOW
    )
  endtask

  task apb_write(
      bit [31:0] address,
      bit [31:0] data,
      bit [3:0] pstrb,
      bit non_secure
  );
    svt_apb_master_transaction tr;
    tr = svt_apb_master_transaction::type_id::create("write_tr");
    tr.xact_type = svt_apb_transaction::WRITE;
    tr.address = address;
    tr.data = data;
    tr.pstrb = pstrb;
    tr.physical_mem_region = non_secure
        ? svt_apb_transaction::APB_NON_SECURE
        : svt_apb_transaction::APB_SECURE;
    tr.pprot1 = non_secure
        ? svt_apb_transaction::NON_SECURE
        : svt_apb_transaction::SECURE;
    start_item(tr);
    finish_item(tr);
    get_response(tr);
    write_count++;
  endtask

  task apb_read_check(
      bit [31:0] address,
      bit [31:0] expected,
      bit expected_error,
      bit check_data,
      bit non_secure
  );
    svt_apb_master_transaction tr;
    tr = svt_apb_master_transaction::type_id::create("read_tr");
    tr.xact_type = svt_apb_transaction::READ;
    tr.address = address;
    tr.physical_mem_region = non_secure
        ? svt_apb_transaction::APB_NON_SECURE
        : svt_apb_transaction::APB_SECURE;
    tr.pprot1 = non_secure
        ? svt_apb_transaction::NON_SECURE
        : svt_apb_transaction::SECURE;
    start_item(tr);
    finish_item(tr);
    get_response(tr);
    read_count++;

    if (tr.pslverr_enable !== expected_error) begin
      `uvm_error(
          "APB_FIXTURE",
          $sformatf(
              "error response mismatch address=0x%08h expected=%0b actual=%0b",
              address,
              expected_error,
              tr.pslverr_enable
          )
      )
    end
    if (expected_error) begin
      error_count++;
    end else if (check_data && tr.data !== expected) begin
      `uvm_error(
          "APB_FIXTURE",
          $sformatf(
              "read mismatch address=0x%08h expected=0x%08h actual=0x%08h",
              address,
              expected,
              tr.data
          )
      )
    end
  endtask
endclass
