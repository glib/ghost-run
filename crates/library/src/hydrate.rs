//! Local copies of NAS clips (decision 0005): **hydrate** pulls an original
//! down as an editing copy (the video stream as it is, the audio as 24-bit
//! PCM, which Resolve on Linux needs, in a MOV) at its fixed local path
//! ([`Roots::local_copy`]); its proxy is then fetched from the NAS or made
//! beside it. [`proxies_here`] brings only the proxies (decision 0009: to
//! edit on a laptop without the originals). **Dehydrate** removes the copy
//! and its proxy again, only while the original is on the NAS, so nothing
//! removed can't be made again. Rendered overlays are kept: they take a while
//! to render and don't depend on the copy.

use std::path::PathBuf;
use std::process::Command;

use anyhow::{Context, Result, bail, ensure};

use crate::footage::Roots;
use crate::store::Clip;
use crate::{Cancel, probe, proxy};

/// Makes `clip`'s local copy (an original on the NAS) if it has none;
/// returns its path. `progress` gets 0.0–1.0.
pub fn hydrate(
    clip: &Clip,
    roots: &Roots,
    cancel: &Cancel,
    mut progress: impl FnMut(f64),
) -> Result<PathBuf> {
    let target = roots
        .local_copy(&clip.path)
        .context("only clips on the NAS have local copies (and the local folder must be set)")?;
    if target.is_file() {
        return Ok(target);
    }
    ensure!(
        roots.nas_online,
        "the NAS isn't mounted, so {} can't be copied from it",
        clip.name()
    );
    let info = clip.info.as_ref().context("the clip couldn't be read")?;
    let dir = target.parent().context("no folder")?;
    std::fs::create_dir_all(dir).with_context(|| format!("creating {}", dir.display()))?;
    let partial = dir.join(format!(
        ".{}.partial.mov",
        target.file_stem().unwrap_or_default().to_string_lossy()
    ));
    let mut cmd = Command::new("ffmpeg");
    cmd.args(["-hide_banner", "-nostdin", "-y", "-loglevel", "error"])
        .arg("-noautorotate")
        .arg("-i")
        .arg(&clip.path)
        .args(["-map", "0:v:0", "-map", "0:a?"])
        .args(["-map_metadata", "0", "-c:v", "copy", "-c:a", "pcm_s24le"])
        .args(["-progress", "pipe:1", "-nostats", "-f", "mov"])
        .arg(&partial);
    let total = probe::frames(&clip.path, info).ok().filter(|n| *n > 0);
    if let Err(e) = proxy::run(cmd, total, cancel, &mut progress) {
        let _ = std::fs::remove_file(&partial);
        return Err(e);
    }
    let checked = probe::probe(&partial).and_then(|copy| {
        let (want, got) = (
            probe::frames(&clip.path, info)?,
            probe::frames(&partial, &copy)?,
        );
        ensure!(
            want == got,
            "the copy has {got} frames, the original {want}"
        );
        ensure!(
            copy.rotation == info.rotation && copy.timecode == info.timecode,
            "the copy's rotation or timecode doesn't match the original's"
        );
        Ok(())
    });
    if let Err(e) = checked {
        let _ = std::fs::remove_file(&partial);
        bail!("the local copy didn't match the original: {e:#}");
    }
    std::fs::rename(&partial, &target).with_context(|| format!("writing {}", target.display()))?;
    progress(1.0);
    Ok(target)
}

/// Removes `clip`'s local copy and its proxy (or the proxy alone), once the
/// original is checked to be on the NAS now (mounted, there, the size
/// catalogued). The proxy is put on the NAS first if it isn't there yet.
/// Returns the bytes freed.
pub fn dehydrate(clip: &Clip, roots: &Roots) -> Result<u64> {
    let Some(local) = roots.local_copy(&clip.path) else {
        return Ok(0);
    };
    let proxy = proxy::proxy_path(&local);
    if !local.is_file() && !proxy.is_file() {
        return Ok(0);
    }
    ensure!(
        roots.nas_online,
        "the NAS isn't mounted: local copies are only removed while the original can be checked"
    );
    let on_nas = std::fs::metadata(&clip.path)
        .with_context(|| format!("the original isn't on the NAS: {}", clip.path.display()))?;
    ensure!(
        on_nas.len() == clip.size,
        "the original on the NAS isn't the size catalogued ({} bytes, not {}): rescan first",
        on_nas.len(),
        clip.size
    );
    // Best effort: one made here is then on the NAS for other machines.
    let _ = proxy::share(roots, clip);
    let mut freed = 0;
    for file in [proxy, local] {
        if let Ok(meta) = std::fs::metadata(&file) {
            std::fs::remove_file(&file).with_context(|| format!("removing {}", file.display()))?;
            freed += meta.len();
        }
    }
    Ok(freed)
}

/// What [`remove_local_copies`] did.
#[derive(Debug, Default)]
pub struct Removed {
    pub removed: usize,
    pub freed: u64,
    /// Each clip not removed, and why.
    pub failed: Vec<String>,
}

impl Removed {
    pub fn text(&self) -> String {
        let mut text = format!(
            "Removed {} local {} ({}).",
            self.removed,
            if self.removed == 1 { "copy" } else { "copies" },
            size_text(self.freed)
        );
        if let Some(first) = self.failed.first() {
            text.push_str(&format!(" {} not removed: {first}", self.failed.len()));
        }
        text
    }
}

/// Bytes as GB with one decimal, or MB under 1 GB.
pub fn size_text(bytes: u64) -> String {
    if bytes >= 1_000_000_000 {
        format!("{:.1} GB", bytes as f64 / 1e9)
    } else {
        format!("{} MB", bytes.div_ceil(1_000_000))
    }
}

/// [`dehydrate`]s each clip, saving where it is now in the catalog.
pub fn remove_local_copies(library: &crate::Library, clips: &[Clip], roots: &Roots) -> Removed {
    let mut out = Removed::default();
    for clip in clips {
        match dehydrate(clip, roots) {
            Ok(bytes) => {
                out.freed += bytes;
                out.removed += 1;
                let mut clip = clip.clone();
                crate::scan::place(&mut clip, roots);
                if let Err(e) = library.upsert(&clip) {
                    out.failed.push(format!("{}: {e:#}", clip.name()));
                }
            }
            Err(e) => out.failed.push(format!("{}: {e:#}", clip.name())),
        }
    }
    out
}

/// What [`copy_here`] did.
#[derive(Debug, Default)]
pub struct Copied {
    pub copied: usize,
    /// Only proxies were brought ([`proxies_here`]).
    pub proxies: bool,
    /// Each clip not copied, and why.
    pub failed: Vec<String>,
    /// Stopped before the end.
    pub stopped: bool,
}

impl Copied {
    pub fn text(&self) -> String {
        let mut text = if self.proxies {
            format!(
                "Brought {} {} here to edit on.",
                self.copied,
                if self.copied == 1 { "proxy" } else { "proxies" }
            )
        } else {
            format!(
                "Copied {} {} here to edit.",
                self.copied,
                if self.copied == 1 { "clip" } else { "clips" }
            )
        };
        if let Some(first) = self.failed.first() {
            text.push_str(&format!(" {} failed: {first}", self.failed.len()));
        }
        if self.stopped {
            text.push_str(" Stopped.");
        }
        text
    }
}

/// [`hydrate`]s each clip and makes its proxy if it has none, saving where
/// it is now in the catalog. `status` gets a line and 0.0–1.0 for them all.
pub fn copy_here(
    library: &crate::Library,
    clips: &[Clip],
    roots: &Roots,
    cancel: &Cancel,
    mut status: impl FnMut(String, f64),
) -> Copied {
    use std::sync::atomic::Ordering;
    let total = clips.len();
    let mut out = Copied::default();
    for (i, clip) in clips.iter().enumerate() {
        if cancel.load(Ordering::Relaxed) {
            out.stopped = true;
            break;
        }
        let name = clip.name();
        let mut step = |stage: &str, f: f64| {
            status(
                format!("{stage} {name} ({} of {total})", i + 1),
                (i as f64 + f) / total as f64,
            )
        };
        let result = hydrate(clip, roots, cancel, |f| {
            step("Copying from the NAS:", f * 0.5)
        })
        .and_then(|_| {
            proxy::ensure(roots, clip, 0, cancel, |f| {
                step("Making the proxy of", 0.5 + f * 0.5)
            })
            .map(|_| ())
        });
        let mut updated = clip.clone();
        crate::scan::place(&mut updated, roots);
        let _ = library.upsert(&updated);
        match result {
            Ok(()) => out.copied += 1,
            Err(_) if cancel.load(Ordering::Relaxed) => {
                out.stopped = true;
                break;
            }
            Err(e) => out.failed.push(format!("{name}: {e:#}")),
        }
    }
    out
}

/// Brings each clip's proxy here without its local copy (decision 0009): the
/// NAS's, else one made now from the original and shared. Each goes where a
/// local copy's proxy goes, so Resolve finds it whichever machine made the
/// project. Saves where each is in the catalog; `status` as [`copy_here`].
pub fn proxies_here(
    library: &crate::Library,
    clips: &[Clip],
    roots: &Roots,
    cancel: &Cancel,
    mut status: impl FnMut(String, f64),
) -> Copied {
    use std::sync::atomic::Ordering;
    let total = clips.len();
    let mut out = Copied {
        proxies: true,
        ..Copied::default()
    };
    for (i, clip) in clips.iter().enumerate() {
        if cancel.load(Ordering::Relaxed) {
            out.stopped = true;
            break;
        }
        let name = clip.name();
        let result = proxy::ensure(roots, clip, 0, cancel, |f| {
            status(
                format!("Bringing the proxy of {name} ({} of {total})", i + 1),
                (i as f64 + f) / total as f64,
            )
        });
        let mut updated = clip.clone();
        crate::scan::place(&mut updated, roots);
        let _ = library.upsert(&updated);
        match result {
            Ok(_) => out.copied += 1,
            Err(_) if cancel.load(Ordering::Relaxed) => {
                out.stopped = true;
                break;
            }
            Err(e) => out.failed.push(format!("{name}: {e:#}")),
        }
    }
    out
}

/// What [`settle`] did with a newly imported clip's local copy.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Settled {
    /// Kept, with its proxy made, to edit now.
    Kept,
    /// Removed, freeing these bytes.
    Removed(u64),
}

/// After an import (decision 0005): makes the catalog's preview and the proxy
/// of a clip just verified on the NAS from its local copy, while that's
/// still here, and puts both on the NAS (decision 0009: so a laptop can edit
/// on the proxy), then either keeps the copy or removes it with its proxy.
/// `progress` gets the step ("preview", "proxy") and 0.0–1.0.
pub fn settle(
    clip: &Clip,
    roots: &Roots,
    keep: bool,
    cancel: &Cancel,
    mut progress: impl FnMut(&str, f64),
) -> Result<Settled> {
    clip.info.as_ref().context("the clip couldn't be read")?;
    clip.local
        .as_deref()
        .context("the clip has no local copy")?;
    crate::preview::ensure(roots, clip, 0, cancel, |f| progress("preview", f))
        .context("making its preview")?;
    proxy::ensure(roots, clip, 0, cancel, |f| progress("proxy", f)).context("making its proxy")?;
    // One made before (by the import, or by Resolve) goes up too.
    let _ = proxy::share(roots, clip);
    if keep {
        return Ok(Settled::Kept);
    }
    Ok(Settled::Removed(dehydrate(clip, roots)?))
}

/// The bytes the local copies of NAS clips take, proxies included (and
/// proxies here without their copies).
pub fn local_bytes<'a>(clips: impl IntoIterator<Item = &'a Clip>, roots: &Roots) -> u64 {
    clips
        .into_iter()
        .filter(|c| roots.on_nas(&c.path))
        .filter_map(|c| roots.local_copy(&c.path))
        .flat_map(|local| {
            let proxy = proxy::proxy_path(&local);
            [local, proxy]
        })
        .filter_map(|f| std::fs::metadata(f).ok())
        .map(|m| m.len())
        .sum()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn copies_down_and_removes_only_while_the_original_is_on_the_nas() {
        let tmp = tempfile::tempdir().unwrap();
        let roots = Roots {
            nas: Some(tmp.path().join("nas")),
            nas_online: true,
            local: Some(tmp.path().join("edit")),
            catalog: tmp.path().join("catalog"),
            other_locals: Vec::new(),
        };
        let original = tmp
            .path()
            .join("nas/2026/2026-11-24/DJI_20261124093012_0001_D.MP4");
        std::fs::create_dir_all(original.parent().unwrap()).unwrap();
        let ok = Command::new("ffmpeg")
            .args(["-loglevel", "error", "-f", "lavfi", "-i"])
            .arg("testsrc2=size=320x180:rate=30:duration=1")
            .args(["-f", "lavfi", "-i", "sine=duration=1"])
            .args(["-c:v", "libx264", "-c:a", "aac", "-shortest"])
            .arg(&original)
            .status()
            .unwrap();
        assert!(ok.success());
        let mut clip = Clip {
            path: original.clone(),
            size: std::fs::metadata(&original).unwrap().len(),
            info: Some(probe::probe(&original).unwrap()),
            ..Clip::default()
        };
        let local = hydrate(&clip, &roots, &Cancel::default(), |_| {}).unwrap();
        assert_eq!(
            local,
            tmp.path()
                .join("edit/2026/2026-11-24/DJI_20261124093012_0001_D.MP4.mov")
        );
        let copy = probe::probe(&local).unwrap();
        assert!(copy.has_audio);
        clip.local = Some(local.clone());
        assert!(local_bytes([&clip], &roots) > 0);

        // Offline, or a changed original: nothing is removed.
        let offline = Roots {
            nas_online: false,
            ..roots.clone()
        };
        assert!(dehydrate(&clip, &offline).is_err());
        let wrong = Clip {
            size: clip.size + 1,
            ..clip.clone()
        };
        assert!(dehydrate(&wrong, &roots).is_err());
        assert!(local.exists());

        let freed = dehydrate(&clip, &roots).unwrap();
        assert!(freed > 0);
        assert!(!local.exists());
        assert!(original.exists());

        // After an import: the preview is made from the copy, then the copy
        // is kept with its proxy, or removed.
        let local = hydrate(&clip, &roots, &Cancel::default(), |_| {}).unwrap();
        let kept = settle(&clip, &roots, true, &Cancel::default(), |_, _| {}).unwrap();
        assert_eq!(kept, Settled::Kept);
        assert!(proxy::proxy_path(&local).is_file());
        let preview = crate::preview::preview_path(&roots.catalog, &clip.path, clip.size);
        assert!(preview.is_file());
        let removed = settle(&clip, &roots, false, &Cancel::default(), |_, _| {}).unwrap();
        assert!(matches!(removed, Settled::Removed(n) if n > 0));
        assert!(!local.exists() && !proxy::proxy_path(&local).exists());
        assert!(preview.is_file() && original.exists());
    }
    #[test]
    fn a_laptop_edits_on_proxies_alone_from_the_nas() {
        let tmp = tempfile::tempdir().unwrap();
        let machine = |local: &str| Roots {
            nas: Some(tmp.path().join("nas")),
            nas_online: true,
            local: Some(tmp.path().join(local)),
            catalog: tmp.path().join(format!("{local}-catalog")),
            other_locals: Vec::new(),
        };
        let (desktop, laptop) = (machine("desktop"), machine("laptop"));
        let original = tmp
            .path()
            .join("nas/2026/2026-11-24/DJI_20261124093012_0001_D.MP4");
        std::fs::create_dir_all(original.parent().unwrap()).unwrap();
        let ok = Command::new("ffmpeg")
            .args(["-loglevel", "error", "-f", "lavfi", "-i"])
            .arg("testsrc2=size=1280x720:rate=30:duration=1")
            .args(["-f", "lavfi", "-i", "sine=duration=1"])
            .args(["-c:v", "libx264", "-c:a", "aac", "-shortest"])
            .arg(&original)
            .status()
            .unwrap();
        assert!(ok.success());
        let mut clip = Clip {
            path: original.clone(),
            size: std::fs::metadata(&original).unwrap().len(),
            info: Some(probe::probe(&original).unwrap()),
            ..Clip::default()
        };
        let shared =
            proxy::shared_path(&proxy::shared_dir(&desktop).unwrap(), &clip.path, clip.size);

        // The desktop imports it: its proxy is made, put on the NAS, and
        // removed here with the copy.
        clip.local = Some(hydrate(&clip, &desktop, &Cancel::default(), |_| {}).unwrap());
        settle(&clip, &desktop, false, &Cancel::default(), |_, _| {}).unwrap();
        assert!(shared.is_file());
        let small = probe::probe(&shared).unwrap();
        assert_eq!((small.width, small.height), (960, 540));
        assert!(small.has_audio);
        assert!(!proxy::local_path(&desktop, &clip).unwrap().exists());
        clip.local = None;

        // The laptop brings only the proxy, where a local copy's goes.
        let library = crate::Library::open(&tmp.path().join("laptop.sqlite3")).unwrap();
        library.upsert(&clip).unwrap();
        let brought = proxies_here(
            &library,
            &[clip.clone()],
            &laptop,
            &Cancel::default(),
            |_, _| {},
        );
        assert_eq!(
            (brought.copied, brought.failed.len()),
            (1, 0),
            "{brought:?}"
        );
        let here = tmp
            .path()
            .join("laptop/2026/2026-11-24/Proxy/DJI_20261124093012_0001_D.MP4.mov");
        assert!(here.is_file());
        assert!(!laptop.local_copy(&clip.path).unwrap().exists());
        let mut seen = clip.clone();
        crate::scan::place(&mut seen, &laptop);
        assert_eq!(seen.proxy, crate::store::ProxyState::Ready(here.clone()));
        assert_eq!(seen.local, None);
        assert!(local_bytes([&seen], &laptop) > 0);

        // Removing it frees the proxy here; the NAS keeps its own.
        assert!(dehydrate(&seen, &laptop).unwrap() > 0);
        assert!(!here.exists() && shared.is_file());

        // A clip with no proxy anywhere gets one made from the original,
        // straight onto the NAS (the background pass).
        std::fs::remove_file(&shared).unwrap();
        let made = proxy::make_shared(&desktop, &clip, 0, &Cancel::default(), |_| {}).unwrap();
        assert_eq!(made, shared);
        assert!(!proxy::local_path(&desktop, &clip).unwrap().exists());
        let (path, got) = proxy::ensure(&laptop, &clip, 0, &Cancel::default(), |_| {}).unwrap();
        assert_eq!((path, got), (here, crate::preview::Got::Fetched));
    }
}
