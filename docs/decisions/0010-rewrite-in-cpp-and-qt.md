# 0010 — Rewrite Ghost Run in C++ with Qt Widgets and KDE Frameworks

Status: accepted (2026-12-03). Replaces the GTK4/libadwaita app of 0003 and,
when the rewrite is done, the Rust code of 0001. Work is tracked in the
"C++ rewrite" milestone; #85 is closed in its favour.

## Context

The 2026-11-28 UI review (#85, #88, #91, #93) found Ghost Run large and
un-KDE-like on Liam's Plasma desktops. Our own CSS was fixed, but the rest
comes from libadwaita: 34 px bold buttons, 47 px header bars, 50 px rows, no
density setting, and Breeze can't style it. The only full fix is a Qt UI:
real Breeze, the Plasma font, scaling and colour scheme, menus, dense item
views and KDE file dialogs.

Qt from Rust means CXX-Qt, which is pre-1.0 and changes its API between
releases, or a hand-made bridge with the screens in C++ and everything else
in Rust. Liam chose neither: one language is worth more than keeping the
Rust code, and with Claude writing it, a full rewrite is not the months it
would be by hand. The cost that remains is checking it against real
footage, Resolve and the NAS, so the plan keeps that small.

Liam's answers (2026-12-03):

- Overlays may differ from the Rust renders by anti-aliasing; times, layout
  and colours must be exact.
- The old ingest window ("History and recovery") is dropped; the Inbox
  covers it.
- The Rust app gets bug fixes only until the switch.
- KDE Frameworks 6 is fine as a dependency.

## Decision

**One C++ code base.** C++23, CMake, Qt 6 (Widgets, Network, Svg; 6.8 or
newer, so Debian 13 and Fedora 44 both build it) and KDE Frameworks 6
(CoreAddons for About, DBusAddons for one instance, Notifications,
ConfigWidgets for the colour scheme, XmlGui for menus and shortcuts). Tests
are QtTest under CTest. clang-format and clang-tidy replace rustfmt and
clippy, and CI also builds with ASan and UBSan.

| Rust | C++ |
| --- | --- |
| `rusqlite` | the sqlite3 C API behind a small wrapper (not QtSql: we need the online backup API, #74) |
| `postgres` | libpq; `db.rs`'s one SQL layer for both stays |
| `serde_norway` + `yaml.rs` | yaml-cpp to read; our PyYAML-exact writer ported as it is |
| `toml` | toml++ |
| JSON, `ureq`, `sha2`, `regex` | QJsonDocument, QNetworkAccessManager, QCryptographicHash, QRegularExpression |
| `clap` | QCommandLineParser |
| `tokio`, threads | QThreadPool, QProcess, `std::jthread` |
| `fontdue` (overlay glyphs) | FreeType, which Qt itself uses: `QRawFont` needs a `QGuiApplication`, which `rtimer` and the encoder threads don't have |
| `resvg`, cairo | QPainter on QImage, Qt SVG |

`resolve_bridge.py` stays Python (Resolve's scripting API is Python), as do
its tests, `release.py`, `edit_check.py` and `catalog-db-setup.sh`.

**Nothing on disk changes.** `timer_db.yaml` (schema v2), `library.sqlite3`
(schema 13), the machine database, the shared catalog in Postgres,
`settings.toml`, the ingest journal, `strava.json`, the NAS layout and the
release tarball's layout stay exactly as the Rust app writes them. The C++
app opens existing data with no migration, and while both exist the desktop
and laptop can run different ones against the shared catalog.

**The Rust code is the reference until the switch.** Each port is checked
against it on the same inputs, in CI: `rtimer`'s transcript
(`scripts/golden.sh`, which already takes `RTIMER=`), run databases byte for
byte, auto-markers CSVs, the catalog after a scan of generated footage, and
overlay frames within a small per-pixel tolerance.

**Layout.** `CMakeLists.txt` at the root, sources in `src/` (`timer/`,
`render/`, `align/`, `ingest/`, `library/`, `app/`, `cli/`), tests in
`tests/cpp/`. Until the switch the app is built as `ghost-run-next`
(`make install-next` puts it beside the Rust app) and `rtimer` as
`rtimer-next`; releases stay on the Rust app.

**Order** (one issue each in the milestone):

0. This decision, the CMake tree, the C++ CI job, an empty window.
1. Run database and timing (`timer-core`); gate: `golden.sh` against the C++ `rtimer`.
2. Overlay rendering and the ffmpeg encode plan (`timer-render`); gate: frames, and fps on the desktop.
3. Auto-markers (`timer-align`); gate: CSVs match.
4. The rest of `rtimer`.
5. `ingest`.
6. `library`: database layer, store (schema 13), scan, probe, settings, roots, backups.
7. `library`: proxies, previews, thumbnails, frames, hydrate, relink, auto, organise, videos, kinds, features, brand, cards.
8. `library`: shared catalog, Resolve's database, Strava, updates, power.
9. Window: sidebar, menu, shortcuts, Settings, jobs drawer and task list, one instance, Breeze.
10. Library page. **Liam tests.**
11. Time page. **Liam tests.**
12. Inbox/Import.
13. Tracks.
14. Videos.
15. Updates, About, Strava.
16. The switch: `v3.0.0`, `ghost-run` is the C++ build. A Rust release first
    teaches the updater to say which packages to install when the new build
    won't start (it already refuses to swap one that won't). **Liam tests on
    both machines first.**
17. Remove the Rust code, Cargo and its CI.

## Consequences

- C++ loses Rust's memory and thread safety; sanitizer builds, clang-tidy and
  the comparison tests carry that.
- CI's C++ job runs in the `fedora:44` container (GitHub's Ubuntu image has
  Qt 6.4 and no KDE Frameworks 6), the same one the release is built in.
- Ghost Run needs Qt 6 and KDE Frameworks 6 in the box it runs from.
- Until step 16, a fix to the Rust app also goes into the C++ code if that
  part is already ported.
