# SPDX-License-Identifier: GPL-2.0-only
obj-m += focaltech_ft3518.o

KDIR ?= $(KERNEL_OUT)

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
