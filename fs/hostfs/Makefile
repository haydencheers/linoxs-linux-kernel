#
# Copyright (C) 2000 Jeff Dike (jdike@karaya.com)
# Licensed under the GPL
#

hostfs-objs := hostfs_kern.o

# Under the linoxs macOS host, hostfs_user.c's functions are host
# downcalls (host/os-darwin/hostfs.c in the linoxs repo).
ifdef CONFIG_UML_HOST_LINOXS
hostfs-builtin-$(CONFIG_HOSTFS) += hostfs_user_exp.o
hostfs-objs += hostfs_watch.o
else
hostfs-builtin-$(CONFIG_HOSTFS) += hostfs_user.o hostfs_user_exp.o
endif

obj-y := $(hostfs-builtin-y) $(hostfs-builtin-m)
obj-$(CONFIG_HOSTFS) += hostfs.o

include $(srctree)/arch/um/scripts/Makefile.rules
