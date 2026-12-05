# Ghost Run: build and install for the current user.
#   make install            # ~/.local/bin, launcher + icon in your app menu
#   make install PREFIX=... # elsewhere
#   make uninstall
#
# Inside a distrobox, the launcher starts the app through `distrobox enter`,
# because the binary uses the box's GTK libraries (CONTAINER_ID is set by
# distrobox; override with BOX=name).

PREFIX ?= $(HOME)/.local
APP_ID := io.github.glib.GhostRun
BOX ?= $(CONTAINER_ID)
BIN := $(PREFIX)/bin/ghost-run
EXEC := $(if $(BOX),distrobox enter $(BOX) -- $(BIN),$(BIN))

.PHONY: build check install uninstall cpp-build cpp-check cpp-format install-next
build:
	cargo build --release --locked -p ghost-run -p timer-cli

check:
	cargo fmt --all --check
	cargo clippy --all-targets --locked -- -D warnings
	cargo test --locked

install: build
	install -Dm755 target/release/ghost-run $(DESTDIR)$(BIN)
	install -Dm755 target/release/rtimer $(DESTDIR)$(PREFIX)/bin/rtimer
	# The icon first: the desktop notices a new launcher at once and looks up
	# its icon, and KDE remembers a miss for a while.
	install -Dm644 packaging/$(APP_ID).svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/$(APP_ID).svg
	install -d $(DESTDIR)$(PREFIX)/share/applications
	sed 's|@EXEC@|$(EXEC)|' packaging/$(APP_ID).desktop > $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop
	@$(if $(DESTDIR),true,sh packaging/refresh-menus.sh $(PREFIX)/share/applications $(PREFIX)/share/icons)
	@echo "Installed. Launcher runs: $(EXEC)"

uninstall:
	rm -f $(DESTDIR)$(BIN) $(DESTDIR)$(PREFIX)/bin/rtimer \
	  $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop \
	  $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/$(APP_ID).svg
	@$(if $(DESTDIR),true,sh packaging/refresh-menus.sh $(PREFIX)/share/applications $(PREFIX)/share/icons)

# The C++ rewrite (decision 0010). Without Qt 6 and KDE Frameworks 6 here,
# run these through scripts/cpp-dev.sh (e.g. `scripts/cpp-dev.sh make cpp-check`).
CPP_SOURCES = $(shell git ls-files --cached --others --exclude-standard '*.cpp' '*.h' 2>/dev/null)

cpp-build:
	cmake --preset dev
	cmake --build --preset dev

cpp-format:
	clang-format -i $(CPP_SOURCES)

# What CI's C++ job runs, minus the sanitizer build (`cmake --workflow` it
# with the asan presets to reproduce that).
cpp-check: cpp-build
	clang-format --dry-run --Werror $(CPP_SOURCES)
	ctest --preset dev
	run-clang-tidy -quiet -p build/dev '^$(CURDIR)/(src|tests)/.*\.cpp$$'

# ghost-run-next beside the Rust ghost-run, for trying ported pages.
NEXT_ID := $(APP_ID).Next
NEXT_BIN := $(PREFIX)/bin/ghost-run-next
NEXT_EXEC := $(if $(BOX),distrobox enter $(BOX) -- $(NEXT_BIN),$(NEXT_BIN))
install-next:
	cmake --preset release
	cmake --build --preset release
	install -Dm755 build/release/src/app/ghost-run-next $(DESTDIR)$(NEXT_BIN)
	install -d $(DESTDIR)$(PREFIX)/share/applications
	sed -e 's|@EXEC@|$(NEXT_EXEC)|' -e 's|^Name=Ghost Run$$|Name=Ghost Run (next)|' \
	  -e 's|^StartupWMClass=.*|StartupWMClass=ghost-run-next|' \
	  packaging/$(APP_ID).desktop > $(DESTDIR)$(PREFIX)/share/applications/$(NEXT_ID).desktop
	@$(if $(DESTDIR),true,sh packaging/refresh-menus.sh $(PREFIX)/share/applications $(PREFIX)/share/icons)
	@echo "Installed. Launcher runs: $(NEXT_EXEC)"
	@sh packaging/check-kde-look.sh
