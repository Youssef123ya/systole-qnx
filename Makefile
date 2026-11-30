# Systole - build
#
#   make host        core library, unit tests and tools for the Linux host (gcc)
#   make test        run the unit/scenario tests on the host
#   make dataset     simulate patients -> ai/data/dataset.csv
#   make model       train the classifier -> src/core/model.c, ai/MODEL_CARD.md
#   make qnx         cross-compile every component for QNX 8.0 (qcc; QNX_ARCH=x86_64|aarch64le)
#   make deploy      copy the QNX build to the target (TARGET=root@<ip>) and start it
#   make clean
#
# QNX builds need the SDP environment:  source ~/qnx800/qnxsdp-env.sh

QNX_ARCH   ?= x86_64
QCC        ?= qcc
HOST_CC    ?= gcc
PYTHON     ?= python3
TARGET     ?= root@172.31.1.78
PATIENTS   ?= 400

INC        := -Iinclude
WARN       := -Wall -Wextra -Wno-unused-parameter
CORE_SRC   := common rtstats ecgmodel qrs vitals alarms features mlp model
QNXLIB_SRC := board rt log ctl
DAEMONS    := ecgsimd vitalsd aiclassd supervisord gatewayd loadgen systolectl systole-top

HOST_DIR   := build/host
QNX_DIR    := build/qnx-$(QNX_ARCH)
HOST_CFLAGS := -std=c11 -O2 -g $(WARN) $(INC) -D_POSIX_C_SOURCE=200809L
QNX_CFLAGS  := -V12.2.0,gcc_nto$(QNX_ARCH) -std=gnu11 -O2 -g $(WARN) $(INC) -D_QNX_SOURCE

HOST_CORE_OBJ := $(addprefix $(HOST_DIR)/core/,$(addsuffix .o,$(CORE_SRC)))
QNX_CORE_OBJ  := $(addprefix $(QNX_DIR)/core/,$(addsuffix .o,$(CORE_SRC)))
QNX_LIB_OBJ   := $(addprefix $(QNX_DIR)/qnx/,$(addsuffix .o,$(QNXLIB_SRC)))
QNX_BINS      := $(addprefix $(QNX_DIR)/bin/,$(DAEMONS))

.PHONY: all host test dataset model qnx web deploy clean
all: host

# ------------------------------------------------------------------ host (Linux) ----------
host: $(HOST_DIR)/test_core $(HOST_DIR)/gen_dataset $(HOST_DIR)/sim_dump

$(HOST_DIR)/core/%.o: src/core/%.c $(wildcard include/systole/*.h)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -c $< -o $@

$(HOST_DIR)/test_core: tests/test_core.c $(HOST_CORE_OBJ)
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@ -lm

$(HOST_DIR)/gen_dataset: tools/gen_dataset.c $(HOST_CORE_OBJ)
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@ -lm

$(HOST_DIR)/sim_dump: tools/sim_dump.c $(HOST_CORE_OBJ)
	$(HOST_CC) $(HOST_CFLAGS) $^ -o $@ -lm

test: $(HOST_DIR)/test_core
	./$(HOST_DIR)/test_core

dataset: $(HOST_DIR)/gen_dataset
	@mkdir -p ai/data
	./$(HOST_DIR)/gen_dataset $(PATIENTS) 100000 > ai/data/dataset.csv

model: dataset
	$(PYTHON) ai/train.py ai/data/dataset.csv
	$(MAKE) test

# ------------------------------------------------------------------ QNX 8.0 ---------------
qnx: web $(QNX_BINS) $(QNX_DIR)/bin/test_core

$(QNX_DIR)/core/%.o: src/core/%.c $(wildcard include/systole/*.h)
	@mkdir -p $(dir $@)
	$(QCC) $(QNX_CFLAGS) -c $< -o $@

$(QNX_DIR)/qnx/%.o: src/qnx/%.c $(wildcard include/systole/*.h)
	@mkdir -p $(dir $@)
	$(QCC) $(QNX_CFLAGS) -c $< -o $@

$(QNX_DIR)/bin/gatewayd: src/gatewayd/main.c src/gatewayd/web_assets.h $(QNX_CORE_OBJ) $(QNX_LIB_OBJ)
	@mkdir -p $(dir $@)
	$(QCC) $(QNX_CFLAGS) src/gatewayd/main.c $(QNX_CORE_OBJ) $(QNX_LIB_OBJ) -o $@ -lm -lslog2 -lsocket

$(QNX_DIR)/bin/%: src/%/main.c $(QNX_CORE_OBJ) $(QNX_LIB_OBJ)
	@mkdir -p $(dir $@)
	$(QCC) $(QNX_CFLAGS) $< $(QNX_CORE_OBJ) $(QNX_LIB_OBJ) -o $@ -lm -lslog2

$(QNX_DIR)/bin/test_core: tests/test_core.c $(QNX_CORE_OBJ)
	@mkdir -p $(dir $@)
	$(QCC) $(QNX_CFLAGS) $^ -o $@ -lm

web: src/gatewayd/web_assets.h

src/gatewayd/web_assets.h: tools/embed_web.py $(wildcard web/*)
	$(PYTHON) tools/embed_web.py web $@

deploy: qnx
	./deploy/deploy.sh $(TARGET) $(QNX_DIR)

clean:
	rm -rf build
