# SPDX-License-Identifier: GPL-2.0-only
# DP6 Linux ローダのビルド。DEVKITSH4 / DEVKITPRO が必要。
#   make payload   boot payload(payload.bin と payload_bin.h)を作る
#   make app       build/ja/KBOOT と build/cn/KBOOT(dict install できる形)を作る
#   make           上をまとめて行う
#   make clean     生成物を消す

ifeq ($(strip $(DEVKITSH4)),)
$(error "Please set DEVKITSH4 in your environment. export DEVKITSH4=<path to sdk>")
endif
include $(DEVKITSH4)/exword_rules

TARGET       := dp6ldr
MODNAME      := dp6ldr
APPTITLE     := DP6 Linux Loader
APPID        := KBOOT
APPMOD       := $(TARGET).d01

PAYLOADDIR   := payload
SOURCEDIR    := app/src
HTMLDIR      := app/html
BUILDS       := ja cn
CFILES       := $(wildcard $(SOURCEDIR)/*.c) $(wildcard $(SOURCEDIR)/libc/*.c)
SFILES       := $(wildcard $(SOURCEDIR)/*.s) $(wildcard $(SOURCEDIR)/libc/*.s)
OBJECTS      := $(CFILES:.c=.o) $(SFILES:.s=.o)

LDFLAGS      := -Wall -std=gnu17 -nostdlib -L$(DEVKITPRO)/libdataplus/lib -ldataplus -lgraphics -lsh4a
CFLAGS       := -Wall -std=gnu17 -fno-builtin -I$(DEVKITPRO)/libdataplus/include -I$(SOURCEDIR) -I$(SOURCEDIR)/libc/include -O3
ASFLAGS      := -Wall -std=gnu17 -m4-nofpu

all: app

# --- boot payload (linked at 0xACE00000, no libc, no libdataplus) ---------------
$(PAYLOADDIR)/payload.elf: $(PAYLOADDIR)/start.S $(PAYLOADDIR)/payload.c $(PAYLOADDIR)/payload.ld
	$(CC) -mb -m4-nofpu -nostdlib -T $(PAYLOADDIR)/payload.ld \
		-Wl,-Map,$(PAYLOADDIR)/payload.elf.map -o $@ \
		$(PAYLOADDIR)/start.S $(PAYLOADDIR)/payload.c

$(PAYLOADDIR)/payload.bin: $(PAYLOADDIR)/payload.elf
	$(OBJCOPY) -O binary $< $@

$(PAYLOADDIR)/payload_bin.h: $(PAYLOADDIR)/payload.bin
	python3 ../tools/bin2h.py $< "$@" payload_bin

$(SOURCEDIR)/payload_bin.h: $(PAYLOADDIR)/payload_bin.h
	cp $< $@

payload: $(PAYLOADDIR)/payload_bin.h

# --- the add-in ---------------------------------------------------------------
$(SOURCEDIR)/main.o: $(SOURCEDIR)/payload_bin.h

$(TARGET).elf: $(OBJECTS)

app: $(TARGET).d01

.SECONDEXPANSION:
build/%/$(APPID): $(TARGET).d01 $$(wildcard $(HTMLDIR)/$$*/*.htm)
	@echo building $* version in $@...
	@mkdir -p $@
	@cp $(TARGET).d01 $@
	@for f in $(HTMLDIR)/$*/*.htm; do \
		sed -e 's/@APPTITLE/$(APPTITLE)/g' -e 's/@APPID/$(APPID)/g' -e 's/@APPMOD/$(APPMOD)/g' $$f > $@/$$(basename $$f); \
	done
	@touch $@/fileinfo.cji

dist: $(addprefix build/,$(addsuffix /$(APPID),$(BUILDS)))

clean:
	rm -fr build $(OBJECTS) $(TARGET).elf $(TARGET).elf.map $(TARGET).d01 \
		$(PAYLOADDIR)/payload.elf $(PAYLOADDIR)/payload.elf.map \
		$(PAYLOADDIR)/payload.bin $(PAYLOADDIR)/payload_bin.h \
		$(SOURCEDIR)/payload_bin.h

.PHONY: all payload app dist clean
