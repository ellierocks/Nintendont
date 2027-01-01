# The recorder that runs inside the game, for the loader to carry.
PREFIX = $(DEVKITPPC)/bin/powerpc-eabi-
CC = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy

# No floating point: the hooks run in the middle of the game's own code.
CFLAGS = -mcpu=750 -meabi -msoft-float -msdata=none -O2 -std=gnu11 -Wall -Wextra -Werror \
	-ffreestanding -fno-jump-tables
TARGET = ../loader/data/podrace_resident.bin

CODES = ../loader/data/podrace_codes.bin

all: $(TARGET) $(CODES)

# The Gecko codes the menu offers, from Podrace's Launcher/podrace/assets/codes.ini.
$(CODES): codes.ini
	@echo " COPY        $@"
	@cp $< $@

resident.elf: resident.c resident.ld shared.h journal.h load-test.h
	@echo " COMPILE     $<"
	@$(CC) $(CFLAGS) -nostdlib -Wl,-T,resident.ld resident.c -lgcc -o $@

$(TARGET): resident.elf
	@echo " OBJCOPY     $@"
	@$(OBJCOPY) -O binary $< $@

clean:
	-$(RM) resident.elf $(TARGET) $(CODES)
