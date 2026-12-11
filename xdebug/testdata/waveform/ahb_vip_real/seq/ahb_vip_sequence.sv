// AHB master stimulus.
//
// The first fifteen transfers are the pinned functional headline: five single
// writes, one INCR4 write, five single reads and one ERROR read. The remaining
// transfers form a deterministic bulk block that reaches the configured budget
// while cycling burst type, transfer size, protection and security.
class ahb_vip_sequence extends svt_ahb_master_transaction_base_sequence;
  `uvm_object_utils(ahb_vip_sequence)

  int unsigned write_count;
  int unsigned read_count;
  int unsigned error_count;

  function new(string name = "ahb_vip_sequence");
    super.new(name);
    write_count = 0;
    read_count = 0;
    error_count = 0;
  endfunction

  virtual task body();
    int unsigned total_transfers = 5000;
    int unsigned bulk;
    bit [31:0] address;
    bit [31:0] data;
    bit [2:0] burst;
    bit [2:0] size;

    super.body();
    void'($value$plusargs("ahb_num_trans=%0d", total_transfers));
    if (total_transfers < 15) total_transfers = 15;

    // ---- functional headline ----
    ahb_single(1, 32'h00, 32'h1122_3344, 0);
    ahb_single(1, 32'h04, 32'h5566_7788, 0);
    ahb_single(1, 32'h08, 32'hA5A5_5A5A, 0);
    ahb_single(1, 32'h0C, 32'hDEAD_BEEF, 0);
    ahb_single(0, 32'h00, 32'h0, 0);
    ahb_single(0, 32'h04, 32'h0, 0);
    ahb_single(0, 32'h08, 32'h0, 0);
    ahb_single(0, 32'h0C, 32'h0, 0);
    ahb_single(0, 32'hF0, 32'h0, 1);
    ahb_burst(1, 32'h20, svt_ahb_transaction::INCR4, 32'h1, 0);
    // INCR4 produces four transfers; the remaining headline reads fill the
    // pinned fifteen-transfer block.
    ahb_single(0, 32'h20, 32'h0, 0);
    // Protocol coverage block: transfer sizes and additional burst types.
    ahb_single_sized(1, 32'h30, 32'hAB, svt_ahb_transaction::BURST_SIZE_8BIT, 0);
    ahb_single_sized(1, 32'h34, 32'hABCD, svt_ahb_transaction::BURST_SIZE_16BIT, 0);
    ahb_burst_n(1, 32'h40, svt_ahb_transaction::INCR8, 8, 32'h1, 1);
    ahb_burst_n(1, 32'h60, svt_ahb_transaction::WRAP4, 4, 32'h2, 0);

    bulk = total_transfers > (write_count + read_count)
        ? total_transfers - (write_count + read_count) : 0;
    for (int unsigned index = 0; index < bulk; index++) begin
      address = 32'h8000 + ((index / 2) * 16);
      data = 32'hB000_0000 ^ (index * 32'h0001_0101);
      if (index % 2 == 0) begin
        ahb_single(1, address, data, index % 4 >= 2);
      end else if (index % 97 == 1) begin
        ahb_single(0, 32'hF0, 32'h0, 1);
      end else begin
        ahb_single(0, address, 32'h0, index % 4 >= 2);
      end
    end

    `uvm_info(
        "AHB_FIXTURE",
        $sformatf(
            "AHB VIP fixture completed: writes=%0d reads=%0d errors=%0d total=%0d",
            write_count,
            read_count,
            error_count,
            write_count + read_count
        ),
        UVM_LOW
    )
  endtask

  task ahb_single(
      bit is_write,
      bit [31:0] address,
      bit [31:0] data,
      bit non_secure
  );
    svt_ahb_master_transaction tr;
    tr = svt_ahb_master_transaction::type_id::create("tr");
    tr.xact_type = is_write ? svt_ahb_transaction::WRITE
                            : svt_ahb_transaction::READ;
    tr.addr = address;
    tr.burst_type = svt_ahb_transaction::SINGLE;
    tr.burst_size = svt_ahb_transaction::BURST_SIZE_32BIT;
    tr.data = new[1];
    tr.data[0] = data;
    tr.cfg = cfg;
    set_security(tr, non_secure);
    start_item(tr);
    finish_item(tr);
    get_response(tr);
    if (tr.response_type == svt_ahb_transaction::ERROR) error_count++;
    if (is_write) write_count++; else read_count++;
  endtask

  task ahb_burst(
      bit is_write,
      bit [31:0] address,
      bit [2:0] bt,
      bit [31:0] first_data,
      bit non_secure
  );
    ahb_burst_n(is_write, address, bt, 4, first_data, non_secure);
  endtask

  task ahb_burst_n(
      bit is_write,
      bit [31:0] address,
      bit [2:0] bt,
      int unsigned beats,
      bit [31:0] first_data,
      bit non_secure
  );
    svt_ahb_master_transaction tr;
    tr = svt_ahb_master_transaction::type_id::create("tr");
    tr.cfg = cfg;
    set_security(tr, non_secure);
    // Let the VIP derive burst_length, data sizing and busy-cycle arrays from
    // the burst type instead of hand-populating derived fields.
    if (!tr.randomize() with {
          xact_type == (is_write ? svt_ahb_transaction::WRITE
                                 : svt_ahb_transaction::READ);
          addr == address;
          burst_type == bt;
          burst_size == svt_ahb_transaction::BURST_SIZE_32BIT;
        }) begin
      `uvm_fatal("AHB_FIXTURE", "Unable to randomize burst transaction")
    end
    start_item(tr);
    finish_item(tr);
    get_response(tr);
    if (is_write) write_count += beats; else read_count += beats;
  endtask

  task ahb_single_sized(
      bit is_write,
      bit [31:0] address,
      bit [31:0] data,
      bit [2:0] size,
      bit non_secure
  );
    svt_ahb_master_transaction tr;
    tr = svt_ahb_master_transaction::type_id::create("tr");
    tr.xact_type = is_write ? svt_ahb_transaction::WRITE
                            : svt_ahb_transaction::READ;
    tr.addr = address;
    tr.burst_type = svt_ahb_transaction::SINGLE;
    tr.burst_size = size;
    tr.data = new[1];
    tr.data[0] = data;
    tr.cfg = cfg;
    set_security(tr, non_secure);
    start_item(tr);
    finish_item(tr);
    get_response(tr);
    if (tr.response_type == svt_ahb_transaction::ERROR) error_count++;
    if (is_write) write_count++; else read_count++;
  endtask

  function void set_security(svt_ahb_master_transaction tr, bit non_secure);
    tr.nonsec_trans = non_secure
        ? svt_ahb_transaction::NONSECURE_TRANSFER
        : svt_ahb_transaction::SECURE_TRANSFER;
  endfunction
endclass
