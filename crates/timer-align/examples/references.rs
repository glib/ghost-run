//! Prints what the aligner places in the synthetic runs of its own tests
//! (a trail filmed twice; a long stop mid-run; somewhere else), for the C++
//! port to match exactly (tests/fixtures/align/expected.txt, decision 0010
//! step 3). Goes with the rest of the Rust code at the switch.
//!
//!   cargo run -q --release -p timer-align --example references > tests/fixtures/align/expected.txt

use timer_align::{Frames, align};

const WORLD_W: usize = 2400;
const WORLD_H: usize = 60;

/// A long strip of smooth random texture: the "trail".
fn world(width: usize, height: usize, seed: u64) -> Vec<f32> {
    let mut state = seed;
    let mut rand = move || {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        (state % 10_000) as f32 / 10_000.0
    };
    let mut out = vec![0.0; width * height];
    for (scale, amp) in [(24usize, 1.0f32), (8, 0.5), (3, 0.25)] {
        let gw = width / scale + 2;
        let gh = height / scale + 2;
        let grid: Vec<f32> = (0..gw * gh).map(|_| rand()).collect();
        for y in 0..height {
            for x in 0..width {
                let (fx, fy) = (x as f32 / scale as f32, y as f32 / scale as f32);
                let (x0, y0) = (fx as usize, fy as usize);
                let (tx, ty) = (fx.fract(), fy.fract());
                let g = |a: usize, b: usize| grid[b * gw + a];
                let top = g(x0, y0) * (1.0 - tx) + g(x0 + 1, y0) * tx;
                let bottom = g(x0, y0 + 1) * (1.0 - tx) + g(x0 + 1, y0 + 1) * tx;
                out[y * width + x] += amp * (top * (1.0 - ty) + bottom * ty);
            }
        }
    }
    out
}

fn film(
    world: &[f32],
    positions: &[f64],
    y: f64,
    (gain, offset, noise): (f32, f32, f32),
    fps: f64,
) -> Frames {
    let (w, h) = (64, 36);
    let mut data = Vec::with_capacity(positions.len() * w * h);
    for (n, &p) in positions.iter().enumerate() {
        for row in 0..h {
            for col in 0..w {
                let (fx, fy) = (p + col as f64, y + row as f64);
                let (x0, y0) = (fx.floor() as usize, fy.floor() as usize);
                let (tx, ty) = (fx.fract() as f32, fy.fract() as f32);
                let g =
                    |a: usize, b: usize| world[b.min(WORLD_H - 1) * WORLD_W + a.min(WORLD_W - 1)];
                let top = g(x0, y0) * (1.0 - tx) + g(x0 + 1, y0) * tx;
                let bottom = g(x0, y0 + 1) * (1.0 - tx) + g(x0 + 1, y0 + 1) * tx;
                let hash = (n * 7919 + row * 131 + col).wrapping_mul(2_654_435_761) % 1000;
                let grain = (hash as f32 / 500.0 - 1.0) * noise;
                let v = (top * (1.0 - ty) + bottom * ty) * 90.0 * gain + offset + grain;
                data.push(v.clamp(0.0, 255.0) as u8);
            }
        }
    }
    Frames {
        width: w,
        height: h,
        fps,
        data,
    }
}

fn ride(
    fps: f64,
    from: f64,
    to: f64,
    wait_before: f64,
    wait_after: f64,
    speed: impl Fn(f64) -> f64,
) -> Vec<f64> {
    let mut out = Vec::new();
    let mut p = from;
    for _ in 0..(wait_before * fps) as usize {
        out.push(p);
    }
    let mut t = 0.0;
    while p < to {
        out.push(p);
        p += speed(t) / fps;
        t += 1.0 / fps;
    }
    for _ in 0..(wait_after * fps) as usize {
        out.push(to);
    }
    out
}

fn crossing(positions: &[f64], x: f64) -> i64 {
    positions.iter().position(|p| *p >= x).unwrap() as i64
}

fn report(case: &str, reference: &Frames, markers: &[(String, i64)], clip: &Frames) {
    let result = align(reference, markers, clip).unwrap();
    println!("{case} cost {:?}", result.match_cost);
    for m in &result.markers {
        println!("{case} {} {} {:?}", m.name, m.frame, m.confidence);
    }
}

fn main() {
    let world_a = world(WORLD_W, WORLD_H, 7);
    let world_b = world(WORLD_W, WORLD_H, 99);

    // Another speed, frame rate and exposure.
    let gates = [
        ("Start", 300.0),
        ("S1", 900.0),
        ("S2", 1400.0),
        ("Finish", 2000.0),
    ];
    let ref_pos = ride(60.0, 100.0, 2200.0, 2.0, 2.0, |t| {
        120.0 + 30.0 * (t * 0.7).sin()
    });
    let reference = film(&world_a, &ref_pos, 12.0, (1.0, 40.0, 4.0), 60.0);
    let markers: Vec<(String, i64)> = gates
        .iter()
        .map(|(n, x)| ((*n).to_owned(), crossing(&ref_pos, *x)))
        .collect();
    let new_pos = ride(30.0, 50.0, 2250.0, 6.0, 4.0, |t| {
        90.0 + 50.0 * (t * 0.45).cos()
    });
    let clip = film(&world_a, &new_pos, 14.0, (0.8, 20.0, 10.0), 30.0);
    report("speed", &reference, &markers, &clip);

    // A long stop mid-run.
    let gates = [
        ("Start", 300.0),
        ("S1", 800.0),
        ("S2", 1500.0),
        ("Finish", 2000.0),
    ];
    let fps = 30.0;
    let ref_pos = ride(fps, 100.0, 2200.0, 2.0, 2.0, |_| 60.0);
    let reference = film(&world_a, &ref_pos, 12.0, (1.0, 40.0, 4.0), fps);
    let markers: Vec<(String, i64)> = gates
        .iter()
        .map(|(n, x)| ((*n).to_owned(), crossing(&ref_pos, *x)))
        .collect();
    let before = ride(fps, 50.0, 1200.0, 6.0, 0.0, |_| 60.0);
    let after = ride(fps, 1200.0, 2250.0, 0.0, 4.0, |_| 60.0);
    let stop = (11.0 * fps) as usize;
    let mut clip = film(&world_a, &before, 14.0, (0.9, 30.0, 6.0), fps);
    let still = film(&world_b, &vec![500.0; stop], 20.0, (1.0, 40.0, 6.0), fps);
    clip.data.extend_from_slice(&still.data);
    let rest = film(&world_a, &after, 14.0, (0.9, 30.0, 6.0), fps);
    clip.data.extend_from_slice(&rest.data);
    report("stop", &reference, &markers, &clip);

    // Somewhere else.
    let ref_pos = ride(30.0, 100.0, 2200.0, 1.0, 1.0, |_| 150.0);
    let reference = film(&world_a, &ref_pos, 12.0, (1.0, 40.0, 4.0), 30.0);
    let markers = vec![
        ("Start".to_owned(), crossing(&ref_pos, 300.0)),
        ("Finish".to_owned(), crossing(&ref_pos, 2000.0)),
    ];
    let other = film(&world_b, &ref_pos, 12.0, (1.0, 40.0, 4.0), 30.0);
    report("elsewhere", &reference, &markers, &other);
}
