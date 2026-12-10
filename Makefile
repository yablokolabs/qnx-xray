# Build with a sourced QNX SDP 8.0 environment (source qnxsdp-env.sh).
ARCH    ?= x86_64
CC      := qcc -Vgcc_nto$(ARCH)
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-parameter
OUT     := build/$(ARCH)
LIB     := target/libxray/xray.c
INC     := -Itarget/libxray
FIXTURES := abba sendcycle inversion

all: $(OUT)/xray $(OUT)/xrayd $(addprefix $(OUT)/,$(FIXTURES))

$(OUT):
	mkdir -p $@

$(OUT)/xray: target/xray/main.c $(LIB) target/libxray/xray.h | $(OUT)
	$(CC) $(CFLAGS) $(INC) -o $@ target/xray/main.c $(LIB)

$(OUT)/xrayd: target/xrayd/main.c $(LIB) target/libxray/xray.h | $(OUT)
	$(CC) $(CFLAGS) $(INC) -o $@ target/xrayd/main.c $(LIB)

$(OUT)/%: fixtures/%.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -rf build

.PHONY: all clean
