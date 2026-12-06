PS5_HOST ?= ps5.local
PS5_PORT ?= 9021
PS5_PAYLOAD_SDK ?= $(HOME)/.local/share/ps5-payload-sdk

BUILD := build
SRC := src/main.c src/httpd.c src/scan.c src/launcher.c src/util.c third_party/cjson/cJSON.c
INCLUDES := -Isrc -Ithird_party/cjson -I$(BUILD)
WEB_HEADER := $(BUILD)/web_index.h $(BUILD)/web_i18n.h $(BUILD)/web_qrcode.h $(BUILD)/launcher_icon.h

ELF  := $(BUILD)/ps5-home.elf
HOST := $(BUILD)/ps5-home-host

VERSION := $(shell sed -n 's/.*PS5HOME_VERSION "\(.*\)"/\1/p' src/version.h)
RELEASE := $(BUILD)/ps5-home-v$(VERSION).elf

.PHONY: all host clean deploy run-host release

all: $(ELF)

$(BUILD)/web_index.h: web/index.html scripts/embed.py
	@mkdir -p $(BUILD)
	python3 scripts/embed.py $< $@ web_index_html

# Translations: web/i18n/<language>.json, checked against en.json
$(BUILD)/i18n.js: $(wildcard web/i18n/*.json) scripts/build_i18n.py
	@mkdir -p $(BUILD)
	python3 scripts/build_i18n.py web/i18n $@

$(BUILD)/web_i18n.h: $(BUILD)/i18n.js scripts/embed.py
	python3 scripts/embed.py $< $@ web_i18n_js

$(BUILD)/web_qrcode.h: third_party/qrcode/qrcode.js scripts/embed.py
	@mkdir -p $(BUILD)
	python3 scripts/embed.py $< $@ web_qrcode_js

$(BUILD)/launcher_icon.h: assets/icon0.png scripts/embed.py
	@mkdir -p $(BUILD)
	python3 scripts/embed.py $< $@ launcher_icon

# zlib comes from the ps5-payload-dev bundle (extracted as the SDK)
PS5_HB := $(PS5_PAYLOAD_SDK)/target/user/homebrew

$(ELF): $(SRC) $(wildcard src/*.h) $(WEB_HEADER)
	$(PS5_PAYLOAD_SDK)/bin/prospero-clang -Wall -Wextra -O2 $(INCLUDES) -I$(PS5_HB)/include \
		-o $@ $(SRC) -L$(PS5_HB)/lib -lz -lSceIpmi -lSceAppInstUtil -lSceUserService -lSceSystemService -lkernel_sys -lpthread

host: $(HOST)

$(HOST): $(SRC) $(wildcard src/*.h) $(WEB_HEADER)
	cc -Wall -Wextra -O1 -g -fsanitize=address,undefined -D_GNU_SOURCE $(INCLUDES) \
		-o $@ $(SRC) -lz -lpthread

run-host: $(HOST)
	./$(HOST)

release: $(ELF)
	cp $(ELF) $(RELEASE)
	@echo "$(RELEASE)"

deploy: $(ELF)
	python3 scripts/send_payload.py $(PS5_HOST) $(PS5_PORT) $(ELF)

clean:
	rm -rf $(BUILD)
