# Convenience front end to the CMake build; on macOS it also packages Rill.app into a DMG.
#
#   make            Release build: build-release/src/app/Rill.app on macOS, .../rill elsewhere
#   make run        build, then start it
#   make dmg        (macOS) bundle Qt into a copy of the app, sign it, and wrap it in
#                   build-release/Rill-<version>-<arch>.dmg with an Applications shortcut
#   make test       Debug build with the test suite, then run it (build-tests/)
#   make clean      remove build-release/ and build-tests/
#
# Overrides: QT_PREFIX (default `brew --prefix` on macOS), SIGN_IDENTITY (default "-", ad hoc),
# NOTARY_PROFILE (notarytool credentials; needs a Developer ID in SIGN_IDENTITY), GENERATOR (default Ninja),
# CMAKE_FLAGS, CTEST_FLAGS, BUILD_DIR, TEST_DIR, MACDEPLOYQT, EXTRA_LIBRARIES (to put in the bundle, because
# macdeployqt does not find them). scripts/macos-release.sh sets them for a release.

SHELL := /bin/bash
.SHELLFLAGS := -eu -o pipefail -c
.DEFAULT_GOAL := app

UNAME     := $(shell uname -s)
ARCH      := $(shell uname -m)
VERSION   := $(shell sed -n 's/^project.rill VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
BUILD_DIR ?= build-release
TEST_DIR  ?= build-tests
GENERATOR ?= Ninja
SIGN_IDENTITY ?= -
NOTARY_PROFILE ?=
CMAKE_FLAGS ?=
CTEST_FLAGS ?=
EXTRA_LIBRARIES ?=

ifeq ($(UNAME),Darwin)
QT_PREFIX   ?= $(shell brew --prefix 2>/dev/null)
APP         := $(BUILD_DIR)/src/app/Rill.app
# macdeployqt ships with qtbase; Homebrew may or may not link it into its bin/.
MACDEPLOYQT ?= $(firstword $(wildcard $(QT_PREFIX)/bin/macdeployqt $(QT_PREFIX)/opt/qtbase/bin/macdeployqt \
                 $(QT_PREFIX)/opt/qt/bin/macdeployqt) $(shell command -v macdeployqt 2>/dev/null))
else
APP         := $(BUILD_DIR)/src/app/rill
endif
STAGE := $(BUILD_DIR)/dmg
DMG   := $(BUILD_DIR)/Rill-$(VERSION)-$(ARCH).dmg
CMAKE_CONFIGURE := cmake -S . -G "$(GENERATOR)" $(if $(QT_PREFIX),-DCMAKE_PREFIX_PATH="$(QT_PREFIX)") $(CMAKE_FLAGS)

.PHONY: app run dmg test clean help

app:
	$(CMAKE_CONFIGURE) -B "$(BUILD_DIR)" -DCMAKE_BUILD_TYPE=Release -DRILL_BUILD_TESTS=OFF
	cmake --build "$(BUILD_DIR)"

run: app
ifeq ($(UNAME),Darwin)
	open "$(APP)"
else
	"$(APP)"
endif

ifeq ($(UNAME),Darwin)
dmg: app
	@[ -n "$(MACDEPLOYQT)" ] || { echo "make dmg: macdeployqt not found; install Qt (brew install qt) or set MACDEPLOYQT" >&2; exit 1; }
	rm -rf "$(STAGE)" "$(DMG)"
	mkdir -p "$(STAGE)"
	ditto "$(APP)" "$(STAGE)/Rill.app"
	"$(MACDEPLOYQT)" "$(STAGE)/Rill.app" -qmldir="$(CURDIR)/src/app/qml" -always-overwrite
	for library in $(EXTRA_LIBRARIES); do ditto "$$library" "$(STAGE)/Rill.app/Contents/Frameworks/$$(basename "$$library")"; done
	minimum=$$(xcrun vtool -show-build "$(STAGE)/Rill.app/Contents/MacOS/Rill" | awk '$$1 == "minos" { v = $$2 } END { print v }'); \
		plutil -replace LSMinimumSystemVersion -string "$$minimum" "$(STAGE)/Rill.app/Contents/Info.plist"
	scripts/macos-sign.sh "$(STAGE)/Rill.app" "$(SIGN_IDENTITY)"
	# The app needs its own ticket to start on a Mac that is offline, because it leaves the DMG behind.
	[ -z "$(NOTARY_PROFILE)" ] || scripts/macos-notarize.sh "$(STAGE)/Rill.app" "$(NOTARY_PROFILE)"
	ln -s /Applications "$(STAGE)/Applications"
	hdiutil create -volname "Rill $(VERSION)" -srcfolder "$(STAGE)" -ov -format ULMO "$(DMG)"
	[ "$(SIGN_IDENTITY)" = - ] || codesign --sign "$(SIGN_IDENTITY)" --timestamp "$(DMG)"
	[ -z "$(NOTARY_PROFILE)" ] || scripts/macos-notarize.sh "$(DMG)" "$(NOTARY_PROFILE)"
	hdiutil verify "$(DMG)"
	@echo "Built $(DMG)"
else
dmg:
	@echo "make dmg: a DMG can only be built on macOS" >&2; exit 1
endif

test:
	$(CMAKE_CONFIGURE) -B "$(TEST_DIR)" -DCMAKE_BUILD_TYPE=Debug -DRILL_BUILD_TESTS=ON
	cmake --build "$(TEST_DIR)"
	ctest --test-dir "$(TEST_DIR)" --output-on-failure --no-tests=error $(CTEST_FLAGS)

clean:
	rm -rf "$(BUILD_DIR)" "$(TEST_DIR)"

help:
	@sed -n '1,/^$$/s/^# \{0,1\}//p' $(firstword $(MAKEFILE_LIST))
