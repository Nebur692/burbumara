# burbumara-imp: libimp.so (IMP on the HiSilicon MPI) and the small
# libraries prudynt links against on Ingenic cameras.
#
#   make DIVINUS=<divinus>/src IMP_HEADERS=<ingenic-headers>/T31/1.1.6/en
#
# Divinus' HAL is only built for soft-float ARM (its #if); HAL_ANY=1 lifts
# that so the test bench can build it on the build machine.

CC ?= gcc
DIVINUS ?= divinus/src
IMP_HEADERS ?= ingenic-headers/T31/1.1.6/en
O ?= out

CFLAGS ?= -O2
BASE = $(CFLAGS) -std=gnu11 -fPIC -D_GNU_SOURCE -I$(IMP_HEADERS) -I$(DIVINUS) -I.
# our code: every warning is an error
OWNFLAGS = $(BASE) -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Werror
# hisi.c includes Divinus' headers, whose static helpers it does not all use
HISIFLAGS = $(OWNFLAGS) -I$(DIVINUS)/hal -I$(DIVINUS)/hal/hisi -Wno-unused-function \
	-Wno-char-subscripts -Wno-pointer-sign -Wno-sizeof-pointer-memaccess \
	-Wno-sign-compare -Wno-parentheses -Wno-unused-variable -Wno-unused-but-set-variable
# Divinus itself, as its authors build it
# (mmap64 is only a macro on current musl, and only with _LARGEFILE64_SOURCE)
HALFLAGS = $(BASE) -D_LARGEFILE64_SOURCE -I$(DIVINUS)/hal -I$(DIVINUS)/hal/hisi -w

OWN = system framesource encoder audio isp osd_ivs
HAL_PLAIN = $(O)/hal/config.o $(O)/hal/tools.o
HAL_GUARDED = $(O)/hal/hisi/v4_hal.o $(O)/hal/hisi/quirks.o
OBJS = $(OWN:%=$(O)/%.o) $(O)/hisi.o $(HAL_PLAIN) $(HAL_GUARDED)

all: $(O)/libimp.so $(O)/libalog.so $(O)/libsysutils.so \
	$(O)/libaudioProcess.so $(O)/libmuslshim.so

$(O)/%.o: %.c bm.h
	@mkdir -p $(dir $@)
	$(CC) $(OWNFLAGS) -c $< -o $@

$(O)/hisi.o: hisi.c bm.h
	@mkdir -p $(dir $@)
	$(CC) $(HISIFLAGS) -c $< -o $@

# Static pattern rules: with plain pattern rules make would build
# hal/hisi/*.o straight from Divinus' copy, guard and all.
$(HAL_PLAIN): $(O)/hal/%.o: $(DIVINUS)/hal/%.c
	@mkdir -p $(dir $@)
	$(CC) $(HALFLAGS) -c $< -o $@

# v4_hal.c and quirks.c are copied so that their architecture guard can be
# lifted. quirks.c exports the ISP algorithm hooks the HiSilicon libisp and
# Divinus look up by name.
$(HAL_GUARDED): $(O)/hal/hisi/%.o: $(DIVINUS)/hal/hisi/%.c
	@mkdir -p $(dir $@)
ifeq ($(HAL_ANY),1)
	sed '1s/^#if.*/#if 1/' $< > $(@:.o=.c)
else
	cp $< $(@:.o=.c)
endif
	# the VI/VPSS mode is BurbuMara's choice (hisi.c: online saves the raw pool)
	case $(notdir $@) in v4_hal.o) \
		grep -q 'mode\[i\] = V4_SYS_OPER_VIOFF_VPSSON;' $(@:.o=.c) && \
		sed -i 's/mode\[i\] = V4_SYS_OPER_VIOFF_VPSSON;/mode[i] = i ? V4_SYS_OPER_VIOFF_VPSSON : bm_vi_vpss_mode();/' $(@:.o=.c) && \
		{ echo 'int bm_vi_vpss_mode(void);'; cat $(@:.o=.c); } > $(@:.o=.tmp) && mv $(@:.o=.tmp) $(@:.o=.c) ;; \
	esac
	$(CC) $(HALFLAGS) -c $(@:.o=.c) -o $@

$(O)/libimp.so: $(OBJS)
	# -z defs: a symbol left undefined is a build error, not a failure on the camera
	$(CC) $(LDFLAGS) -shared -Wl,-z,defs -Wl,-soname,libimp.so -o $@ $(OBJS) -ldl -lpthread -lm

# The uClibc symbols the HiSilicon libraries need (libsecurec.so): without
# them libmpi.so does not load. prudynt links it, so it is loaded first.
$(O)/libmuslshim.so: muslshim.c
	@mkdir -p $(O)
	$(CC) $(OWNFLAGS) $(LDFLAGS) -shared -Wl,-z,defs -Wl,-soname,libmuslshim.so -o $@ $<

# Thingino's prudynt links these; nothing in them is called here.
$(O)/lib%.so: empty.c
	@mkdir -p $(O)
	$(CC) $(BASE) $(LDFLAGS) -shared -Wl,-soname,lib$*.so -o $@ $<

clean:
	rm -rf $(O)

.PHONY: all clean
