TOP              ?= top
MODE             ?= regression
TC               ?= directed_test
VCS              ?= vcs
SEED             ?= 11
VERBOSITY        ?= UVM_LOW

SVT_VIP_INCDIR    ?= $(SVT_AMBA_VIP_HOME)/sverilog/include
SVT_VIP_SRCDIR    ?= $(SVT_AMBA_VIP_HOME)/sverilog/src/vcs
SVT_COMMON_INCDIR ?= $(SVT_COMMON_HOME)/sverilog/include
SVT_COMMON_SRCDIR ?= $(SVT_COMMON_HOME)/sverilog/src/vcs

ROOT_DIR    := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
OUT_DIR     ?= $(ROOT_DIR)/out
DESIGN_DIR  := $(OUT_DIR)/design
TB_DIR      := $(DESIGN_DIR)/examples/sverilog/amba_svt/tb_ahb_svt_uvm_basic_sys
FSDB        := $(TB_DIR)/test_top.fsdb
DAIDIR      := $(TB_DIR)/output/simvcssvlog.daidir
SIM_LOG     := $(TB_DIR)/logs/simulate__$(TC).log

# The fixture drives the vendor-installed AHB testbench through its setup flow
# instead of copying any vendor installation content into this repository.
.PHONY: check-env design cmp ncrun run clean

check-env:
	@test -n "$(DESIGNWARE_HOME)" || { echo "DESIGNWARE_HOME is required"; exit 2; }
	@test -n "$(SVT_AMBA_VIP_HOME)" || { echo "SVT_AMBA_VIP_HOME is required"; exit 2; }
	@test -n "$(SVT_COMMON_HOME)" || { echo "SVT_COMMON_HOME is required"; exit 2; }
	@test -x "$(DESIGNWARE_HOME)/bin/dw_vip_setup" || { echo "DESIGNWARE_HOME/bin/dw_vip_setup is required"; exit 2; }
	@test -f "$(SVT_VIP_INCDIR)/svt_ahb_if.svi" || { echo "SVT_VIP_INCDIR must contain svt_ahb_if.svi"; exit 2; }
	@test -f "$(SVT_VIP_INCDIR)/svt_ahb.uvm.pkg" || { echo "SVT_VIP_INCDIR must contain svt_ahb.uvm.pkg"; exit 2; }

design: check-env
	@mkdir -p $(OUT_DIR)
	$(DESIGNWARE_HOME)/bin/dw_vip_setup -path $(DESIGN_DIR) \
		-e amba_svt/tb_ahb_svt_uvm_basic_sys -svtb
	@test -d $(TB_DIR)

cmp: design
	cd $(TB_DIR) && $(MAKE) USE_SIMULATOR=vcsvlog WAVES=fsdb BUILDONLY=1 $(TC)
	@test -d $(DAIDIR)

ncrun:
	@test -d $(DAIDIR) || { echo "missing $(DAIDIR); run make cmp first"; exit 2; }
	cd $(TB_DIR) && $(MAKE) USE_SIMULATOR=vcsvlog WAVES=fsdb NOBUILD=1 \
		SEED=$(SEED) $(TC)
	@test -s $(FSDB)
	@test -s $(SIM_LOG)
	@grep -q "UVM_ERROR :    0" $(SIM_LOG)
	@grep -q "UVM_FATAL :    0" $(SIM_LOG)

run: cmp ncrun

clean:
	rm -rf $(OUT_DIR)
