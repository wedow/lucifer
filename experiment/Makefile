D = build/pandas-fusion
CFLAGS = -O3 -fPIC -march=x86-64-v3 -ffp-contract=off -Wall -Wextra
PYINC = $(shell $(PYTHON) -c 'import sysconfig; print(sysconfig.get_path("include"))')
NPINC = $(shell $(PYTHON) -c 'import numpy; print(numpy.get_include())')

all: $(D)/loop.so $(D)/_meter.so $(D)/loop.asm

meters: $(D)/_meter.so $(D)/cp39/_meter.so $(D)/pp39/_meter.pypy39-pp73-x86_64-linux-gnu.so

$(D)/cp39/_meter.so: override PYTHON = $(D)/cp39/bin/python
$(D)/pp39/_meter.pypy39-pp73-x86_64-linux-gnu.so: override PYTHON = $(D)/pp39/bin/python

$(D)/loop.so: experiment/loop.c
	$(CC) $(CFLAGS) -shared $< -o $@

$(D)/_meter.so $(D)/cp39/_meter.so $(D)/pp39/_meter.pypy39-pp73-x86_64-linux-gnu.so: experiment/meter.c
	$(CC) $(CFLAGS) -shared -I$(PYINC) -I$(NPINC) $< -o $@

$(D)/loop.asm: $(D)/loop.so
	objdump -d -Mintel --disassemble=affine_loop $< > $@

.PHONY: cold
cold:
	/usr/bin/time -f '%e' -o $(D)/compile-seconds.txt $(CC) $(CFLAGS) -shared experiment/loop.c -o $(D)/cold.so
