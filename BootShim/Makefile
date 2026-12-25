ARCH              = arm64
TARGET            = aarch64-linux-gnu
CC                = clang
CFLAGS            = --target=$(TARGET)
OBJCOPY           = llvm-objcopy

ZERO_TEXT_OFFSET    ?= 0
LK_FDT_HANDOFF_BASE ?= 0

all: BootShim.elf BootShim.bin

BootShim.bin: BootShim.elf
	$(OBJCOPY) -O binary $< $@

BootShim.elf: BootShim.S
	$(CC) ${CFLAGS} -c $< -o $@ \
		-DREQUIRES_KERNEL_HEADER=$(REQUIRES_KERNEL_HEADER) \
		-DZERO_TEXT_OFFSET=$(ZERO_TEXT_OFFSET) \
		-DLK_FDT_HANDOFF_BASE=$(LK_FDT_HANDOFF_BASE) \
		-DFD_BASE=$(FD_BASE) \
		-DFD_SIZE=$(FD_SIZE)

BootShim.S:
