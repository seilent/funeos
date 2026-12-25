include $(srctree)/drivers/misc/mediatek/Makefile.custom

ccflags-y += -I$(srctree)/drivers/misc/mediatek/mmc-host/mt8590
ccflags-$(FUNEOS_CARD_ZX300) += -DFUNEOS_CARD_ZX300

obj-m += funeos-card.o
