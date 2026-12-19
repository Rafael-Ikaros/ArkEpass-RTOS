MICROPYTHON_TOP = ../../third_party/micropython
PACKAGE_DIR = generated

# Include our custom epass C module + json/binascii extmod in QSTR & module discovery
SRC_USERMOD_C += mod_epass.c $(MICROPYTHON_TOP)/extmod/modjson.c $(MICROPYTHON_TOP)/extmod/modbinascii.c
SRC_QSTR += mod_epass.c $(MICROPYTHON_TOP)/extmod/modjson.c $(MICROPYTHON_TOP)/extmod/modbinascii.c

include $(MICROPYTHON_TOP)/ports/embed/embed.mk

all: copy-extra-extmod

.PHONY: copy-extra-extmod
copy-extra-extmod: micropython-embed-package
	$(Q)$(CP) $(TOP)/extmod/modjson.c $(TOP)/extmod/modbinascii.c $(PACKAGE_DIR)/extmod/
