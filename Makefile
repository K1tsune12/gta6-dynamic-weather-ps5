# Builds gta6-dynamic-weather.elf with the PS5 payload SDK (https://github.com/ps5-payload-dev/sdk).
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#   make
#   make test PS5_HOST=192.168.1.50   (sends it to elfldr on port 9021)

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF := gta6-dynamic-weather.elf

CFLAGS := -Wall -Werror -O2

all: $(ELF)

$(ELF): main.c
	$(CC) $(CFLAGS) -o $@ $^ -lSceNet

clean:
	rm -f $(ELF)

test: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $^
