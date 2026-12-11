class ahb_tb_env extends uvm_env;
  `uvm_component_utils(ahb_tb_env)

  svt_ahb_system_env ahb_system_env;

  function new(string name = "ahb_tb_env", uvm_component parent = null);
    super.new(name, parent);
  endfunction

  function void build_phase(uvm_phase phase);
    super.build_phase(phase);
    ahb_system_env = svt_ahb_system_env::type_id::create("ahb_system_env", this);
  endfunction
endclass
