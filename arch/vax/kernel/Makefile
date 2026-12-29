# SPDX-License-Identifier: GPL-2.0

always-$(KBUILD_BUILTIN) := vmlinux.lds

obj-y	:= head.o entry.o user_page.o \
	   board.o irq.o process.o ptrace.o setup.o signal.o \
	   stacktrace.o sys_vax.o syscall_table.o time.o todr.o traps.o

obj-$(CONFIG_EARLY_PRINTK)	+= early_printk.o
obj-$(CONFIG_VAX_EMULATE)	+= emulate.o
obj-$(CONFIG_MODULES)		+= module.o
