# K93ApplianceKit v2.0.0 - Top-Level Build, Verification & Packaging Makefile
# Target: Apple iPad 2 (iPad2,4, armv7, iOS 8.4.1)

K93_KIT_DIR          := $(CURDIR)
K93_KIT_DEFS_ONLY    := 1

# Enable all kit modules for full SDK static archive & K93KitDemo showcase
K93_USE_MBEDTLS      ?= 1
K93_USE_TELEMETRY    := 1
K93_USE_SECRET_STORE := 1
K93_USE_DISCOVERY    := 1
K93_USE_GLES2        := 1
K93_USE_VIDEOTOOLBOX := 1
K93_USE_AUDIO_MIDI   := 1
K93_USE_VTERM        := 1
K93_USE_MD4C         := 1
K93_USE_YYJSON       := 1
K93_USE_MINIZ        := 1

include make/k93kit.mk

BUILD_DIR            := build
OBJ_DIR              := $(BUILD_DIR)/obj
MOD_DIR              := $(BUILD_DIR)/modules

THIRD_PARTY_LIB      := $(BUILD_DIR)/libK93ThirdParty.a
KIT_LIB              := $(BUILD_DIR)/libK93ApplianceKit.a

# Core modular archives (consumed by make/k93kit.mk and downstream apps)
MOD_BASE_LIB         := $(MOD_DIR)/libK93KitBase.a
MOD_GLES2_LIB        := $(MOD_DIR)/libK93KitGLES2.a
MOD_VTERM_LIB        := $(MOD_DIR)/libK93KitVTerm.a
MOD_VIDEO_LIB        := $(MOD_DIR)/libK93KitVideo.a
MOD_AUDIO_LIB        := $(MOD_DIR)/libK93KitAudio.a

# Standalone v2.0.0 feature slice archives (for selective linking without full Base)
MOD_TELEMETRY_LIB    := $(MOD_DIR)/libK93KitTelemetry.a
MOD_DISCOVERY_LIB    := $(MOD_DIR)/libK93KitDiscovery.a
MOD_SECRETS_LIB      := $(MOD_DIR)/libK93KitSecrets.a

ALL_MOD_LIBS         := $(MOD_BASE_LIB) $(MOD_GLES2_LIB) $(MOD_VTERM_LIB) $(MOD_VIDEO_LIB) $(MOD_AUDIO_LIB) \
                        $(MOD_TELEMETRY_LIB) $(MOD_DISCOVERY_LIB) $(MOD_SECRETS_LIB)

DEMO_APP_NAME        := K93KitDemo
DEMO_APP_PKG         := org.olekkut.k93kitdemo
DEMO_APP_VERSION     := 2.0.0
DEMO_BUNDLE          := $(BUILD_DIR)/$(DEMO_APP_NAME).app
DEMO_BIN             := $(DEMO_BUNDLE)/$(DEMO_APP_NAME)
DEB_STAGE            := $(BUILD_DIR)/deb-stage
DEB_OUT_DIR          ?= $(HOME)/k93a-out/k93-appliance-kit
DEB_OUT              := $(DEB_OUT_DIR)/$(DEMO_APP_PKG)_$(DEMO_APP_VERSION)_iphoneos-arm.deb

# --- Third-Party Pure C99 Sources ---
TP_MINIZ_SRCS        := third_party/miniz/miniz.c
TP_YYJSON_SRCS       := third_party/yyjson/yyjson.c
TP_MD4C_SRCS         := third_party/md4c/md4c.c
TP_VTERM_SRCS        := $(sort $(wildcard third_party/libvterm/src/*.c))
TP_ALL_SRCS          := $(TP_MINIZ_SRCS) $(TP_YYJSON_SRCS) $(TP_MD4C_SRCS) $(TP_VTERM_SRCS)
TP_ALL_OBJS          := $(patsubst %.c,$(OBJ_DIR)/%.o,$(TP_ALL_SRCS))

# --- K93ApplianceKit Sources (split cleanly for modular + unified archives) ---
KIT_BASE_C_SRCS      := $(sort $(wildcard src/core/*.c src/net/*.c src/ui/*.c))
KIT_BASE_M_SRCS      := $(sort $(wildcard src/runtime/*.m src/net/*.m src/ui/*.m))

KIT_VTERM_C_SRCS     := $(sort $(wildcard src/gpu/K93TerminalCore.c))
KIT_VTERM_M_SRCS     := $(sort $(wildcard src/gpu/K93GLESTerminalView.m))

KIT_GLES2_C_SRCS     := $(filter-out $(KIT_VTERM_C_SRCS),$(sort $(wildcard src/gpu/*.c)))
KIT_GLES2_M_SRCS     := $(filter-out $(KIT_VTERM_M_SRCS),$(sort $(wildcard src/gpu/*.m)))

KIT_VIDEO_C_SRCS     := $(sort $(wildcard src/video/*.c))
KIT_VIDEO_M_SRCS     := $(sort $(wildcard src/video/*.m))

KIT_AUDIO_C_SRCS     := $(sort $(wildcard src/audio/*.c))
KIT_AUDIO_M_SRCS     := $(sort $(wildcard src/audio/*.m))

KIT_BASE_OBJS        := $(patsubst %.c,$(OBJ_DIR)/%.o,$(KIT_BASE_C_SRCS)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(KIT_BASE_M_SRCS))
KIT_GLES2_OBJS       := $(patsubst %.c,$(OBJ_DIR)/%.o,$(KIT_GLES2_C_SRCS)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(KIT_GLES2_M_SRCS))
KIT_VTERM_OBJS       := $(patsubst %.c,$(OBJ_DIR)/%.o,$(KIT_VTERM_C_SRCS)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(KIT_VTERM_M_SRCS))
KIT_VIDEO_OBJS       := $(patsubst %.c,$(OBJ_DIR)/%.o,$(KIT_VIDEO_C_SRCS)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(KIT_VIDEO_M_SRCS))
KIT_AUDIO_OBJS       := $(patsubst %.c,$(OBJ_DIR)/%.o,$(KIT_AUDIO_C_SRCS)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(KIT_AUDIO_M_SRCS))

# Standalone v2.0.0 feature slice convenience archives (subsets of KIT_BASE_OBJS for
# non-(-ObjC) selective linking; do NOT combine with libK93KitBase.a under -ObjC)
KIT_TELEMETRY_OBJS   := $(patsubst %.c,$(OBJ_DIR)/%.o,$(wildcard src/core/K93TelemetryCore.c)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(wildcard src/runtime/K93TelemetryRecorder.m src/ui/K93TelemetryInspectorViewController.m))
KIT_DISCOVERY_OBJS   := $(patsubst %.c,$(OBJ_DIR)/%.o,$(wildcard src/net/K93UDPSocket.c)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(wildcard src/net/K93LANDiscovery.m))
KIT_SECRETS_OBJS     := $(patsubst %.c,$(OBJ_DIR)/%.o,$(wildcard src/core/K93Crypto.c)) \
                        $(patsubst %.m,$(OBJ_DIR)/%.o,$(wildcard src/runtime/K93SecretStore.m))

KIT_ALL_OBJS         := $(KIT_BASE_OBJS) $(KIT_GLES2_OBJS) $(KIT_VTERM_OBJS) $(KIT_VIDEO_OBJS) $(KIT_AUDIO_OBJS)

# --- Demo App Sources & Resources ---
DEMO_M_SRCS          := $(sort $(wildcard demo/*.m))
DEMO_C_SRCS          := $(sort $(wildcard demo/*.c))
DEMO_OBJS            := $(patsubst %.m,$(OBJ_DIR)/%.o,$(DEMO_M_SRCS)) \
                        $(patsubst %.c,$(OBJ_DIR)/%.o,$(DEMO_C_SRCS))

DEMO_ICONS           := $(wildcard resources/Icon-*.png)
DEMO_BUNDLE_ICONS    := $(patsubst resources/%,$(DEMO_BUNDLE)/%,$(DEMO_ICONS))
DEMO_FONTS           := $(wildcard resources/fonts/*.ttf resources/fonts/*.otf)
DEMO_BUNDLE_FONTS    := $(patsubst resources/fonts/%,$(DEMO_BUNDLE)/fonts/%,$(DEMO_FONTS))
DEMO_FONT_LICS       := $(wildcard resources/fonts/*.txt)
DEMO_BUNDLE_FONT_LICS := $(patsubst resources/fonts/%,$(DEMO_BUNDLE)/fonts/%,$(DEMO_FONT_LICS))
DEMO_BUNDLE_PLIST    := $(DEMO_BUNDLE)/Info.plist

.PHONY: all check-sdk libs kit demo deb test gates scaffold-test sysroot-status sysroot-smoke hil-verify clean

all: demo

check-sdk:
	@test -d "$(SDK)/System/Library/Frameworks/UIKit.framework" || \
		(echo "ERROR: iOS SDK not found at $(SDK)"; exit 1)
	@test -x "$(K93_LD_BIN)" || \
		(echo "ERROR: Darwin ld64 not found at $(K93_LD_BIN)"; exit 1)
	@test -x "$(K93_AR_BIN)" || \
		(echo "ERROR: Darwin ar not found at $(K93_AR_BIN)"; exit 1)
	@test -x "$(K93_RANLIB_BIN)" || \
		(echo "ERROR: Darwin ranlib not found at $(K93_RANLIB_BIN)"; exit 1)
	@test -x "$(LEGACY_KIT)/ldid" || \
		(echo "ERROR: ldid ad-hoc signer not found at $(LEGACY_KIT)/ldid"; exit 1)
ifeq ($(K93_USE_MBEDTLS),1)
	@test -f "$(MBEDTLS_DIR)/lib/libmbedtls.a" || \
		(echo "ERROR: Mbed TLS armv7 static library not found at $(MBEDTLS_DIR)/lib/libmbedtls.a"; exit 1)
endif

# --- Third-Party Compilation (no -Werror) ---
$(OBJ_DIR)/third_party/libvterm/src/%.o: third_party/libvterm/src/%.c
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_THIRD_PARTY_CFLAGS) -Ithird_party/libvterm/include -Ithird_party/libvterm/src -c -o $@ $<

$(OBJ_DIR)/third_party/%.o: third_party/%.c
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_THIRD_PARTY_CFLAGS) $(K93_INCLUDES) -c -o $@ $<

$(THIRD_PARTY_LIB): $(TP_ALL_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(K93_FLOCK) env $(K93_LD_ENV) $(K93_AR_BIN) rcs $@ $(TP_ALL_OBJS)
	$(K93_FLOCK) env $(K93_LD_ENV) $(K93_RANLIB_BIN) $@
	@ls -lh $@

libs: check-sdk $(THIRD_PARTY_LIB)

# --- Strict Kit & Demo Compilation (-Os -Wall -Wextra -Werror, with header deps) ---
$(OBJ_DIR)/src/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_C_CFLAGS) $(K93_INCLUDES) -MMD -MP -c -o $@ $<

$(OBJ_DIR)/src/%.o: src/%.m
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_OBJC_CFLAGS) $(K93_INCLUDES) -MMD -MP -c -o $@ $<

$(OBJ_DIR)/demo/%.o: demo/%.c
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_C_CFLAGS) $(K93_INCLUDES) -Idemo -MMD -MP -c -o $@ $<

$(OBJ_DIR)/demo/%.o: demo/%.m
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_OBJC_CFLAGS) $(K93_INCLUDES) -Idemo -MMD -MP -c -o $@ $<

-include $(KIT_ALL_OBJS:.o=.d) $(DEMO_OBJS:.o=.d)

define K93_ARCHIVE_RULE
	@mkdir -p $(dir $@)
	@rm -f $@
	@test -n "$^" || (echo "ERROR: No objects for $@"; exit 1)
	$(K93_FLOCK) env $(K93_LD_ENV) $(K93_AR_BIN) rcs $@ $^
	$(K93_FLOCK) env $(K93_LD_ENV) $(K93_RANLIB_BIN) $@
endef

$(KIT_LIB): $(KIT_ALL_OBJS)
	$(K93_ARCHIVE_RULE)
	@ls -lh $@

$(MOD_BASE_LIB): $(KIT_BASE_OBJS)
	$(K93_ARCHIVE_RULE)

$(MOD_GLES2_LIB): $(KIT_GLES2_OBJS)
	$(K93_ARCHIVE_RULE)

$(MOD_VTERM_LIB): $(KIT_VTERM_OBJS)
	$(K93_ARCHIVE_RULE)

$(MOD_VIDEO_LIB): $(KIT_VIDEO_OBJS)
	$(K93_ARCHIVE_RULE)

$(MOD_AUDIO_LIB): $(KIT_AUDIO_OBJS)
	$(K93_ARCHIVE_RULE)

$(MOD_TELEMETRY_LIB): $(KIT_TELEMETRY_OBJS)
	$(K93_ARCHIVE_RULE)

$(MOD_DISCOVERY_LIB): $(KIT_DISCOVERY_OBJS)
	$(K93_ARCHIVE_RULE)

$(MOD_SECRETS_LIB): $(KIT_SECRETS_OBJS)
	$(K93_ARCHIVE_RULE)

kit: libs $(KIT_LIB) $(ALL_MOD_LIBS)

# --- Reference Showcase & Self-Test App (K93KitDemo.app) ---
$(DEMO_BIN): kit $(DEMO_OBJS)
	@test -n "$(DEMO_OBJS)" || (echo "ERROR: No demo sources found under demo/"; exit 1)
	@mkdir -p $(DEMO_BUNDLE)
	$(K93_FLOCK) env $(K93_LD_ENV) $(K93_CC) $(K93_LDFLAGS) -o $@ $(DEMO_OBJS) $(KIT_LIB) $(THIRD_PARTY_LIB)
	$(LDID) -S $@
	@chmod 0755 $@
	@ls -lh $@

$(DEMO_BUNDLE_PLIST): resources/Info.plist
	@mkdir -p $(DEMO_BUNDLE)
	cp -f $< $@

$(DEMO_BUNDLE)/%.png: resources/%.png
	@mkdir -p $(DEMO_BUNDLE)
	cp -f $< $@

$(DEMO_BUNDLE)/fonts/%: resources/fonts/%
	@mkdir -p $(DEMO_BUNDLE)/fonts
	cp -f $< $@

demo: check-sdk $(DEMO_BIN) $(DEMO_BUNDLE_PLIST) $(DEMO_BUNDLE_ICONS) $(DEMO_BUNDLE_FONTS) $(DEMO_BUNDLE_FONT_LICS)
	@chmod 0755 $(DEMO_BIN)

# --- Debian Package (.deb for iOS 8.4.1 dpkg) ---
deb: demo
	@test -f packaging/DEBIAN/control || (echo "ERROR: packaging/DEBIAN/control missing"; exit 1)
	@test -f $(DEMO_BUNDLE)/Info.plist || (echo "ERROR: resources/Info.plist missing"; exit 1)
	@rm -rf $(DEB_STAGE)
	@mkdir -p $(DEB_STAGE)/DEBIAN $(DEB_STAGE)/Applications $(DEB_OUT_DIR)
	@cp -f packaging/DEBIAN/control $(DEB_STAGE)/DEBIAN/control
	@cp -f packaging/DEBIAN/postinst $(DEB_STAGE)/DEBIAN/postinst
	@cp -f packaging/DEBIAN/postrm $(DEB_STAGE)/DEBIAN/postrm
	@chmod 0644 $(DEB_STAGE)/DEBIAN/control
	@chmod 0755 $(DEB_STAGE)/DEBIAN/postinst $(DEB_STAGE)/DEBIAN/postrm
	@cp -a $(DEMO_BUNDLE) $(DEB_STAGE)/Applications/
	@chmod 0755 $(DEB_STAGE)/Applications $(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app
	@chmod 0644 $(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app/Info.plist
	@if ls $(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app/Icon-*.png >/dev/null 2>&1; then \
		chmod 0644 $(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app/Icon-*.png; \
	fi
	@if [ -d "$(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app/fonts" ]; then \
		chmod 0755 "$(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app/fonts"; \
		find "$(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app/fonts" -type f -exec chmod 0644 {} +; \
	fi
	@chmod 0755 $(DEB_STAGE)/Applications/$(DEMO_APP_NAME).app/$(DEMO_APP_NAME)
	$(K93_FLOCK) fakeroot dpkg-deb -Zgzip -b $(DEB_STAGE) $(DEB_OUT)
	@ls -lh $(DEB_OUT)

# --- Verification, Sysroot & HIL Targets ---
test:
	$(K93_FLOCK) python3 tests/run_host_tests.py

gates:
	$(K93_FLOCK) python3 scripts/k93_gates.py --repo . --binary $(DEMO_BIN)

scaffold-test: kit
	$(K93_FLOCK) bash -c 'set -euo pipefail; \
		TMPD=$$(mktemp -d /tmp/k93-scaffold-test.XXXXXX); \
		trap "rm -rf \"$$TMPD\"" EXIT; \
		for tpl in shell dashboard terminal kiosk; do \
			echo "=== Scaffolding & cross-compiling template: $$tpl ==="; \
			python3 scripts/k93-new-app.py \
				--name "K93Smoke$$tpl" \
				--pkg "org.olekkut.k93smoke$$tpl" \
				--out "$$TMPD/$$tpl" \
				--template "$$tpl" \
				--with-telemetry \
				--with-secret-store \
				--kit-dir "$(CURDIR)"; \
			$(MAKE) -C "$$TMPD/$$tpl" K93_DEB_OUT_DIR="$$TMPD/out" deb; \
			python3 scripts/k93_gates.py --repo "$$TMPD/$$tpl" --kit-dir "$(CURDIR)" --binary "$$TMPD/$$tpl/build/K93Smoke$${tpl}.app/K93Smoke$${tpl}" --require-binary; \
		done; \
		echo "ALL 4 SCAFFOLD TEMPLATES BUILT AND PASSED GATES!"'

sysroot-status:
	./sysroot/scripts/verify_sysroot.sh
	./sysroot/scripts/build_optional_libs.sh --status

sysroot-smoke:
	./sysroot/scripts/build_optional_libs.sh --smoke-test installed

hil-verify: deb
	python3 scripts/hil_verify.py --app-name $(DEMO_APP_NAME) --deb $(DEB_OUT) --max-rss-mb 25.0 $(K93_HIL_ARGS)

clean:
	rm -rf $(BUILD_DIR)
