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
