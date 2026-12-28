# SPDX-License-Identifier: GPL-2.0

KBUILD_DEFCONFIG := ka655_defconfig

ifeq ($(CROSS_COMPILE),)
CROSS_COMPILE := $(call cc-cross-prefix, vax-linux-musl- vax-linux-gnu- vax-linux-)
endif

KBUILD_CFLAGS	+= -fno-pic -pipe
# Older versions of the port combine a volatile access with a shift or a mask
# into an access to a byte, which device registers do not like.
KBUILD_CFLAGS	+= $(call cc-option,-fno-fuse-ops-with-volatile-access)
OBJCOPYFLAGS	:= -O binary -R .note -R .note.gnu.build-id -R .comment -S

libs-y		+= arch/vax/lib/

boot := arch/vax/boot

all: Image

PHONY += Image
Image: vmlinux
	$(Q)$(MAKE) $(build)=$(boot) $(boot)/$@

define archhelp
  echo  '* Image         - flat image to load at 0x100000 ($(boot)/Image)'
endef
