//! Dark, light or the desktop's choice (Settings → Appearance), the colours
//! that differ between them, and the main window's remembered size.

use adw::prelude::*;
use library::settings::{Appearance, WindowSize};

use crate::shared::Shared;

/// Sets dark, light or the desktop's choice.
pub fn apply(appearance: Appearance) {
    adw::StyleManager::default().set_color_scheme(match appearance {
        Appearance::Dark => adw::ColorScheme::ForceDark,
        Appearance::Light => adw::ColorScheme::ForceLight,
        Appearance::System => adw::ColorScheme::Default,
    });
}

/// Adds the CSS whose colours differ between dark and light, kept in step
/// with the scheme.
pub fn install(display: &gtk::gdk::Display) {
    let provider = gtk::CssProvider::new();
    let manager = adw::StyleManager::default();
    provider.load_from_string(scheme_css(manager.is_dark()));
    let p = provider.clone();
    manager.connect_dark_notify(move |m| p.load_from_string(scheme_css(m.is_dark())));
    gtk::style_context_add_provider_for_display(
        display,
        &provider,
        gtk::STYLE_PROVIDER_PRIORITY_APPLICATION,
    );
}

/// The fastest sector or lap: purple, as in race timing.
fn scheme_css(dark: bool) -> &'static str {
    if dark {
        ".fastest { color: #c3a6ff; font-weight: bold; }"
    } else {
        ".fastest { color: #7339c6; font-weight: bold; }"
    }
}

/// Text size and high contrast: the app's own, else what the Import
/// settings had (where they were set before).
pub fn text(settings: &library::settings::AppSettings) -> (f64, bool) {
    let old = || ingest::settings::Settings::load().unwrap_or_default();
    let scale = settings.text_scale.unwrap_or_else(|| old().text_scale);
    let contrast = settings
        .high_contrast
        .unwrap_or_else(|| old().high_contrast);
    (scale.clamp(1.0, 2.0), contrast)
}

thread_local! {
    static TEXT_SIZE: (gtk::CssProvider, std::cell::Cell<bool>) =
        (gtk::CssProvider::new(), std::cell::Cell::new(false));
}

/// Applies [`text`]: the text size over the desktop's (nothing at 100%, so
/// the desktop decides; one provider, reloaded, so a smaller size undoes a
/// bigger one), and the window's `high-contrast` class.
pub fn apply_text(shared: &Shared) {
    let (scale, contrast) = text(&shared.settings());
    TEXT_SIZE.with(|(provider, added)| {
        provider.load_from_string(&if (scale - 1.0).abs() < 0.01 {
            String::new()
        } else {
            format!("window {{ font-size: {:.0}%; }}", scale * 100.0)
        });
        if !added.replace(true) {
            gtk::style_context_add_provider_for_display(
                &gtk::prelude::WidgetExt::display(&shared.window),
                provider,
                gtk::STYLE_PROVIDER_PRIORITY_APPLICATION + 1,
            );
        }
    });
    if contrast {
        shared.window.add_css_class("high-contrast");
    } else {
        shared.window.remove_css_class("high-contrast");
    }
}

/// Opens the window at its size when last closed, and remembers it on close.
pub fn remember_size(shared: &Shared) {
    let window = shared.window.clone();
    if let Some(size) = shared.settings().window {
        window.set_default_size(size.width.max(640), size.height.max(480));
        if size.maximized {
            window.maximize();
        }
    }
    let shared = shared.clone();
    window.connect_close_request(move |w| {
        let (width, height) = w.default_size();
        let size = WindowSize {
            width,
            height,
            maximized: w.is_maximized(),
        };
        if shared.settings().window != Some(size) {
            shared.remember(|s| s.window = Some(size));
        }
        gtk::glib::Propagation::Proceed
    });
}
