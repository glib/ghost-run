//! Writes the reference panels the C++ renderer is compared with
//! (tests/fixtures/render/, decision 0010 step 2): raw RGBA panels, which
//! scripts/render-references.sh turns into PNGs, and each one's panel bounds.
//! Goes with the rest of the Rust code at the switch.

use std::fmt::Write as _;
use timer_core::overlay::{ComparisonMode, OverlayPayload};
use timer_render::{FrameRenderer, Style};

fn payload() -> OverlayPayload {
    OverlayPayload {
        course_id: "course".into(),
        run_id: None,
        start_frame: 100,
        finish_frame: 400,
        source_fps: 100.0,
        marker_frames: [("Start", 100), ("S1", 200), ("Finish", 400)]
            .into_iter()
            .map(|(n, f)| (n.to_owned(), f))
            .collect(),
        sector_reference_seconds: vec![Some(1.2), Some(1.9)],
        best_lap_seconds: Some(3.1),
        optimal_lap_seconds: Some(3.0),
        comparison_mode: ComparisonMode::BestLap,
    }
}

fn main() {
    let dir = std::env::args().nth(1).expect("output directory");
    let cases: &[(&str, bool, u32, u32, i64)] = &[
        ("plain_1080_150", false, 1920, 1080, 150),
        ("plain_1080_250", false, 1920, 1080, 250),
        ("plain_1080_400", false, 1920, 1080, 400),
        ("ghost_1080_150", true, 1920, 1080, 150),
        ("ghost_1080_350", true, 1920, 1080, 350),
        ("plain_2160_400", false, 3840, 2160, 400),
        ("ghost_2160_250", true, 3840, 2160, 250),
    ];
    let mut manifest = String::new();
    for &(name, ghost, w, h, frame) in cases {
        let mut r = FrameRenderer::styled(payload(), w, h, Style { ghost });
        let mut panel = r.blank_panel();
        r.render_panel(frame, &mut panel);
        let (x, y, pw, ph) = r.layout().panel;
        std::fs::write(format!("{dir}/{name}.rgba"), &panel).expect("write");
        writeln!(manifest, "{name} {ghost} {w} {h} {frame} {x} {y} {pw} {ph}").unwrap();
    }
    std::fs::write(format!("{dir}/panels.txt"), manifest).expect("write");
}
