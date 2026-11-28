//! Small thumbnails of clips for the Import page: one frame a second in (or
//! the first, for a shorter clip), upright, 90 pixels high, as PNG, cached in
//! `$XDG_CACHE_HOME/ghost-run/thumbs` by path, size and modification time so a
//! card put back in doesn't decode its clips again. Filmstrips (#62) are
//! [`STRIP_FRAMES`] frames spread across a clip side by side, cached the same
//! way, for the Library's hover.

use std::hash::{Hash, Hasher};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use anyhow::{Context, Result, bail};

pub const HEIGHT: u32 = 90;

/// `$XDG_CACHE_HOME/ghost-run/thumbs` (default `~/.cache/…`).
pub fn cache_dir() -> PathBuf {
    std::env::var_os("XDG_CACHE_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| Path::new(&h).join(".cache")))
        .unwrap_or_else(|| PathBuf::from("."))
        .join("ghost-run")
        .join("thumbs")
}

/// How many frames a filmstrip has.
pub const STRIP_FRAMES: usize = 8;

/// The cache key for `clip` as it is now: path, size and modification time.
fn key(clip: &Path) -> Result<u64> {
    let meta = std::fs::metadata(clip).with_context(|| format!("reading {}", clip.display()))?;
    let mut hasher = std::collections::hash_map::DefaultHasher::new();
    clip.hash(&mut hasher);
    meta.len().hash(&mut hasher);
    meta.modified().ok().hash(&mut hasher);
    Ok(hasher.finish())
}

/// The clip's thumbnail, made (with ffmpeg) if it isn't cached yet.
pub fn thumbnail(clip: &Path, cache: &Path) -> Result<PathBuf> {
    let key = key(clip)?;
    let out = cache.join(format!("{key:016x}.png"));
    if out.exists() {
        return Ok(out);
    }
    std::fs::create_dir_all(cache)?;
    let tmp = cache.join(format!(".{key:016x}.partial.png"));
    // A second in, else the first frame: -ss past the end gives nothing.
    for seek in ["1", "0"] {
        let status = Command::new("ffmpeg")
            .args(["-nostdin", "-loglevel", "error", "-y", "-ss", seek, "-i"])
            .arg(clip)
            .args([
                "-frames:v",
                "1",
                "-vf",
                &format!("scale=-2:{HEIGHT}"),
                "-f",
                "image2",
                "-c:v",
                "png",
            ])
            .arg(&tmp)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status()
            .context("running ffmpeg")?;
        if status.success() && tmp.metadata().is_ok_and(|m| m.len() > 0) {
            std::fs::rename(&tmp, &out)?;
            return Ok(out);
        }
    }
    let _ = std::fs::remove_file(&tmp);
    bail!("no frame could be read from {}", clip.display())
}

/// The clip's filmstrip: [`STRIP_FRAMES`] frames, [`HEIGHT`] pixels high,
/// from the middle of each equal part of its `seconds` (at most a second
/// before the end), side by side in one
/// PNG. Made (with ffmpeg, one seek per frame, so a long clip isn't decoded
/// whole) if it isn't cached yet.
pub fn filmstrip(clip: &Path, seconds: f64, cache: &Path) -> Result<PathBuf> {
    if !(seconds.is_finite() && seconds > 0.0) {
        bail!("{} has no length to spread frames over", clip.display());
    }
    let key = key(clip)?;
    let out = cache.join(format!("{key:016x}-strip.png"));
    if out.exists() {
        return Ok(out);
    }
    std::fs::create_dir_all(cache)?;
    let tmp = cache.join(format!(".{key:016x}-strip.partial.png"));
    let mut cmd = Command::new("ffmpeg");
    cmd.args(["-nostdin", "-loglevel", "error", "-y"]);
    // Never within a second of the end: a seek past the last frame gives
    // that input nothing, and the strip with it.
    let latest = (seconds - 1.0).max(0.0);
    for i in 0..STRIP_FRAMES {
        let at = (seconds * (i as f64 + 0.5) / STRIP_FRAMES as f64).min(latest);
        cmd.args(["-ss", &format!("{at:.3}"), "-i"]).arg(clip);
    }
    // Each input's first frame, scaled to one height (and square pixels),
    // then side by side.
    let mut graph = String::new();
    for i in 0..STRIP_FRAMES {
        graph.push_str(&format!(
            "[{i}:v:0]trim=end_frame=1,setpts=PTS-STARTPTS,scale=-2:{HEIGHT},setsar=1[f{i}];"
        ));
    }
    for i in 0..STRIP_FRAMES {
        graph.push_str(&format!("[f{i}]"));
    }
    graph.push_str(&format!("hstack=inputs={STRIP_FRAMES}[out]"));
    let status = cmd
        .args(["-filter_complex", &graph, "-map", "[out]"])
        .args(["-frames:v", "1", "-f", "image2", "-c:v", "png"])
        .arg(&tmp)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .status()
        .context("running ffmpeg")?;
    if status.success() && tmp.metadata().is_ok_and(|m| m.len() > 0) {
        std::fs::rename(&tmp, &out)?;
        return Ok(out);
    }
    let _ = std::fs::remove_file(&tmp);
    bail!("no filmstrip could be made from {}", clip.display())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn thumbnails_are_made_once_and_cached() {
        if Command::new("ffmpeg").arg("-version").output().is_err() {
            assert!(
                std::env::var_os("REQUIRE_FFMPEG").is_none(),
                "ffmpeg is required"
            );
            return;
        }
        let d = tempfile::tempdir().unwrap();
        let clip = d.path().join("clip.mp4");
        let ok = Command::new("ffmpeg")
            .args([
                "-loglevel",
                "error",
                "-f",
                "lavfi",
                "-i",
                "testsrc2=size=320x180:rate=10",
                "-t",
                "0.5",
            ])
            .arg(&clip)
            .status()
            .unwrap()
            .success();
        assert!(ok);
        let cache = d.path().join("cache");
        let strip = filmstrip(&clip, 0.5, &cache).unwrap();
        // A longer clip's last frame comes from near its end.
        let long = d.path().join("long.mp4");
        assert!(
            Command::new("ffmpeg")
                .args(["-loglevel", "error", "-f", "lavfi", "-i"])
                .args(["testsrc2=size=320x180:rate=10", "-t", "3"])
                .arg(&long)
                .status()
                .unwrap()
                .success()
        );
        filmstrip(&long, 3.0, &cache).unwrap();
        // Eight 160×90 frames side by side.
        let png = std::fs::read(&strip).unwrap();
        let width = u32::from_be_bytes(png[16..20].try_into().unwrap());
        let height = u32::from_be_bytes(png[20..24].try_into().unwrap());
        assert_eq!((width, height), (160 * STRIP_FRAMES as u32, HEIGHT));
        assert_eq!(filmstrip(&clip, 0.5, &cache).unwrap(), strip);
        assert!(filmstrip(&clip, 0.0, &cache).is_err());
        let first = thumbnail(&clip, &cache).unwrap();
        let bytes = std::fs::read(&first).unwrap();
        assert_eq!(&bytes[1..4], b"PNG");
        // Cached: the same file, not made again.
        let modified = first.metadata().unwrap().modified().unwrap();
        let again = thumbnail(&clip, &cache).unwrap();
        assert_eq!(again, first);
        assert_eq!(again.metadata().unwrap().modified().unwrap(), modified);
    }
}
