CC ?= cc
CFLAGS ?= -O2 -g
HOST_PYTHON ?= $(ORACLE_T)
ORACLE_T ?= python3.15t
CHECK_PYTHON ?= bin/lucifer

CPYTHON_SRC := $(abspath cpython)
CPYTHON_BUILD := build/cpython
CPYTHON_CONFIGURE ?= --disable-gil --enable-optimizations=no --without-ensurepip

TMO ?= 120
STEP_TMO ?= 3600
STEP = timeout -k 10 $(STEP_TMO)

.PHONY: all cpython-build clean check check-harness check-jit check-jit-unit check-kernel check-kernel-jit check-timing fuzzdiff

all: bin/lucifer

$(CPYTHON_BUILD)/Makefile: cpython/configure cpython/Makefile.pre.in
	@mkdir -p $(CPYTHON_BUILD)
	cd $(CPYTHON_BUILD) && $(CPYTHON_SRC)/configure $(CPYTHON_CONFIGURE) CC="$(CC)" CFLAGS="$(CFLAGS)"

cpython-build: $(CPYTHON_BUILD)/Makefile
	$(MAKE) -C $(CPYTHON_BUILD)

bin/lucifer: cpython-build
	@mkdir -p bin
	ln -sfn ../$(CPYTHON_BUILD)/python bin/lucifer

clean:
	rm -rf build bin

check: check-harness check-jit-unit

check-harness:
	python3 -m unittest discover -s tests/harness
	python3 tools/oracle/test_harness.py
	python3 tools/libtest/check.py
	python3 tools/numpytest/check.py
	python3 tools/bench/check
	python3 tools/difftest/check.py
	python3 tools/fuzzdiff/check.py
	python3 tools/ftcorpus/check.py
	python3 tools/pypi/check.py
	python3 tools/readme/check.py

check-jit-unit: bin/lucifer
	$(STEP) $(CHECK_PYTHON) -X lucifer_jit=off tests/jit/test_jit.py
	$(STEP) $(CHECK_PYTHON) tests/jit/test_jit.py
	$(STEP) $(CHECK_PYTHON) -X lucifer_jit=always tests/jit/test_jit.py
	$(STEP) $(CHECK_PYTHON) -X lucifer_jit=always -X lucifer_stress=deopt:7 tests/jit/test_jit.py

DIFFTEST_JIT = always:'-X lucifer_jit=always' deopt:'-X lucifer_jit=always -X lucifer_stress=deopt:7'
check-jit: check-jit-unit
	@for m in $(DIFFTEST_JIT); do \
	  name=$${m%%:*}; flags=$${m#*:}; \
	  $(STEP) python3 tools/difftest run --oracle $(ORACLE_T) --python "$(CHECK_PYTHON) $$flags" --runtime lucifer \
	    --results build/difftest/$$name --work build/difftest/$$name/work || { echo "FAIL difftest $$name"; exit 1; }; \
	  echo "PASS difftest $$name"; \
	done

check-kernel: bin/lucifer
	$(STEP) $(HOST_PYTHON) tools/kernelcheck --oracle $(ORACLE_T) --lucifer $(CHECK_PYTHON) \
	  --programs "$(PROGRAMS)" $(if $(LANE),--lane $(LANE))

check-kernel-jit: bin/lucifer
	for lane in jit jit-deopt; do \
	  $(STEP) $(HOST_PYTHON) tools/kernelcheck --oracle $(ORACLE_T) --lucifer $(CHECK_PYTHON) --lane $$lane || exit 1; \
	done

FUZZDIFF ?= --seed 1 --seed 2
fuzzdiff: bin/lucifer
	python3 tools/fuzzdiff/run.py --oracle $(ORACLE_T) $(FUZZDIFF)

check-timing: bin/lucifer
	$(STEP) python3 tools/timecheck --lucifer $(CHECK_PYTHON) --oracle $(ORACLE_T)
