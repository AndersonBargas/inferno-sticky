# O build roda no diretorio da placa (os/<placa>/Makefile, que inclui
# esp32s3.mk).  Este Makefile so' repassa, para quem ainda chama o make
# daqui:  make image  ==  make -C ../reterminal-sticky image
BOARD ?= reterminal-sticky

.DEFAULT_GOAL := all
%:
	$(MAKE) -C ../$(BOARD) $@
all:
	$(MAKE) -C ../$(BOARD) all
