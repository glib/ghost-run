//! Writes how the library crate stores things, for the C++ port to read and
//! write the same (tests/fixtures/library/, decision 0010 step 6): the app's
//! settings as TOML, a catalog and machine file made by the Rust code, and a
//! dump of every row in them. With `scan`, scans footage folders into a new
//! library and prints its rows, to compare with the C++ scan of the same
//! files. Goes with the rest of the Rust code at the switch.
//!
//!   cargo run -q -p library --example references -- tests/fixtures/library
//!   cargo run -q -p library --example references -- scan <library> <nas> <local> <folder>...

use library::db::{Db, Value};
use library::footage::Roots;
use library::settings::*;
use library::{Clip, Draft, Library, MediaInfo, ProxyState, Rendered};
use std::{fs, path::Path, path::PathBuf};

fn info(n: u32) -> MediaInfo {
    MediaInfo {
        codec: "hevc".into(),
        width: 3840,
        height: 2160,
        fps_num: 30000,
        fps_den: 1001,
        frames: Some(6806 + i64::from(n)),
        duration_seconds: Some(227.093533 + f64::from(n) / 3.0),
        timecode: Some("07:52:36;12".into()),
        rotation: -180,
        creation_time: Some("2026-08-17T07:52:36.000000Z".into()),
        has_audio: n.is_multiple_of(2),
    }
}

/// Every row of every table in `db`, one per line, values as `{:?}`;
/// `updated_ms` is left out (it's the time of writing).
pub fn dump(db: &Db) -> String {
    let mut out = String::new();
    let tables: Vec<String> = db
        .query(
            "SELECT name FROM sqlite_master WHERE type = 'table' ORDER BY name",
            &[],
        )
        .unwrap()
        .iter()
        .map(|r| r.get(0).unwrap())
        .collect();
    for table in tables {
        let columns: Vec<String> = db
            .query(
                &format!("SELECT name FROM pragma_table_info('{table}') ORDER BY cid"),
                &[],
            )
            .unwrap()
            .iter()
            .map(|r| r.get::<String>(0).unwrap())
            .filter(|c| c != "updated_ms")
            .collect();
        out.push_str(&format!("[{table}] {}\n", columns.join(", ")));
        let rows = db
            .query(
                &format!("SELECT {} FROM {table} ORDER BY 1, 2", columns.join(", ")),
                &[],
            )
            .unwrap();
        for r in rows {
            let values: Vec<String> = (0..columns.len())
                .map(|i| match r.get::<Value>(i).unwrap() {
                    Value::Null => "NULL".to_owned(),
                    Value::Int(i) => i.to_string(),
                    Value::Real(f) => format!("{f:?}"),
                    Value::Text(t) => format!("{t:?}"),
                })
                .collect();
            out.push_str(&values.join(" | "));
            out.push('\n');
        }
    }
    out
}

fn dump_files(library: &Path) -> String {
    let machine = library.with_extension("machine.sqlite3");
    format!(
        "{}{}",
        dump(&Db::sqlite(library).unwrap()),
        dump(&Db::sqlite(&machine).unwrap())
    )
}

fn scan(args: &[String]) {
    let library = PathBuf::from(&args[0]);
    let roots = Roots {
        nas: Some(args[1].clone().into()),
        nas_online: true,
        local: Some(args[2].clone().into()),
        catalog: library.with_file_name("catalog"),
        other_locals: Vec::new(),
    };
    let folders: Vec<PathBuf> = args[3..].iter().map(PathBuf::from).collect();
    let lib = Library::open_in(&library, roots.nas.clone()).unwrap();
    library::scan::scan(&folders, &roots, &lib, &Default::default(), |_| {}).unwrap();
    drop(lib);
    print!("{}", dump_files(&library));
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().map(String::as_str) == Some("scan") {
        return scan(&args[1..]);
    }
    let dir = PathBuf::from(&args[0]);
    fs::create_dir_all(&dir).unwrap();

    // Settings: everything set, the defaults, and awkward text.
    let full = AppSettings {
        footage_folders: vec!["/media/a".into(), "/media/b c".into()],
        run_database: Some("/home/x/timer_db.yaml".into()),
        resolve_template: Some("/home/x/template.drp".into()),
        overlay_folder: Some("/out".into()),
        comparison: Comparison::Optimal,
        ghost: true,
        resolve_container: Some("resolve".into()),
        resolve_database: Some("Projects".into()),
        local_copies_gb: Some(80),
        kinds_folder: Some("/home/x/kinds".into()),
        brand_kit: Some("/home/x/brand/brand.toml".into()),
        previews_in_background: Some(false),
        updates: UpdatePolicy::Automatic,
        appearance: Appearance::System,
        window: Some(WindowSize {
            width: 1400,
            height: 900,
            maximized: true,
        }),
        text_scale: Some(1.25),
        high_contrast: Some(true),
    };
    fs::write(
        dir.join("settings.toml"),
        toml::to_string_pretty(&full).unwrap(),
    )
    .unwrap();
    fs::write(
        dir.join("settings-default.toml"),
        toml::to_string_pretty(&AppSettings::default()).unwrap(),
    )
    .unwrap();
    let odd = AppSettings {
        footage_folders: vec!["/media/it's \"x\"".into(), "C:\\clips".into()],
        updates: UpdatePolicy::Off,
        appearance: Appearance::Light,
        window: Some(WindowSize {
            width: -1,
            height: 0,
            maximized: false,
        }),
        text_scale: Some(2.0),
        ..AppSettings::default()
    };
    fs::write(
        dir.join("settings-odd.toml"),
        toml::to_string_pretty(&odd).unwrap(),
    )
    .unwrap();

    // A catalog: clips on the NAS and on this machine, with everything a
    // clip can have, plus drafts, references, targets, roots and renders.
    let path = dir.join("library.sqlite3");
    for f in [&path, &path.with_extension("machine.sqlite3")] {
        let _ = fs::remove_file(f);
        for ext in ["-wal", "-shm"] {
            let mut p = f.as_os_str().to_owned();
            p.push(ext);
            let _ = fs::remove_file(PathBuf::from(p));
        }
    }
    // SAFETY: single-threaded, before anything reads the environment.
    unsafe { std::env::set_var("GHOST_RUN_MACHINE", "Desk.local") };
    let lib = Library::open_in(&path, Some("/nas/footage".into())).unwrap();
    for (n, (p, recorded)) in [
        (
            "/nas/footage/2026/2026-08-17/DJI_20260817075236_0001_D.MP4",
            Some("2026-08-17 07:52:36"),
        ),
        ("/home/me/clips/GX010150.MP4", Some("2026-05-31 09:08:07")),
        ("/home/me/clips/broken.mp4", None),
    ]
    .into_iter()
    .enumerate()
    {
        let n = n as u32;
        let clip = Clip {
            path: p.into(),
            size: 1_000_000_000 * u64::from(n + 1) + 7,
            modified_ns: 1_788_000_000_123_456_789 + i64::from(n),
            recorded: recorded.map(str::to_owned),
            recorded_source: ["filename", "metadata", "modified"][n as usize].into(),
            info: (n < 2).then(|| info(n)),
            probe_error: (n == 2).then(|| "no video stream".to_owned()),
            proxy: match n {
                0 => ProxyState::Ready("/home/me/Editing/2026/Proxy/DJI.mov".into()),
                1 => ProxyState::Failed("proxy has 3 frames, the clip 4".into()),
                _ => ProxyState::Missing,
            },
            local: (n == 0).then(|| "/home/me/Editing/2026/DJI.MP4.mov".into()),
            preview: (n == 0).then(|| "/cat/DJI.MP4.1000000007.preview.mov".into()),
        };
        lib.upsert(&clip).unwrap();
    }
    lib.set_draft(
        Path::new("/nas/footage/2026/2026-08-17/DJI_20260817075236_0001_D.MP4"),
        &Draft {
            course_id: "course-1".into(),
            frames: [("Start".to_owned(), 10), ("Finish".to_owned(), 6800)].into(),
            confidence: [("Start".to_owned(), 0.8), ("Finish".to_owned(), 0.125)].into(),
            source: "auto".into(),
        },
    )
    .unwrap();
    lib.set_reference("course-1", "run_1").unwrap();
    lib.set_target("course-1", Some(151.5)).unwrap();
    lib.set_target("course-2", Some(0.1)).unwrap();
    lib.note_local_root(Some(Path::new("/home/me/Editing")))
        .unwrap();
    lib.set_rendered(&Rendered {
        run_id: "run_1".into(),
        clip: "/home/me/Editing/2026/DJI.MP4.mov".into(),
        overlay: "/home/me/Editing/2026/Overlays/DJI.MP4.overlay.mov".into(),
        first_frame: 30,
        timecode: "07:52:37;12".into(),
        fingerprint: "DJI.MP4:abc".into(),
        rendered_ms: 1_788_000_000_000,
    })
    .unwrap();
    drop(lib);
    // One file each, without the WAL beside it.
    for f in [&path, &path.with_extension("machine.sqlite3")] {
        Db::sqlite(f)
            .unwrap()
            .batch("PRAGMA journal_mode=DELETE;")
            .unwrap();
    }
    fs::write(dir.join("library-rows.txt"), dump_files(&path)).unwrap();
}
