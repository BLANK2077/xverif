RUN_DIR   ?= out
VERDI_HOME ?=
VCD2FSDB  ?= $(VERDI_HOME)/bin/vcd2fsdb
ROOT_DIR  := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))

.PHONY: all run clean

all: run

$(RUN_DIR):
	mkdir -p $(RUN_DIR)

run: $(RUN_DIR)
	cd $(RUN_DIR) && $(VCD2FSDB) -o waves_1ps.fsdb $(ROOT_DIR)/edge_1ps.vcd
	cd $(RUN_DIR) && $(VCD2FSDB) -o waves_10ps.fsdb $(ROOT_DIR)/edge_10ps.vcd
	cd $(RUN_DIR) && $(VCD2FSDB) -o waves_1fs.fsdb $(ROOT_DIR)/edge_1fs.vcd

clean:
	rm -rf $(RUN_DIR)
