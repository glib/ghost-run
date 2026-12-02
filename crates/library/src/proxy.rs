//! Proxies: a ProRes 422 Proxy copy of each clip about 540 lines tall (the
//! previews' size), in a `Proxy` folder beside it (`clips/Proxy/<name>.mov`),
//! where Resolve looks for proxy media. Every frame is a key frame, so the
//! frame viewer can jump anywhere at once, and auto-markers can read it
//! instead of decoding 4K HEVC. Proxies made before decision 0009 are half
//! the clip's size; they still count.
//!
//! Decision 0009: a NAS clip's proxy goes beside where its local copy goes
//! ([`local_path`]), whether or not the copy is here, so a laptop can edit on
//! proxies alone: Resolve names the same paths on every machine. Proxies are
//! also kept on the NAS, in `<footage root>/.ghost-run/proxies/`, named by
//! the original's name and size like previews, so each is made once
//! ([`ensure`]: this machine's, else the NAS's, else made and shared).
//!
//! A proxy must be the clip frame for frame: the same frame count, frame rate
//! and timecode, and the same rotation flag (frames are not turned upright;
//! like the clip, the player does that). [`verify`] checks this, and a proxy
//! that fails is made again.
//!
//! One ffmpeg can't keep a big machine busy (its scaler is the slow step,
//! and a proxy is a light encode), so several clips are made at once:
//! [`plan`] picks how many, and how many threads each gets.

use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use anyhow::{Context, Result, bail, ensure};

use crate::footage::Roots;
use crate::preview::{Got, copy_into_place};
use crate::probe::{self, MediaInfo};
use crate::store::Clip;
use crate::{Cancel, cancelled};

pub const FOLDER: &str = "Proxy";

/// `<clip folder>/Proxy/<clip name without its last extension>.mov`.
pub fn proxy_path(clip: &Path) -> PathBuf {
    let stem = clip
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();
    clip.parent()
        .unwrap_or(Path::new("."))
        .join(FOLDER)
        .join(format!("{stem}.mov"))
}

/// About 540 lines of the stored frame (the previews' size), or the clip's
/// own size if that's smaller; even numbers.
pub fn proxy_size(info: &MediaInfo) -> (u32, u32) {
    crate::preview::preview_size(info)
}

/// The size proxies were before decision 0009: half the clip's.
fn old_size(info: &MediaInfo) -> (u32, u32) {
    (info.width / 4 * 2, info.height / 4 * 2)
}

/// Checks `proxy` is a proxy of the clip described by `clip` (at `clip_path`).
pub fn verify(clip_path: &Path, clip: &MediaInfo, proxy: &Path) -> Result<()> {
    let p = probe::probe(proxy)?;
    ensure!(
        (p.width, p.height) == proxy_size(clip) || (p.width, p.height) == old_size(clip),
        "proxy is {}x{}, expected {}x{}",
        p.width,
        p.height,
        proxy_size(clip).0,
        proxy_size(clip).1
    );
    ensure!(
        (p.fps_num, p.fps_den) == (clip.fps_num, clip.fps_den),
        "proxy runs at {}/{} fps, the clip at {}/{}",
        p.fps_num,
        p.fps_den,
        clip.fps_num,
        clip.fps_den
    );
    ensure!(
        p.timecode == clip.timecode,
        "proxy timecode {:?} doesn't match the clip's {:?}",
        p.timecode,
        clip.timecode
    );
    ensure!(
        p.rotation == clip.rotation,
        "proxy rotation {} doesn't match the clip's {}",
        p.rotation,
        clip.rotation
    );
    let (want, got) = (probe::frames(clip_path, clip)?, probe::frames(proxy, &p)?);
    ensure!(want == got, "proxy has {got} frames, the clip {want}");
    Ok(())
}

/// How many proxies to make at once, and the threads each ffmpeg gets.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Plan {
    pub jobs: usize,
    pub threads: usize,
}

/// Threads one proxy job keeps busy well (decode, scale and ProRes).
const THREADS_PER_JOB: usize = 4;
/// At most this many at once: past it, the disk is the limit.
const MAX_JOBS: usize = 8;
/// Measured for a 4K 10-bit HEVC clip: about 420 MB a job plus 46 MB a
/// decoder thread (602 MB at 4 threads, 1154 MB at 16).
const JOB_MB_4K: u64 = 420;
const THREAD_MB_4K: u64 = 46;

/// The plan for `clips` clips up to `width × height` on this machine.
pub fn plan(width: u32, height: u32, clips: usize) -> Plan {
    let cores = std::thread::available_parallelism().map_or(1, |n| n.get());
    plan_for(width, height, clips, cores, available_memory())
}

/// Spreads `cores` over jobs of about [`THREADS_PER_JOB`] threads, as many
/// as there are clips, within half the `available` memory.
pub fn plan_for(
    width: u32,
    height: u32,
    clips: usize,
    cores: usize,
    available: Option<u64>,
) -> Plan {
    let cores = cores.max(1);
    let area = (f64::from(width) * f64::from(height) / (3840.0 * 2160.0)).max(0.05);
    let mb = |threads: usize| -> u64 {
        ((JOB_MB_4K + THREAD_MB_4K * threads as u64) as f64 * area) as u64 * 1024 * 1024
    };
    let budget = available.map_or(u64::MAX, |a| a / 2);
    let mut jobs = (cores / THREADS_PER_JOB)
        .clamp(1, MAX_JOBS)
        .min(clips.max(1));
    while jobs > 1 && jobs as u64 * mb(cores / jobs) > budget {
        jobs -= 1;
    }
    Plan {
        jobs,
        threads: (cores / jobs).max(1),
    }
}

/// `MemAvailable` from `/proc/meminfo`, in bytes.
fn available_memory() -> Option<u64> {
    let info = std::fs::read_to_string("/proc/meminfo").ok()?;
    let line = info.lines().find(|l| l.starts_with("MemAvailable:"))?;
    let kb: u64 = line.split_whitespace().nth(1)?.parse().ok()?;
    Some(kb * 1024)
}

/// Makes and checks the clip's proxy; `progress` gets 0.0–1.0 as it goes.
/// It's written to a hidden partial file first, so a cancelled or failed
/// encode never leaves a proxy Resolve would pick up.
pub fn make(
    clip_path: &Path,
    clip: &MediaInfo,
    cancel: &Cancel,
    progress: impl FnMut(f64),
) -> Result<PathBuf> {
    make_with(clip_path, clip, 0, cancel, progress)
}

/// [`make`] with `threads` for each of ffmpeg's decoder, scaler and encoder
/// (`0`: ffmpeg's own choice, and a one-thread scaler).
pub fn make_with(
    clip_path: &Path,
    clip: &MediaInfo,
    threads: usize,
    cancel: &Cancel,
    progress: impl FnMut(f64),
) -> Result<PathBuf> {
    make_to(
        clip_path,
        clip,
        &proxy_path(clip_path),
        threads,
        cancel,
        progress,
    )
}

/// [`make_with`], reading `clip_path` and writing the proxy to `out`.
pub fn make_to(
    clip_path: &Path,
    clip: &MediaInfo,
    out: &Path,
    threads: usize,
    cancel: &Cancel,
    mut progress: impl FnMut(f64),
) -> Result<PathBuf> {
    let out = out.to_path_buf();
    let dir = out.parent().expect("proxy path has a folder");
    std::fs::create_dir_all(dir).with_context(|| format!("creating {}", dir.display()))?;
    let partial = dir.join(format!(
        ".{}.partial.mov",
        out.file_stem().unwrap_or_default().to_string_lossy()
    ));
    let total = probe::frames(clip_path, clip).ok().filter(|n| *n > 0);
    let (w, h) = proxy_size(clip);

    let threads_arg = threads.to_string();
    let scale = if threads > 0 {
        format!("scale={w}:{h}:threads={threads}")
    } else {
        format!("scale={w}:{h}")
    };
    let mut cmd = Command::new("ffmpeg");
    cmd.args(["-hide_banner", "-nostdin", "-y", "-loglevel", "error"]);
    if threads > 0 {
        cmd.args(["-threads", &threads_arg]);
    }
    // Keep the frames as stored, with the rotation flag carried over.
    cmd.arg("-noautorotate")
        .arg("-i")
        .arg(clip_path)
        .args(["-map", "0:v:0", "-map", "0:a?"])
        .args(["-vf", &scale]);
    if threads > 0 {
        cmd.args(["-threads", &threads_arg]);
    }
    cmd.args(["-c:v", "prores_aw", "-profile:v", "0", "-vendor", "apl0"])
        .args(["-c:a", "pcm_s16le"])
        // One output frame per input frame, so frame numbers match the clip's.
        .args(["-fps_mode", "passthrough"])
        .args(["-progress", "pipe:1", "-nostats"]);
    if let Some(tc) = &clip.timecode {
        cmd.args(["-timecode", tc]);
    }
    cmd.arg(&partial);
    if let Err(e) = run(cmd, total, cancel, &mut progress) {
        let _ = std::fs::remove_file(&partial);
        return Err(e);
    }
    let fail = |message: String| {
        let _ = std::fs::remove_file(&partial);
        Err(anyhow::anyhow!(message))
    };
    // FFmpeg 7 carries the rotation flag through a re-encode with
    // -noautorotate; FFmpeg 8 drops it. Put it back with a lossless remux.
    if clip.rotation != 0
        && probe::probe(&partial).is_ok_and(|p| p.rotation != clip.rotation)
        && let Err(e) = set_rotation(&partial, clip)
    {
        return fail(format!("could not set the proxy's rotation: {e:#}"));
    }
    if let Err(e) = verify(clip_path, clip, &partial) {
        return fail(format!("the new proxy didn't match the clip: {e:#}"));
    }
    std::fs::rename(&partial, &out).with_context(|| format!("writing {}", out.display()))?;
    progress(1.0);
    Ok(out)
}

/// Where this machine keeps the clip's proxy: for an original on the NAS,
/// beside where its local copy goes (whether or not the copy is here), else
/// beside the clip. `None` for a NAS clip when there's no local folder.
pub fn local_path(roots: &Roots, clip: &Clip) -> Option<PathBuf> {
    if roots.on_nas(&clip.path) {
        roots.local_copy(&clip.path).map(|copy| proxy_path(&copy))
    } else {
        Some(proxy_path(&clip.path))
    }
}

/// Where proxies are kept on the NAS, for every machine.
pub fn shared_dir(roots: &Roots) -> Option<PathBuf> {
    roots
        .nas
        .as_ref()
        .map(|nas| nas.join(".ghost-run").join("proxies"))
}

/// The NAS's proxy of the clip (its original's path and size) in `dir`.
pub fn shared_path(dir: &Path, clip: &Path, size: u64) -> PathBuf {
    dir.join(shared_name(clip, size))
}

/// The file name of the NAS's proxy of the clip: its original's name and
/// size.
pub fn shared_name(clip: &Path, size: u64) -> String {
    let name = clip.file_name().unwrap_or_default().to_string_lossy();
    format!("{name}.{size}.mov")
}

/// The names of the proxies on the NAS ([`shared_name`]), read in one go so
/// a list of clips can show which have one without a look per clip. Empty
/// when the NAS isn't mounted.
pub fn shared_names(roots: &Roots) -> std::collections::HashSet<String> {
    shared_dir(roots)
        .filter(|_| roots.nas_online)
        .and_then(|dir| std::fs::read_dir(dir).ok())
        .into_iter()
        .flatten()
        .filter_map(|e| e.ok())
        .filter(|e| e.file_type().is_ok_and(|t| t.is_file()))
        .filter_map(|e| e.file_name().into_string().ok())
        // Ones still being made or copied are hidden (".<name>.partial…").
        .filter(|name| !name.starts_with('.') && name.ends_with(".mov"))
        .collect()
}

/// The NAS's proxy of a NAS clip, if the NAS is mounted and has one.
pub fn on_nas(roots: &Roots, clip: &Clip) -> Option<PathBuf> {
    shared_dir(roots)
        .filter(|_| roots.nas_online && roots.on_nas(&clip.path))
        .map(|dir| shared_path(&dir, &clip.path, clip.size))
        .filter(|p| p.is_file())
}

/// Whether `proxy` is the size proxies are made now, not an older
/// half-size one (only those go on the NAS: they're what a laptop wants).
fn is_small(clip: &MediaInfo, proxy: &Path) -> bool {
    probe::probe(proxy).is_ok_and(|p| (p.width, p.height) == proxy_size(clip))
}

/// Puts this machine's proxy of a NAS clip on the NAS if it isn't there yet
/// (and is the small size); whether it copied one.
pub fn share(roots: &Roots, clip: &Clip) -> Result<bool> {
    let (Some(dir), Some(local), Some(info)) = (
        shared_dir(roots).filter(|_| roots.nas_online && roots.on_nas(&clip.path)),
        local_path(roots, clip).filter(|p| p.is_file()),
        clip.info.as_ref(),
    ) else {
        return Ok(false);
    };
    let shared = shared_path(&dir, &clip.path, clip.size);
    if shared.is_file() || !is_small(info, &local) {
        return Ok(false);
    }
    std::fs::create_dir_all(&dir).with_context(|| format!("creating {}", dir.display()))?;
    copy_into_place(&local, &shared)?;
    Ok(true)
}

/// The clip's proxy on this machine (at [`local_path`]): the one it has,
/// else a copy of the NAS's, else one made now from the local copy (or the
/// original), which is then put on the NAS for other machines.
pub fn ensure(
    roots: &Roots,
    clip: &Clip,
    threads: usize,
    cancel: &Cancel,
    progress: impl FnMut(f64),
) -> Result<(PathBuf, Got)> {
    let info = clip.info.as_ref().context("the clip couldn't be read")?;
    let local = local_path(roots, clip)
        .context("a NAS clip's proxy goes in the local folder, and none is set")?;
    if local.is_file() {
        return Ok((local, Got::Here));
    }
    if let Some(shared) = on_nas(roots, clip) {
        let dir = local.parent().context("no folder")?;
        std::fs::create_dir_all(dir).with_context(|| format!("creating {}", dir.display()))?;
        copy_into_place(&shared, &local)?;
        return Ok((local, Got::Fetched));
    }
    let source = match roots.local_copy(&clip.path).filter(|c| c.is_file()) {
        Some(copy) => copy,
        None => {
            ensure!(
                !roots.on_nas(&clip.path) || roots.nas_online,
                "the NAS isn't mounted, so {}'s proxy can't be made",
                clip.name()
            );
            clip.path.clone()
        }
    };
    let made = make_to(&source, info, &local, threads, cancel, progress)?;
    // Best effort: a machine that can't write to the share still has its own.
    let _ = share(roots, clip);
    Ok((made, Got::Made))
}

/// Makes the NAS's proxy of a NAS clip straight onto the NAS (from its
/// local copy if it has one, else the original), leaving none on this
/// machine: the background pass on a machine with room to spare, so a
/// laptop finds every clip's proxy there. Returns its path.
pub fn make_shared(
    roots: &Roots,
    clip: &Clip,
    threads: usize,
    cancel: &Cancel,
    progress: impl FnMut(f64),
) -> Result<PathBuf> {
    let info = clip.info.as_ref().context("the clip couldn't be read")?;
    let dir = shared_dir(roots)
        .filter(|_| roots.nas_online && roots.on_nas(&clip.path))
        .context("the NAS isn't mounted")?;
    let out = shared_path(&dir, &clip.path, clip.size);
    if out.is_file() {
        return Ok(out);
    }
    // One here already (the small size) is copied up instead.
    if share(roots, clip)? {
        return Ok(out);
    }
    let source = roots
        .local_copy(&clip.path)
        .filter(|c| c.is_file())
        .unwrap_or_else(|| clip.path.clone());
    make_to(&source, info, &out, threads, cancel, progress)
}

/// Runs an ffmpeg command that writes `-progress pipe:1`, reporting the share
/// of `total` frames done; kills it when `cancel` is set. Errors are
/// "cancelled" or ffmpeg's own message.
pub(crate) fn run(
    mut cmd: Command,
    total: Option<i64>,
    cancel: &Cancel,
    progress: &mut dyn FnMut(f64),
) -> Result<()> {
    // If the app dies mid-encode, ffmpeg goes with it rather than running on.
    // SAFETY: prctl is async-signal-safe and touches no memory of ours.
    unsafe {
        use std::os::unix::process::CommandExt;
        cmd.pre_exec(|| {
            libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL);
            Ok(())
        });
    }
    let mut child = cmd
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .context("could not run ffmpeg (is FFmpeg installed?)")?;
    let mut stderr = child.stderr.take().expect("piped stderr");
    let errors = std::thread::spawn(move || {
        let mut text = String::new();
        let _ = std::io::Read::read_to_string(&mut stderr, &mut text);
        text
    });
    let mut stopped = false;
    for line in BufReader::new(child.stdout.take().expect("piped stdout")).lines() {
        let Ok(line) = line else { break };
        if cancelled(cancel) {
            let _ = child.kill();
            stopped = true;
            break;
        }
        if let (Some(frame), Some(total)) = (line.strip_prefix("frame="), total)
            && let Ok(frame) = frame.trim().parse::<f64>()
        {
            progress((frame / total as f64).min(1.0));
        }
    }
    let status = child.wait()?;
    let errors = errors.join().unwrap_or_default();
    if stopped || cancelled(cancel) {
        bail!("cancelled");
    }
    if !status.success() {
        bail!("ffmpeg failed: {}", errors.trim());
    }
    Ok(())
}

/// Rewrites `partial` with the clip's rotation flag (stream copy, so quick).
pub(crate) fn set_rotation(partial: &Path, clip: &MediaInfo) -> Result<()> {
    let tmp = partial.with_extension("rotating.mov");
    let mut cmd = Command::new("ffmpeg");
    cmd.args(["-hide_banner", "-nostdin", "-y", "-loglevel", "error"])
        // ffprobe's rotation and this option use the same angle convention.
        .args(["-display_rotation", &clip.rotation.to_string()])
        .arg("-i")
        .arg(partial)
        .args(["-map", "0:v", "-map", "0:a?", "-c", "copy"]);
    if let Some(tc) = &clip.timecode {
        cmd.args(["-timecode", tc]);
    }
    let out = cmd.arg(&tmp).output().context("could not run ffmpeg")?;
    if !out.status.success() {
        let _ = std::fs::remove_file(&tmp);
        bail!("{}", String::from_utf8_lossy(&out.stderr).trim());
    }
    std::fs::rename(&tmp, partial)?;
    Ok(())
}

/// Whether `path` is inside a proxy folder or is one of our partial files.
pub fn is_proxy_or_partial(path: &Path) -> bool {
    let name = path.file_name().unwrap_or_default().to_string_lossy();
    name.ends_with(".partial.mov")
        || path
            .parent()
            .and_then(Path::file_name)
            .is_some_and(|d| d == FOLDER)
}

/// Removes a stale partial left by a crash, if there is one.
pub fn clean_partial(clip_path: &Path) {
    let out = proxy_path(clip_path);
    if let Some(dir) = out.parent() {
        let partial = dir.join(format!(
            ".{}.partial.mov",
            out.file_stem().unwrap_or_default().to_string_lossy()
        ));
        let _ = std::fs::remove_file(partial);
    }
}

/// Fails unless ffmpeg has the encoder proxies need.
pub fn check_ffmpeg() -> Result<()> {
    let out = Command::new("ffmpeg")
        .args(["-hide_banner", "-encoders"])
        .output()
        .context("could not run ffmpeg (is FFmpeg installed?)")?;
    if !String::from_utf8_lossy(&out.stdout).contains("prores_aw") {
        bail!("this FFmpeg has no ProRes encoder (prores_aw)");
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lists_the_nas_proxies_by_name() {
        let nas = tempfile::tempdir().unwrap();
        let roots = Roots {
            nas: Some(nas.path().to_path_buf()),
            nas_online: true,
            ..Roots::default()
        };
        // No folder yet: none.
        assert!(shared_names(&roots).is_empty());
        let dir = shared_dir(&roots).unwrap();
        std::fs::create_dir_all(&dir).unwrap();
        let clip = nas.path().join("2026/2026-11-29/cam/DJI_0001.MP4");
        std::fs::write(shared_path(&dir, &clip, 1234), b"").unwrap();
        // One still being made isn't counted.
        std::fs::write(dir.join(".DJI_0002.MP4.99.partial.mov"), b"").unwrap();
        std::fs::write(dir.join(".DJI_0003.MP4.99.mov.partial"), b"").unwrap();
        let names = shared_names(&roots);
        assert_eq!(names.len(), 1);
        assert!(names.contains(&shared_name(&clip, 1234)));
        // Another size is another file.
        assert!(!names.contains(&shared_name(&clip, 99)));
        // Unmounted: none, as nothing there can be used.
        let offline = Roots {
            nas_online: false,
            ..roots
        };
        assert!(shared_names(&offline).is_empty());
    }

    #[test]
    fn plans_jobs_by_cores_clips_and_memory() {
        const GB: u64 = 1 << 30;
        let plan = |cores, clips, gb: Option<u64>| {
            let p = plan_for(3840, 2160, clips, cores, gb.map(|g| g * GB));
            (p.jobs, p.threads)
        };
        // A 4-core box: one job with every core.
        assert_eq!(plan(4, 10, Some(6)), (1, 4));
        // 32 threads, plenty of memory: eight jobs of four.
        assert_eq!(plan(32, 20, Some(32)), (8, 4));
        // Only three clips: three jobs, sharing the cores.
        assert_eq!(plan(32, 3, Some(32)), (3, 10));
        // Little memory: fewer jobs (a 4 GB budget fits six of about 650 MB).
        assert_eq!(plan(32, 20, Some(8)), (6, 5));
        assert_eq!(plan(32, 20, Some(1)), (1, 32));
        // Unknown memory: by cores.
        assert_eq!(plan(16, 20, None), (4, 4));
        // Smaller clips take less memory.
        let hd = plan_for(1920, 1080, 20, 32, Some(8 * GB));
        assert_eq!((hd.jobs, hd.threads), (8, 4));
    }

    #[test]
    fn proxies_go_in_a_proxy_folder_beside_the_clip() {
        assert_eq!(
            proxy_path(Path::new("/v/DJI_0012_D.MP4")),
            PathBuf::from("/v/Proxy/DJI_0012_D.mov")
        );
        // An editing copy keeps the original's name in its own.
        assert_eq!(
            proxy_path(Path::new("/v/DJI_0012_D.MP4.mov")),
            PathBuf::from("/v/Proxy/DJI_0012_D.MP4.mov")
        );
        assert!(is_proxy_or_partial(Path::new("/v/Proxy/x.mov")));
        assert!(is_proxy_or_partial(Path::new("/v/.x.partial.mov")));
        assert!(!is_proxy_or_partial(Path::new("/v/x.mov")));
    }
}
