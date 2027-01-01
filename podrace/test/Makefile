# The two programs recording.py runs, from what the app was built from. Make the app first.
PPC = $(DEVKITPPC)/bin/powerpc-eabi-gcc
ARM = $(DEVKITARM)/bin/arm-none-eabi-gcc
# As in ../Makefile and ../../kernel/Makefile. r13 is the game's.
PPC_FLAGS = -mcpu=750 -meabi -msoft-float -msdata=none -ffixed-r13 -O2 -std=gnu11 -Wall -Wextra -Werror -ffreestanding
ARM_FLAGS = -mbig-endian -mcpu=arm926ej-s -msoft-float -mfloat-abi=soft -O2 -std=gnu89 -Wall -Werror \
	-iquote ../../kernel -I ../../fatfs
KERNEL = $(addprefix ../../kernel/,Podrace.o diskio.o string.o utils_asm.o) ../../fatfs/libfatfs-arm.a \
	$(addprefix ../../kernel/be/,libc.a libgcc.a)

all: game.elf kernel.elf

game.elf: game.c ../shared.h ../journal.h
	@echo " COMPILE     $<"
	@$(PPC) $(PPC_FLAGS) -nostdlib -static $< -lgcc -o $@

kernel.elf: kernel.c ../shared.h ../journal.h $(KERNEL)
	@echo " COMPILE     $<"
	@$(ARM) $(ARM_FLAGS) -nostdlib -static -Wl,--gc-sections $< $(KERNEL) -o $@

clean:
	-$(RM) game.elf kernel.elf
