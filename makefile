TOOLPATH = ../tools/

MAKE = make

# === 虚拟机配置 ===

BIOS = $(TOOLPATH)OVMF.fd
MEMORY = 4096
NET = none
DRIVE = file=fat:rw:esp, index=0, format=vvfat
SERIAL = file:serial.log

DEV_USB_EHCI = usb-ehci,id=usb 
DEV_USB_TABLET = usb-tablet,bus=usb.0
DEV_USB_KBD = usb-kbd,bus=usb.0
# ================

# === 工具路径 ===

MINGW64 = $(TOOLPATH)mingw64/bin/

X86_64_ELF_TOOLS_WIN = $(TOOLPATH)x86_64-elf-tools-windows/bin/

# = 工具 =


# 链接器
ELF_LD = $(X86_64_ELF_TOOLS_WIN)x86_64-elf-ld.exe
ELF_LD_FLAG = -e KernelMain \
		 	-z norelro \
			 -T linker.ld \
			 --static -o $(OUTFILE)

# C编译器
CC = $(MINGW64)x86_64-w64-mingw32-gcc.exe
CC_FLAG = -Wall -Wno-unused-parameter \
	 -Wno-unused-but-set-variable \
	 -Wno-unused-variable \
	 -Wextra \
	 -e efi_main \
	 -nostdinc -nostdlib \
	 -fno-builtin -Wl,--subsystem,10 -o

# - 交叉编译配置 -

ELF_FLAG_OPT = -O3

STD = c17

ELF_FLAG_WNO = -Wall \
	-Wno-unused-parameter \
	-Wno-unused-but-set-variable \
	-Wno-unused-variable \
	-g

ELF_FLAG_FNO = -ffreestanding -fno-exceptions -fno-rtti

# C++编译器
ELF_CPP = $(X86_64_ELF_TOOLS_WIN)x86_64-elf-g++.exe
ELF_CPP_FLAG_ = $(ELF_FLAG_OPT) \
		 -Wall -g \
		 $(ELF_FLAG_FNO) \
	 	 -std=$(STD) \
		 -c -o
ELF_CPP_FLAG_WNO = $(ELF_FLAG_OPT) \
		 $(ELF_FLAG_WNO)
		 $(ELF_FLAG_FNO) \
	 	 -std=$(STD) \
		 -c -o

# C编译器
ELF_CC = $(X86_64_ELF_TOOLS_WIN)x86_64-elf-gcc.exe
ELF_CC_FLAG = $(ELF_FLAG_OPT) \
		 $(ELF_FLAG_FNO) \
		 -std=$(STD) \
		 -c -o

# === QEMU ===

QEMU = $(TOOLPATH)qemu/qemu-system-x86_64.exe 
QEMU_FLAGS = -bios $(BIOS) \
  -m $(MEMORY) \
  -net $(NET) \
  -drive $(DRIVE) \
  -serial $(SERIAL) \
  -device $(DEV_USB_EHCI) \
  -device $(DEV_USB_TABLET) \
  -device $(DEV_USB_KBD)

# === 命令 ===

ECHO_OFF = @echo off
CHCP = chcp 65001
CLS = cls
DEL = del /Q /S
MKDIR = mkdir
COPY = copy

.PHONY = ALL copy clean 


# === 文件路径 ===

# = 源文件 =
EFI_FILE = boot\bootx64.c

ELF_CPP_FILE_WNO = kernel\main.cpp \
		 graphics\draw.cpp graphics\desktop.cpp \
		 graphics\draw_sheet.cpp kernel\sheet.cpp \
		 font\font.cpp

ELF_CPP_FILE_ = kernel\memorym.cpp kernel\wsod.cpp

ELF_C_FILE = kernel\alloc.c

# = 输出文件 =

EFI_OUTFILE = out\BOOTX64.efi

ELF_CPP_OUTFILE_WNO = out\main.o \
		 	out\draw.o out\font.o \
			 out\desktop.o \
			 out\draw_sheet.o out\sheet.o

ELF_CPP_OUTFILE_ = out\memorym.o out\wsod.o

ELF_C_OUTFILE = out/alloc.o

OUTFILE = $(EFI_OUTFILE) \
		$(ELF_CPP_OUTFILE_) \
		$(ELF_CPP_OUTFILE_WNO) \
		$(ELF_C_OUTFILE)

# ===== 生成脚本 =====

$(EFI_OUTFILE) : $(EFI_FILE)
	$(CC) $(CC_FLAG) $@ $^

$(ELF_CPP_OUTFILE_) : $(ELF_CPP_FILE_)
	$(ELF_CPP) $^ $(ELF_CPP_FLAG_) $@

$(ELF_CPP_OUTFILE_WNO) : $(ELF_CPP_FILE_WNO)
	$(ELF_CPP) $^ $(ELF_CPP_FILE_WNO) $@

$(ELF_C_OUTFILE) : $(ELF_C_FILE)
	$(ELF_CC) $^ $(ELF_CC_FLAG) $@

link : $(OUTFILE)
	$(ELF_LD) $(ELF_LD_FLAG) $^

# *****最终目标文件*****
ALL : 
	$(ECHO_OFF)
	$(CHCP)
	$(CLS)
	$(MAKE) clean
	$(MAKE) mkdir
	$(MAKE) link
	$(MAKE) qemu

# 复制文件
copy : out\BOOTX64.efi out\kernel.elf
	$(COPY) out\BOOTX64.efi esp\EFI\BOOT
	$(COPY) out\kernel.elf esp

# 创建目录
mkdir :
	$(MKDIR) out
	$(MKDIR) esp\EFI\BOOT

# 启动QEMU
qemu :
	$(QEMU) $(QEMU_FLAGS)

clean : 
	-$(DEL) $(DEL_FLAGS) out\*
	-$(DEL) $(DEL_FLAGS) esp\*

# ********************
# @author Cinaodai123
# @date 2024/10/7
# @version Dev01
# ********************