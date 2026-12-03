//! Writes how the ingest crate stores a made-up batch, for the C++ port to
//! read and write byte for byte (tests/fixtures/ingest/, decision 0010
//! step 5): the journal's JSON (a batch header and its items, as `Jobs`
//! saves them), the pretty report `diagnostics::export` writes, and import
//! settings as TOML. Goes with the rest of the Rust code at the switch.
//!
//!   cargo run -q -p ingest --example references -- tests/fixtures/ingest

use ingest::{
    media::{Probe, Stream},
    model::*,
    settings::{Destination, Settings, Workflow},
};
use serde_json::json;
use std::{fs, path::PathBuf};

fn identity(n: u64) -> Identity {
    Identity {
        dev: 2049,
        ino: 1000 + n,
        size: 123_456_789 * n,
        mtime: 1_788_000_000 + n as i64,
        mtime_ns: 123_456_789,
        ctime: 1_788_000_100,
        ctime_ns: 0,
    }
}

fn stream(index: u32, kind: &str) -> Stream {
    Stream {
        index,
        codec_type: kind.into(),
        codec_name: if kind == "video" { "hevc" } else { "aac" }.into(),
        width: (kind == "video").then_some(3840),
        height: (kind == "video").then_some(2160),
        pix_fmt: (kind == "video").then(|| "yuv420p10le".into()),
        sample_rate: (kind == "audio").then(|| "48000".into()),
        channels: (kind == "audio").then_some(2),
        channel_layout: (kind == "audio").then(|| "stereo".into()),
        avg_frame_rate: Some(if kind == "video" { "60000/1001" } else { "0/0" }.into()),
        duration: Some("12.345678".into()),
        start_time: Some("0.000000".into()),
        disposition: json!({"default": 1, "attached_pic": 0}),
        tags: json!({"creation_time": "2026-08-26T18:42:26.000000Z", "handler_name": "Sound \"Media\" Handler", "language": "und", "timecode": "18:42:26:00"}),
        side_data_list: if kind == "video" {
            json!([{"side_data_type": "Display Matrix", "rotation": -90, "displaymatrix": "\n00000000:            0       65536           0\n"}])
        } else {
            serde_json::Value::Null
        },
        color_range: (kind == "video").then(|| "tv".into()),
        color_space: (kind == "video").then(|| "bt2020nc".into()),
        color_transfer: (kind == "video").then(|| "arib-std-b67".into()),
        color_primaries: None,
    }
}

fn evidence(n: u8) -> Evidence {
    Evidence {
        sha256: format!("{:064x}", n),
        bytes: 123_456_789,
        checked_at: "2026-08-27T07:00:00.123456789+00:00".into(),
        checks: vec![
            "Source stream SHA-256 and stable identity/size/timestamps".into(),
            "SHA-256 readback through client filesystem".into(),
        ],
    }
}

fn batch() -> Batch {
    let settings = Settings {
        version: 1,
        source: "/run/media/liam/OSMO ACTION".into(),
        archive: Some(Destination {
            path: "/mnt/nas/footage/Originals".into(),
            expected_mount: "cifs|//nas.local/footage|/".into(),
            shared: true,
        }),
        editing: Some(Destination {
            path: "/home/liam/Videos/Editing é".into(),
            expected_mount: "btrfs|/dev/nvme0n1p3|/@home".into(),
            shared: false,
        }),
        high_contrast: false,
        text_scale: 1.25,
        workflow: Workflow::Ingest,
    };
    let video = Candidate {
        relative: "DCIM/DJIA/DJI_20260826184226_0027_D.MP4".into(),
        identity: identity(1),
        probe: Some(Probe {
            streams: vec![stream(0, "video"), stream(1, "audio"), stream(2, "data")],
            format: json!({"filename": "/proc/self/fd/7", "nb_streams": 3, "duration": "12.345678", "size": "123456789", "bit_rate": "80000000", "probe_score": 100, "tags": {"creation_time": "2026-08-26T18:42:26.000000Z", "major_brand": "isom"}}),
        }),
        probe_error: None,
        selected: true,
        editing: true,
        sidecar_for: None,
    };
    let sidecar = Candidate {
        relative: "DCIM/DJIA/DJI_20260826184226_0027_D.LRF".into(),
        identity: identity(2),
        probe: None,
        probe_error: Some("ffprobe failed (exit status: 1). Check media/tool support and retry.\nInvalid data found when processing input\n".into()),
        selected: true,
        editing: false,
        sidecar_for: Some("DCIM/DJIA/DJI_20260826184226_0027_D.MP4".into()),
    };
    let items = vec![
        Item {
            source: video,
            archive_path: "2026/2026-08-26/DJI_20260826184226_0027_D.MP4".into(),
            editing_path: Some("2026/2026-08-26/DJI_20260826184226_0027_D.MP4.mov".into()),
            archive: Stage::Verified,
            editing: Stage::AwaitingArchive,
            archive_evidence: Some(evidence(1)),
            input_evidence: None,
            output_evidence: Some(evidence(2)),
            attempts: vec![Attempt {
                id: "9b2f5d0e-3c1a-4f6b-8e7d-0a1b2c3d4e5f".into(),
                started_at: "2026-08-27T06:59:00.5+00:00".into(),
                archive_partial: Some(PathBuf::from("2026/2026-08-26/.ri-9b2f5d0e-3c1a-4f6b-8e7d-0a1b2c3d4e5f-archive.partial")),
                editing_partial: Some(PathBuf::from("2026/2026-08-26/.ri-9b2f5d0e-3c1a-4f6b-8e7d-0a1b2c3d4e5f-editing.partial")),
                staging_partial: Some(PathBuf::from("2026/2026-08-26/.ri-9b2f5d0e-3c1a-4f6b-8e7d-0a1b2c3d4e5f-source.partial")),
                error: Some("Temporary I/O failure. Waiting briefly before a bounded retry.\nCannot read source. Reconnect it and retry.: Connection reset by peer (os error 104)".into()),
            }],
            error: None,
            notices: vec!["Stream 2 (data/unknown) is omitted from the editing copy; preserved in the original.".into(), "tab\there".into()],
        },
        Item {
            source: sidecar,
            archive_path: "2026/2026-08-26/DJI_20260826184226_0027_D.LRF".into(),
            editing_path: None,
            archive: Stage::Failed,
            editing: Stage::NotRequested,
            archive_evidence: None,
            input_evidence: Some(evidence(3)),
            output_evidence: None,
            attempts: vec![],
            error: Some("Checksum mismatch. Investigate the source and storage before retrying.\nChecksum mismatch.".into()),
            notices: vec![],
        },
    ];
    Batch {
        schema: 1,
        id: "0f8e7d6c-5b4a-4392-8170-6f5e4d3c2b1a".into(),
        created_at: "2026-08-27T06:58:59.987654+00:00".into(),
        settings,
        profile: ingest::media::PROFILE.into(),
        tools: Some("ffmpeg version 7.1.2 Copyright (c) 2000-2025 the FFmpeg developers".into()),
        items,
        skipped: 3,
        status: "Needs attention".into(),
        archive_bytes: 246_913_578,
        editing_bytes: 1_000_000_000_000,
        storage_notes: vec![
            "/mnt/nas/footage/Originals: no-clobber publication checked; directory sync supported"
                .into(),
        ],
    }
}

fn main() {
    let dir = PathBuf::from(std::env::args().nth(1).expect("output folder"));
    fs::create_dir_all(&dir).unwrap();
    let batch = batch();
    // The journal: the header (no items) and each item, as `Jobs` saves them.
    let mut header = batch.clone();
    header.items.clear();
    let mut journal = serde_json::to_string(&header).unwrap();
    journal.push('\n');
    for item in &batch.items {
        journal.push_str(&serde_json::to_string(item).unwrap());
        journal.push('\n');
    }
    fs::write(dir.join("journal.jsonl"), journal).unwrap();
    // A report (`diagnostics::export`).
    fs::write(
        dir.join("report.json"),
        serde_json::to_vec_pretty(&batch).unwrap(),
    )
    .unwrap();
    // Settings: everything set, and the defaults (`Settings::save`'s format).
    fs::write(
        dir.join("settings.toml"),
        toml::to_string_pretty(&batch.settings).unwrap(),
    )
    .unwrap();
    let mut odd = Settings {
        source: "/media/it's \"quoted\" \\ back".into(),
        text_scale: 2.0,
        workflow: Workflow::Convert,
        ..Settings::default()
    };
    odd.archive = None;
    fs::write(
        dir.join("settings-odd.toml"),
        toml::to_string_pretty(&odd).unwrap(),
    )
    .unwrap();
    fs::write(
        dir.join("settings-default.toml"),
        toml::to_string_pretty(&Settings::default()).unwrap(),
    )
    .unwrap();
    // Each of toml_writer's string forms, one per path.
    let quotes = Settings {
        source: "it's \"x\"".into(),
        archive: Some(Destination {
            path: "tab\there \u{7} \"\"\"".into(),
            expected_mount: "line\nbreak 'q'".into(),
            shared: false,
        }),
        editing: Some(Destination {
            path: "say \"hi\"".into(),
            expected_mount: "a\\b ''' \"\"\"".into(),
            shared: true,
        }),
        ..Settings::default()
    };
    fs::write(
        dir.join("settings-quotes.toml"),
        toml::to_string_pretty(&quotes).unwrap(),
    )
    .unwrap();
}
