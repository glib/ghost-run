//! Page keyboard shortcuts: a key that works while its widget is on screen
//! (so F5 rescans the Library on the Library and reloads Tracks on Tracks).

use gtk::prelude::*;

/// `accel` (e.g. "F5", "<Control>f") presses `button` while it's shown.
pub fn press(button: &impl IsA<gtk::Widget>, accel: &str) {
    add(button, accel, gtk::ActivateAction::get().upcast());
}

/// `accel` focuses `widget` while it's shown.
pub fn focus(widget: &impl IsA<gtk::Widget>, accel: &str) {
    add(
        widget,
        accel,
        gtk::CallbackAction::new(|w, _| {
            w.grab_focus();
            gtk::glib::Propagation::Stop
        })
        .upcast(),
    );
}

fn add(widget: &impl IsA<gtk::Widget>, accel: &str, action: gtk::ShortcutAction) {
    let controller = gtk::ShortcutController::new();
    controller.set_scope(gtk::ShortcutScope::Global);
    controller.add_shortcut(gtk::Shortcut::new(
        gtk::ShortcutTrigger::parse_string(accel),
        Some(action),
    ));
    widget.add_controller(controller);
}
