# K93ApplianceKit v2.0.0 - Reusable Drop-In Makefile SDK
# Target: Apple iPad 2 (iPad2,4, armv7, iOS 8.4.1)
#
# Usage in any downstream iPad 2 app (~18 lines):
#   K93_APP_NAME         := MyAppliance
#   K93_APP_PKG          := org.olekkut.myappliance
#   K93_APP_VERSION      := 1.0.0
#   K93_KIT_DIR          := $(HOME)/work/k93-appliance-kit
#   K93_USE_MBEDTLS      := 1
#   K93_USE_TELEMETRY    := 1
#   K93_USE_SECRET_STORE := 1
#   K93_USE_DISCOVERY    := 1
#   K93_USE_GLES2        := 0
#   K93_USE_VIDEOTOOLBOX := 0
#   K93_USE_AUDIO_MIDI   := 0
#   K93_USE_VTERM        := 0
#   K93_USE_MD4C         := 1
#   K93_USE_YYJSON       := 1
#   K93_USE_MINIZ        := 1
#   include $(K93_KIT_DIR)/make/k93kit.mk

K93_KIT_VERSION      := 2.0.0
K93_KIT_DIR          ?= $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)

# --- Toolchain & Sysroot Paths (overridable via environment; never hardcode private paths) ---
SDK                  ?= $(HOME)/k93a-private/tools/ios-sdks/iPhoneOS9.3.sdk
DARWIN_TOOLS         ?= $(HOME)/k93a-private/tools/ios-sdks/darwin-tools/linux/iphone
LEGACY_KIT           ?= $(HOME)/k93a-private/tools/Legacy-iOS-Kit/bin/linux/x86_64
LDID                 ?= LD_LIBRARY_PATH=$(LEGACY_KIT)/lib $(LEGACY_KIT)/ldid
K93_OPT_LIBS_DIR     ?= $(HOME)/k93a-private/tools/ios-libs
MBEDTLS_DIR          ?= $(K93_OPT_LIBS_DIR)/mbedtls

K93_CC               ?= clang
K93_LD_BIN           := $(DARWIN_TOOLS)/bin/ld
K93_AR_BIN           := $(DARWIN_TOOLS)/bin/ar
K93_RANLIB_BIN       := $(DARWIN_TOOLS)/bin/ranlib
K93_NM_BIN           := $(DARWIN_TOOLS)/bin/nm
K93_OTOOL_BIN        := $(DARWIN_TOOLS)/bin/otool
K93_STRIP_BIN        := $(DARWIN_TOOLS)/bin/strip
K93_LD_ENV           := LD_LIBRARY_PATH=$(DARWIN_TOOLS)/lib

# --- Deadlock-Safe Build Lock Guard ---
K93_LOCK_FILE        ?= /tmp/k93-kit-build.lock
K93_LOCK_HELD        := $(shell sh -c ' \
	[ -e "$(K93_LOCK_FILE)" ] || exit 1; \
	ino=$$(stat -c %i "$(K93_LOCK_FILE)" 2>/dev/null) || exit 1; \
	pid=$$$$; \
	while [ "$$pid" -gt 1 ] 2>/dev/null; do \
		if awk -v p="$$pid" -v i="$$ino" '\''$$1 ~ /^[0-9]+:/ && $$2 == "FLOCK" && $$5 == p && $$6 ~ (":" i "$$") { found=1 } END { exit !found }'\'' /proc/locks 2>/dev/null; then \
			echo 1; exit 0; \
		fi; \
		pid=$$(awk '\''/^PPid:/ { print $$2 }'\'' /proc/$$pid/status 2>/dev/null); \
		[ -n "$$pid" ] || break; \
	done; \
	echo 0')

ifeq ($(K93_LOCK_HELD),1)
  K93_FLOCK :=
else
  K93_FLOCK := flock $(K93_LOCK_FILE)
endif

# --- Opt-In Feature Flags ---
K93_SYSROOT_MBEDTLS  := $(shell test -f "$(MBEDTLS_DIR)/lib/libmbedtls.a" && echo 1 || echo 0)
K93_USE_MBEDTLS      ?= $(K93_SYSROOT_MBEDTLS)
K93_USE_TELEMETRY    ?= 1
K93_USE_SECRET_STORE ?= 1
K93_USE_DISCOVERY    ?= 1
K93_USE_GLES2        ?= 0
K93_USE_VIDEOTOOLBOX ?= 0
K93_USE_AUDIO_MIDI   ?= 0
K93_USE_VTERM        ?= 0
K93_USE_MD4C         ?= 1
K93_USE_YYJSON       ?= 1
K93_USE_MINIZ        ?= 1

# Optional prebuilt armv7 sysroot libraries (install via sysroot/scripts/build_optional_libs.sh)
K93_USE_ZSTD         ?= 0
K93_USE_WASM3        ?= 0
K93_USE_POCKETPY     ?= 0
K93_USE_TSF          ?= 0
K93_USE_LIBSODIUM    ?= 0
K93_USE_LIBSSH       ?= 0
K93_USE_JPEG_TURBO   ?= 0

# Terminal GLES view requires GLES2 context
ifeq ($(K93_USE_VTERM),1)
  K93_USE_GLES2 := 1
endif

# --- Compiler Flags (Strict for kit/app, relaxed for vendored third_party) ---
K93_TARGET_FLAGS     := -target armv7-apple-ios8.0 -arch armv7 -miphoneos-version-min=8.0 -isysroot $(SDK)

K93_INCLUDES         := -I$(K93_KIT_DIR)/include \
                        -I$(K93_KIT_DIR)/src \
                        -I$(K93_KIT_DIR)/third_party \
                        -I$(K93_KIT_DIR)/third_party/miniz \
                        -I$(K93_KIT_DIR)/third_party/yyjson \
                        -I$(K93_KIT_DIR)/third_party/md4c \
                        -I$(K93_KIT_DIR)/third_party/libvterm/include

K93_FEATURE_DEFS     := -DK93_USE_TELEMETRY=$(K93_USE_TELEMETRY) \
                        -DK93_USE_SECRET_STORE=$(K93_USE_SECRET_STORE) \
                        -DK93_USE_DISCOVERY=$(K93_USE_DISCOVERY) \
                        -DK93_USE_GLES2=$(K93_USE_GLES2) \
                        -DK93_USE_VIDEOTOOLBOX=$(K93_USE_VIDEOTOOLBOX) \
                        -DK93_USE_AUDIO_MIDI=$(K93_USE_AUDIO_MIDI) \
                        -DK93_USE_VTERM=$(K93_USE_VTERM) \
                        -DK93_USE_MD4C=$(K93_USE_MD4C) \
                        -DK93_USE_YYJSON=$(K93_USE_YYJSON) \
                        -DK93_USE_MINIZ=$(K93_USE_MINIZ)

ifeq ($(K93_USE_MBEDTLS),1)
  K93_FEATURE_DEFS   += -DHAVE_MBEDTLS=1
  K93_INCLUDES       += -I$(MBEDTLS_DIR)/include
  K93_MBEDTLS_LIBS   := -L$(MBEDTLS_DIR)/lib -lmbedtls -lmbedx509 -lmbedcrypto
else
  K93_FEATURE_DEFS   += -DHAVE_MBEDTLS=0
  ifeq ($(K93_SYSROOT_MBEDTLS),1)
    K93_MBEDTLS_LIBS := -L$(MBEDTLS_DIR)/lib -lmbedtls -lmbedx509 -lmbedcrypto
  else
    K93_MBEDTLS_LIBS :=
  endif
endif

# --- Optional Prebuilt armv7 Sysroot Library Wiring ---
K93_OPT_SYSLIBS      :=

ifeq ($(K93_USE_ZSTD),1)
  K93_FEATURE_DEFS   += -DK93_USE_ZSTD=1
  K93_INCLUDES       += -I$(K93_OPT_LIBS_DIR)/zstd/include
  K93_OPT_SYSLIBS    += -L$(K93_OPT_LIBS_DIR)/zstd/lib -lzstd
endif

ifeq ($(K93_USE_WASM3),1)
  K93_FEATURE_DEFS   += -DK93_USE_WASM3=1
  K93_INCLUDES       += -I$(K93_OPT_LIBS_DIR)/wasm3/include
  K93_OPT_SYSLIBS    += -L$(K93_OPT_LIBS_DIR)/wasm3/lib -lwasm3
endif

ifeq ($(K93_USE_POCKETPY),1)
  K93_FEATURE_DEFS   += -DK93_USE_POCKETPY=1
  K93_INCLUDES       += -I$(K93_OPT_LIBS_DIR)/pocketpy/include
  K93_OPT_SYSLIBS    += -L$(K93_OPT_LIBS_DIR)/pocketpy/lib -lpocketpy
endif

ifeq ($(K93_USE_TSF),1)
  K93_FEATURE_DEFS   += -DK93_USE_TSF=1
  K93_INCLUDES       += -I$(K93_OPT_LIBS_DIR)/tinysoundfont/include
endif

ifeq ($(K93_USE_LIBSODIUM),1)
  K93_FEATURE_DEFS   += -DK93_USE_LIBSODIUM=1
  K93_INCLUDES       += -I$(K93_OPT_LIBS_DIR)/libsodium/include
  K93_OPT_SYSLIBS    += -L$(K93_OPT_LIBS_DIR)/libsodium/lib -lsodium
endif

ifeq ($(K93_USE_LIBSSH),1)
  K93_FEATURE_DEFS   += -DK93_USE_LIBSSH=1
  K93_INCLUDES       += -I$(K93_OPT_LIBS_DIR)/libssh/include
  K93_OPT_SYSLIBS    += -L$(K93_OPT_LIBS_DIR)/libssh/lib -lssh
endif

ifeq ($(K93_USE_JPEG_TURBO),1)
  K93_FEATURE_DEFS   += -DK93_USE_JPEG_TURBO=1
  K93_INCLUDES       += -I$(K93_OPT_LIBS_DIR)/libjpeg-turbo/include
  K93_OPT_SYSLIBS    += -L$(K93_OPT_LIBS_DIR)/libjpeg-turbo/lib -lturbojpeg
endif

K93_COMMON_CFLAGS    := $(K93_TARGET_FLAGS) -Os -Wall -Wextra -Werror -fvisibility=hidden $(K93_FEATURE_DEFS)
K93_C_CFLAGS         := $(K93_COMMON_CFLAGS) -std=c99
K93_OBJC_CFLAGS      := $(K93_COMMON_CFLAGS) -fobjc-arc -fobjc-abi-version=2

# Vendored third_party C99 sources compile WITHOUT -Werror so upstream code stays intact
K93_THIRD_PARTY_CFLAGS := $(K93_TARGET_FLAGS) -Os -std=c99 -fvisibility=hidden \
                          -Wno-unused-function -Wno-unused-parameter -Wno-sign-compare \
                          -Wno-missing-field-initializers -Wno-implicit-fallthrough \
                          -Wno-deprecated-declarations

# --- iOS Frameworks & Linker Flags ---
K93_FRAMEWORKS       := -framework Foundation \
                        -framework CoreFoundation \
                        -framework UIKit \
                        -framework Accelerate \
                        -framework CoreGraphics \
                        -framework CoreText \
                        -framework ImageIO \
                        -framework QuartzCore \
                        -framework CFNetwork \
                        -framework Security \
                        -framework SystemConfiguration \
                        -framework MobileCoreServices

K93_NEED_COREVIDEO   := 0
K93_NEED_AVFOUNDATION := 0

ifeq ($(K93_USE_GLES2),1)
  K93_FRAMEWORKS     += -framework OpenGLES
  K93_NEED_COREVIDEO := 1
endif

ifeq ($(K93_USE_VIDEOTOOLBOX),1)
  K93_FRAMEWORKS        += -framework VideoToolbox -framework CoreMedia
  K93_NEED_COREVIDEO    := 1
  K93_NEED_AVFOUNDATION := 1
endif

ifeq ($(K93_USE_AUDIO_MIDI),1)
  K93_FRAMEWORKS        += -framework AudioToolbox -framework CoreAudio -framework CoreMIDI
  K93_NEED_AVFOUNDATION := 1
endif

ifeq ($(K93_NEED_COREVIDEO),1)
  K93_FRAMEWORKS     += -framework CoreVideo
endif

ifeq ($(K93_NEED_AVFOUNDATION),1)
  K93_FRAMEWORKS     += -framework AVFoundation
endif

K93_LIBS             := -lobjc -lsqlite3 $(K93_OPT_SYSLIBS) $(K93_EXTRA_LIBS) $(K93_MBEDTLS_LIBS) -lz -lm
K93_LDFLAGS          := $(K93_TARGET_FLAGS) -fuse-ld=$(K93_LD_BIN) -ObjC -Wl,-dead_strip \
                        $(K93_FRAMEWORKS) $(K93_EXTRA_FRAMEWORKS) $(K93_LIBS) $(K93_EXTRA_LDFLAGS)

# ==============================================================================
# App Build & Packaging Rules (active unless K93_KIT_DEFS_ONLY=1)
# ==============================================================================
ifneq ($(K93_KIT_DEFS_ONLY),1)

K93_APP_NAME         ?= K93App
K93_APP_PKG          ?= org.olekkut.k93app
K93_APP_VERSION      ?= 1.0.0
K93_BUILD_DIR        ?= build
K93_OBJ_DIR          := $(K93_BUILD_DIR)/obj
K93_APP_BUNDLE       := $(K93_BUILD_DIR)/$(K93_APP_NAME).app
K93_APP_BIN          := $(K93_APP_BUNDLE)/$(K93_APP_NAME)
K93_RESOURCES_DIR    ?= resources
K93_PACKAGING_DIR    ?= packaging/DEBIAN
K93_DEB_STAGE        := $(K93_BUILD_DIR)/deb-stage
K93_DEB_OUT_DIR      ?= $(HOME)/k93a-out/$(K93_APP_NAME)
K93_DEB_OUT          := $(K93_DEB_OUT_DIR)/$(K93_APP_PKG)_$(K93_APP_VERSION)_iphoneos-arm.deb

# Auto-discover app sources unless explicitly specified via K93_APP_SRCS
ifdef K93_APP_SRCS
  K93_APP_M_SRCS     := $(filter %.m,$(K93_APP_SRCS))
  K93_APP_C_SRCS     := $(filter %.c,$(K93_APP_SRCS))
else
  K93_APP_M_SRCS     ?= $(sort $(wildcard src/*.m src/*/*.m))
  K93_APP_C_SRCS     ?= $(sort $(wildcard src/*.c src/*/*.c))
endif

K93_APP_M_OBJS       := $(patsubst %.m,$(K93_OBJ_DIR)/%.o,$(K93_APP_M_SRCS))
K93_APP_C_OBJS       := $(patsubst %.c,$(K93_OBJ_DIR)/%.o,$(K93_APP_C_SRCS))
K93_APP_OBJS         := $(K93_APP_M_OBJS) $(K93_APP_C_OBJS)
K93_APP_INCLUDES     ?= -Isrc

# Select either unified libK93ApplianceKit.a (when all optional hardware modules enabled)
# or modular static archives so -ObjC never pulls disabled frameworks into slim apps.
ifeq ($(K93_USE_GLES2)$(K93_USE_VIDEOTOOLBOX)$(K93_USE_AUDIO_MIDI)$(K93_USE_VTERM),1111)
  K93_KIT_ARCHIVES   := $(K93_KIT_DIR)/build/libK93ApplianceKit.a \
                        $(K93_KIT_DIR)/build/libK93ThirdParty.a
else
  K93_KIT_ARCHIVES   := $(K93_KIT_DIR)/build/modules/libK93KitBase.a
  ifeq ($(K93_USE_GLES2),1)
    K93_KIT_ARCHIVES += $(K93_KIT_DIR)/build/modules/libK93KitGLES2.a
  endif
  ifeq ($(K93_USE_VTERM),1)
    K93_KIT_ARCHIVES += $(K93_KIT_DIR)/build/modules/libK93KitVTerm.a
  endif
  ifeq ($(K93_USE_VIDEOTOOLBOX),1)
    K93_KIT_ARCHIVES += $(K93_KIT_DIR)/build/modules/libK93KitVideo.a
  endif
  ifeq ($(K93_USE_AUDIO_MIDI),1)
    K93_KIT_ARCHIVES += $(K93_KIT_DIR)/build/modules/libK93KitAudio.a
  endif
  K93_KIT_ARCHIVES   += $(K93_KIT_DIR)/build/libK93ThirdParty.a
endif

K93_APP_ICONS        := $(wildcard $(K93_RESOURCES_DIR)/Icon-*.png)
K93_BUNDLE_ICONS     := $(patsubst $(K93_RESOURCES_DIR)/%,$(K93_APP_BUNDLE)/%,$(K93_APP_ICONS))
K93_APP_FONTS        := $(wildcard $(K93_RESOURCES_DIR)/fonts/*.ttf $(K93_RESOURCES_DIR)/fonts/*.otf)
K93_BUNDLE_FONTS     := $(patsubst $(K93_RESOURCES_DIR)/fonts/%,$(K93_APP_BUNDLE)/fonts/%,$(K93_APP_FONTS))
K93_APP_FONT_LICS    := $(wildcard $(K93_RESOURCES_DIR)/fonts/*.txt)
K93_BUNDLE_FONT_LICS := $(patsubst $(K93_RESOURCES_DIR)/fonts/%,$(K93_APP_BUNDLE)/fonts/%,$(K93_APP_FONT_LICS))
K93_BUNDLE_PLIST     := $(K93_APP_BUNDLE)/Info.plist

.PHONY: all check-sdk kit-libs app deb gates test hil-verify clean

all: app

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
		(echo "ERROR: K93_USE_MBEDTLS=1 but $(MBEDTLS_DIR)/lib/libmbedtls.a not found"; exit 1)
endif
ifeq ($(K93_USE_ZSTD),1)
	@test -f "$(K93_OPT_LIBS_DIR)/zstd/lib/libzstd.a" || \
		(echo "ERROR: K93_USE_ZSTD=1 but libzstd.a not installed (run sysroot/scripts/build_optional_libs.sh zstd)"; exit 1)
endif
ifeq ($(K93_USE_WASM3),1)
	@test -f "$(K93_OPT_LIBS_DIR)/wasm3/lib/libwasm3.a" || \
		(echo "ERROR: K93_USE_WASM3=1 but libwasm3.a not installed (run sysroot/scripts/build_optional_libs.sh wasm3)"; exit 1)
endif
ifeq ($(K93_USE_POCKETPY),1)
	@test -f "$(K93_OPT_LIBS_DIR)/pocketpy/lib/libpocketpy.a" || \
		(echo "ERROR: K93_USE_POCKETPY=1 but libpocketpy.a not installed (run sysroot/scripts/build_optional_libs.sh pocketpy)"; exit 1)
endif
ifeq ($(K93_USE_TSF),1)
	@test -f "$(K93_OPT_LIBS_DIR)/tinysoundfont/include/tsf.h" || \
		(echo "ERROR: K93_USE_TSF=1 but tsf.h not installed (run sysroot/scripts/build_optional_libs.sh tinysoundfont)"; exit 1)
endif
ifeq ($(K93_USE_LIBSODIUM),1)
	@test -f "$(K93_OPT_LIBS_DIR)/libsodium/lib/libsodium.a" || \
		(echo "ERROR: K93_USE_LIBSODIUM=1 but libsodium.a not installed (run sysroot/scripts/build_optional_libs.sh libsodium)"; exit 1)
endif
ifeq ($(K93_USE_LIBSSH),1)
	@test -f "$(K93_OPT_LIBS_DIR)/libssh/lib/libssh.a" || \
		(echo "ERROR: K93_USE_LIBSSH=1 but libssh.a not installed (run sysroot/scripts/build_optional_libs.sh libssh)"; exit 1)
endif
ifeq ($(K93_USE_JPEG_TURBO),1)
	@test -f "$(K93_OPT_LIBS_DIR)/libjpeg-turbo/lib/libturbojpeg.a" || \
		(echo "ERROR: K93_USE_JPEG_TURBO=1 but libturbojpeg.a not installed (run sysroot/scripts/build_optional_libs.sh libjpeg-turbo)"; exit 1)
endif

kit-libs: check-sdk
	@for lib in $(K93_KIT_ARCHIVES); do \
		if [ ! -f "$$lib" ]; then \
			echo "Building missing K93ApplianceKit static libraries in $(K93_KIT_DIR)..."; \
			$(MAKE) -C "$(K93_KIT_DIR)" K93_USE_MBEDTLS=$(K93_USE_MBEDTLS) kit; \
			break; \
		fi; \
	done

$(K93_OBJ_DIR)/%.o: %.m
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_OBJC_CFLAGS) $(K93_INCLUDES) $(K93_APP_INCLUDES) $(K93_EXTRA_CFLAGS) -MMD -MP -c -o $@ $<

$(K93_OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(K93_FLOCK) $(K93_CC) $(K93_C_CFLAGS) $(K93_INCLUDES) $(K93_APP_INCLUDES) $(K93_EXTRA_CFLAGS) -MMD -MP -c -o $@ $<

-include $(K93_APP_OBJS:.o=.d)

$(K93_APP_BIN): kit-libs $(K93_APP_OBJS)
	@test -n "$(K93_APP_OBJS)" || (echo "ERROR: No app sources found (set K93_APP_SRCS or place sources under src/)"; exit 1)
	@mkdir -p $(K93_APP_BUNDLE)
	$(K93_FLOCK) env $(K93_LD_ENV) $(K93_CC) $(K93_LDFLAGS) -o $@ $(K93_APP_OBJS) $(K93_KIT_ARCHIVES)
	$(LDID) -S $@
	@chmod 0755 $@
	@ls -lh $@

$(K93_BUNDLE_PLIST): $(K93_RESOURCES_DIR)/Info.plist
	@mkdir -p $(K93_APP_BUNDLE)
	cp -f $< $@

$(K93_APP_BUNDLE)/%.png: $(K93_RESOURCES_DIR)/%.png
	@mkdir -p $(K93_APP_BUNDLE)
	cp -f $< $@

$(K93_APP_BUNDLE)/fonts/%: $(K93_RESOURCES_DIR)/fonts/%
	@mkdir -p $(K93_APP_BUNDLE)/fonts
	cp -f $< $@

app: check-sdk $(K93_APP_BIN) $(K93_BUNDLE_PLIST) $(K93_BUNDLE_ICONS) $(K93_BUNDLE_FONTS) $(K93_BUNDLE_FONT_LICS)
	@chmod 0755 $(K93_APP_BIN)

deb: app
	@test -f "$(K93_PACKAGING_DIR)/control" || (echo "ERROR: $(K93_PACKAGING_DIR)/control missing"; exit 1)
	@test -f "$(K93_APP_BUNDLE)/Info.plist" || (echo "ERROR: $(K93_RESOURCES_DIR)/Info.plist missing"; exit 1)
	@rm -rf $(K93_DEB_STAGE)
	@mkdir -p $(K93_DEB_STAGE)/DEBIAN $(K93_DEB_STAGE)/Applications $(K93_DEB_OUT_DIR)
	@cp -f $(K93_PACKAGING_DIR)/control $(K93_DEB_STAGE)/DEBIAN/control
	@chmod 0644 $(K93_DEB_STAGE)/DEBIAN/control
	@if [ -f "$(K93_PACKAGING_DIR)/postinst" ]; then \
		cp -f "$(K93_PACKAGING_DIR)/postinst" "$(K93_DEB_STAGE)/DEBIAN/postinst"; \
		chmod 0755 "$(K93_DEB_STAGE)/DEBIAN/postinst"; \
	fi
	@if [ -f "$(K93_PACKAGING_DIR)/postrm" ]; then \
		cp -f "$(K93_PACKAGING_DIR)/postrm" "$(K93_DEB_STAGE)/DEBIAN/postrm"; \
		chmod 0755 "$(K93_DEB_STAGE)/DEBIAN/postrm"; \
	fi
	@cp -a $(K93_APP_BUNDLE) $(K93_DEB_STAGE)/Applications/
	@chmod 0755 $(K93_DEB_STAGE)/Applications $(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app
	@chmod 0644 $(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app/Info.plist
	@if ls $(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app/Icon-*.png >/dev/null 2>&1; then \
		chmod 0644 $(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app/Icon-*.png; \
	fi
	@if [ -d "$(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app/fonts" ]; then \
		chmod 0755 "$(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app/fonts"; \
		find "$(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app/fonts" -type f -exec chmod 0644 {} +; \
	fi
	@chmod 0755 $(K93_DEB_STAGE)/Applications/$(K93_APP_NAME).app/$(K93_APP_NAME)
	$(K93_FLOCK) fakeroot dpkg-deb -Zgzip -b $(K93_DEB_STAGE) $(K93_DEB_OUT)
	@ls -lh $(K93_DEB_OUT)

gates:
	$(K93_FLOCK) python3 $(K93_KIT_DIR)/scripts/k93_gates.py --repo . --binary $(K93_APP_BIN)

test:
	@if [ -f tests/run_host_tests.py ]; then \
		$(K93_FLOCK) python3 tests/run_host_tests.py; \
	else \
		echo "No tests/run_host_tests.py found; running static gates..."; \
		$(K93_FLOCK) python3 $(K93_KIT_DIR)/scripts/k93_gates.py --repo . --binary $(K93_APP_BIN); \
	fi

hil-verify: deb
	python3 $(K93_KIT_DIR)/scripts/hil_verify.py --app-name $(K93_APP_NAME) --deb $(K93_DEB_OUT) $(K93_HIL_ARGS)

clean:
	rm -rf $(K93_BUILD_DIR)

endif
