//! The Videos page (decision 0005): the videos in the catalog
//! (`library::videos`), newest first, and the one picked: its title, status
//! (planned, in Resolve, published), YouTube link and date, the Resolve
//! project it was built as, and its clips in order, each with a Timer switch
//! when it's a timed run (its overlay goes over the timed part). Build in
//! Resolve hands it to the jobs drawer (`Shared::build_video`), which renders
//! the timers wanted, copies NAS clips down and makes the project.
//!
//! Clips are added from the Library (Organise → Add to video…), or a
//! timeline made by hand is linked (Link open timeline: the bridge's
//! `read_timeline`, matched with `videos::match_timeline`). Read back records
//! what the final timeline uses; setting a video to Published reads it back
//! if Resolve has it open, then offers to remove the local copies of its
//! clips that no unfinished video needs (`videos::freeable`); Remove local
//! copies… on a video does the same any time.
//!
//! Bring back footage… is for a project made before its footage moved to
//! the NAS: the bridge's `list_media` lists the files the open timeline (or
//! the whole project) uses, `library::relink::plan` finds the ones Resolve
//! can't open in the Library, the NAS ones are copied here
//! (`hydrate::copy_here`), the bridge's `relink` points Resolve at them, and
//! the open timeline is linked as a video, so its clips count as used.
//!
//! The sidebar switches between Videos (the catalog's videos only) and
//! Projects (Resolve's projects, newest first, read from its database by
//! `resolve_projects`): a project with one timeline is one row, one with
//! more opens to its timelines (a timeline that's a video shows the video),
//! and picking a project shows all its timelines, each to open or make a
//! video of. A series is a project with several videos; a project's working
//! timelines are the ones that aren't videos.

use std::cell::RefCell;
use std::collections::{HashMap, HashSet};
use std::rc::Rc;
use std::sync::mpsc;
use std::time::Duration;

use adw::prelude::*;
use anyhow::{Context, Result};
use library::videos::{Item, OnTimeline, Status, Use, Video};
use library::{Clip, Library};

use crate::shared::{Change, Shared};

/// A clip's committed run, as a video item shows it.
#[derive(Debug, Clone, PartialEq)]
pub struct RunLabel {
    pub id: String,
    pub course: String,
}

/// What a bridge thread sends back.
enum Reply {
    /// Text for the footer; then reload.
    Done(String),
    /// A video linked: show it.
    Linked(i64, String),
    Error(String),
    /// After publishing: the video's clips whose local copies can go, and
    /// what the read-back said first.
    Freeable(Vec<Clip>, String),
    /// A step of a longer job; more replies follow.
    Progress(String),
    /// What bringing back a project's footage would do, to confirm.
    Plan(Box<Found>),
    /// Resolve's projects, read from its database (`None`: no shared
    /// catalog to read them from), or why they couldn't be.
    Resolve(Result<Option<crate::resolve_projects::Loaded>, String>),
}

/// The open project's files, matched to the Library.
struct Found {
    project: String,
    timeline: Option<String>,
    whole: bool,
    plan: library::relink::Plan,
    /// Free space where local copies go.
    free: Option<u64>,
    /// Hydrate and open: open the project and timeline in Resolve (starting
    /// it if need be) instead of working on the one open.
    open: bool,
}

#[derive(Default)]
struct State {
    videos: Vec<Video>,
    usage: HashMap<i64, Vec<Use>>,
    /// Videos whose usage was read from their timeline.
    read_back: HashSet<i64>,
    /// A bridge call is running.
    busy: bool,
    /// Kind id → its name.
    kinds: HashMap<String, String>,
    selected: Option<i64>,
    /// Clip key → the clip as catalogued.
    clips: HashMap<String, Clip>,
    /// Lower-case clip name ([`crate::library_page::run_key`]) → its run.
    runs: HashMap<String, RunLabel>,
    /// Resolve's projects, as last read (decision 0008).
    resolve: Option<crate::resolve_projects::Loaded>,
    /// Why Resolve's projects aren't listed, if they aren't.
    resolve_note: String,
    /// Resolve's projects are being read.
    reading: bool,
    /// They changed while being read: read them again after.
    read_again: bool,
    /// The Resolve timeline picked that isn't a video: (project, timeline);
    /// an empty timeline is the whole project.
    picked: Option<(String, String)>,
    /// The sidebar lists Resolve's projects instead of the videos.
    projects_view: bool,
    /// Projects opened to their timelines in the sidebar.
    expanded: HashSet<String>,
    /// What the search box says, in lower case.
    search: String,
}

#[derive(Clone)]
struct Page {
    shared: Shared,
    state: Rc<RefCell<State>>,
    list: gtk::ListBox,
    stack: gtk::Stack,
    detail: gtk::Box,
    /// The detail's buttons, under its scrolled part.
    bar: gtk::Box,
    status: gtk::Label,
    link: gtk::Button,
    bring: gtk::Button,
    note: gtk::Label,
    /// The sidebar's Projects switch.
    show_projects: gtk::ToggleButton,
    show_videos: gtk::ToggleButton,
    replies: mpsc::Sender<Reply>,
    /// Set while the list is refilled, so its selection isn't taken as a click.
    filling: Rc<std::cell::Cell<bool>>,
}

pub fn page(shared: &Shared) -> gtk::Widget {
    let root = gtk::Box::new(gtk::Orientation::Vertical, 0);
    let header = adw::HeaderBar::new();
    header.set_title_widget(Some(&adw::WindowTitle::new("Videos", "")));
    let new = gtk::Button::from_icon_name("list-add-symbolic");
    new.set_tooltip_text(Some(
        "New video: start one, then add its clips from the Library (Organise → Add to video…)",
    ));
    // The two that work on what's open in Resolve, in a menu.
    let link = gtk::Button::with_label("Link open timeline");
    link.set_tooltip_text(Some(
        "Make a video of the timeline open in Resolve, with the clips it uses",
    ));
    let bring = gtk::Button::with_label("Bring back footage…");
    bring.set_tooltip_text(Some(
        "For a project whose files have moved to the NAS: copy the clips it uses here and point Resolve at them",
    ));
    let more = gtk::MenuButton::new();
    more.set_icon_name("view-more-symbolic");
    more.set_tooltip_text(Some("The project open in Resolve"));
    let popover = gtk::Popover::new();
    let items = gtk::Box::new(gtk::Orientation::Vertical, 2);
    for b in [&link, &bring] {
        b.add_css_class("flat");
        b.child()
            .and_downcast::<gtk::Label>()
            .inspect(|l| l.set_xalign(0.0));
        let pop = popover.clone();
        b.connect_clicked(move |_| pop.popdown());
        items.append(b);
    }
    popover.set_child(Some(&items));
    more.set_popover(Some(&popover));
    header.pack_end(&more);
    header.pack_end(&new);
    root.append(&header);

    let body = gtk::Box::new(gtk::Orientation::Horizontal, 18);
    body.add_css_class("content");
    body.set_vexpand(true);
    let side = gtk::Box::new(gtk::Orientation::Vertical, 8);
    side.set_size_request(300, -1);
    let switch = gtk::Box::new(gtk::Orientation::Horizontal, 0);
    switch.add_css_class("linked");
    switch.set_halign(gtk::Align::Center);
    let show_videos = gtk::ToggleButton::with_label("Videos");
    show_videos.set_tooltip_text(Some("Your videos"));
    let show_projects = gtk::ToggleButton::with_label("Projects");
    show_projects.set_tooltip_text(Some(
        "Resolve's projects and their timelines, read from Resolve's database",
    ));
    show_projects.set_group(Some(&show_videos));
    // Resolve's projects first: every timeline is there, videos among them.
    show_projects.set_active(true);
    switch.append(&show_videos);
    switch.append(&show_projects);
    side.append(&switch);
    let search = gtk::SearchEntry::new();
    search.set_placeholder_text(Some("Find a video, project or timeline"));
    crate::keys::focus(&search, "<Control>f");
    side.append(&search);
    let list = gtk::ListBox::new();
    list.add_css_class("navigation-sidebar");
    list.update_property(&[gtk::accessible::Property::Label("Videos")]);
    side.append(
        &gtk::ScrolledWindow::builder()
            .child(&list)
            .hscrollbar_policy(gtk::PolicyType::Never)
            .vexpand(true)
            .build(),
    );
    let note = label("", "dim-label");
    note.add_css_class("caption");
    note.set_wrap(true);
    note.set_visible(false);
    side.append(&note);
    body.append(&side);
    body.append(&gtk::Separator::new(gtk::Orientation::Vertical));

    let stack = gtk::Stack::new();
    stack.set_hexpand(true);
    let empty = adw::StatusPage::new();
    empty.set_icon_name(Some("video-x-generic-symbolic"));
    empty.set_title("No videos yet");
    empty.set_description(Some(
        "Tick clips in the Library and choose Organise → Add to video…, or start one here with New video…. Resolve's projects are under Projects once the shared catalog is connected: pick a timeline and choose Make it a video. For a project whose footage has moved to the NAS, open it in Resolve and press Bring back footage….",
    ));
    stack.add_named(&empty, Some("empty"));
    let detail = gtk::Box::new(gtk::Orientation::Vertical, 18);
    // The picked video's or timeline's buttons, kept in view under its
    // details however far they scroll.
    let bar = gtk::Box::new(gtk::Orientation::Vertical, 0);
    bar.set_margin_top(8);
    let detail_page = gtk::Box::new(gtk::Orientation::Vertical, 0);
    detail_page.append(
        &gtk::ScrolledWindow::builder()
            .child(&detail)
            .hscrollbar_policy(gtk::PolicyType::Never)
            .vexpand(true)
            .build(),
    );
    detail_page.append(&bar);
    stack.add_named(&detail_page, Some("detail"));
    body.append(&stack);
    root.append(&body);

    let footer = gtk::Box::new(gtk::Orientation::Horizontal, 12);
    footer.add_css_class("footer");
    let status = label("", "");
    status.set_wrap(true);
    status.set_hexpand(true);
    footer.append(&status);
    root.append(&footer);

    let (replies, rx) = mpsc::channel();
    let page = Page {
        shared: shared.clone(),
        state: Rc::new(RefCell::new(State {
            projects_view: true,
            ..State::default()
        })),
        list: list.clone(),
        stack,
        detail,
        bar,
        status,
        link: link.clone(),
        bring: bring.clone(),
        note,
        show_projects: show_projects.clone(),
        show_videos: show_videos.clone(),
        replies,
        filling: Rc::default(),
    };
    let p = page.clone();
    gtk::glib::timeout_add_local(Duration::from_millis(150), move || {
        for reply in rx.try_iter() {
            handle(&p, reply);
        }
        gtk::glib::ControlFlow::Continue
    });
    let p = page.clone();
    link.connect_clicked(move |_| link_open_timeline(&p));
    let p = page.clone();
    bring.connect_clicked(move |_| bring_back_dialog(&p));

    let p = page.clone();
    show_projects.connect_toggled(move |b| {
        p.state.borrow_mut().projects_view = b.is_active();
        fill_list(&p);
    });
    let p = page.clone();
    list.connect_row_selected(move |_, row| {
        if p.filling.get() {
            return;
        }
        let Some(name) = row.map(|r| r.widget_name().to_string()) else {
            return;
        };
        if let Some(project) = name.strip_prefix("p\t") {
            p.state.borrow_mut().picked = Some((project.to_owned(), String::new()));
        } else if let Some(rest) = name.strip_prefix("r\t") {
            let (project, timeline) = rest.split_once('\t').unwrap_or((rest, ""));
            p.state.borrow_mut().picked = Some((project.to_owned(), timeline.to_owned()));
        } else if let Ok(id) = name.parse() {
            let mut s = p.state.borrow_mut();
            s.selected = Some(id);
            s.picked = None;
        } else {
            return;
        }
        show(&p);
    });
    let p = page.clone();
    search.connect_search_changed(move |entry| {
        p.state.borrow_mut().search = entry.text().to_lowercase();
        fill_list(&p);
    });
    let p = page.clone();
    new.connect_clicked(move |_| new_video_dialog(&p));
    let p = page.clone();
    shared.subscribe(move |change| match change {
        // After the widget that saved is done (it's rebuilt).
        Change::Videos | Change::Runs | Change::Settings | Change::Catalog => {
            let p = p.clone();
            gtk::glib::idle_add_local_once(move || load(&p));
        }
        Change::ShowVideo => {
            if let Some(id) = p.shared.take_video_to_show() {
                let mut s = p.state.borrow_mut();
                s.selected = Some(id);
                s.picked = None;
                drop(s);
                // A video may have no timeline yet: show it among the videos.
                p.show_videos.set_active(true);
                load(&p);
            }
        }
        _ => {}
    });
    load(&page);
    root.upcast()
}

/// Reads the videos, clips and runs again, and shows them.
fn load(p: &Page) {
    let library = Library::open_default();
    let read = library.and_then(|l| Ok((l.videos()?, l.clips()?, l.usage()?, l.read_back()?)));
    let (videos, clips, usage, read_back) = match read {
        Ok(v) => v,
        Err(e) => {
            p.status
                .set_text(&format!("The catalog couldn't be read: {e:#}"));
            return;
        }
    };
    let mut s = p.state.borrow_mut();
    s.clips = clips
        .into_iter()
        .map(|c| (library::organise::key(&c), c))
        .collect();
    s.runs = runs(&p.shared);
    s.kinds = library::kinds::all(p.shared.settings().kinds_folder.as_deref())
        .0
        .into_iter()
        .map(|k| (k.id, k.name))
        .collect();
    s.usage = usage;
    s.read_back = read_back;
    if !s
        .selected
        .is_some_and(|id| videos.iter().any(|v| v.id == id))
    {
        s.selected = videos.first().map(|v| v.id);
    }
    s.videos = videos;
    drop(s);
    fill_list(p);
    show(p);
    read_resolve(p);
}

/// Reads Resolve's projects from its database on a thread (decision 0008);
/// the reply refills the list.
fn read_resolve(p: &Page) {
    let mut s = p.state.borrow_mut();
    if s.reading {
        s.read_again = true;
        return;
    }
    s.reading = true;
    drop(s);
    let database = p.shared.settings().resolve_database.clone();
    let tx = p.replies.clone();
    std::thread::spawn(move || {
        let roots = crate::library_page::roots();
        let read = crate::resolve_projects::rows(database.as_deref(), &roots)
            .map_err(|e| format!("Resolve's projects couldn't be read: {e:#}"));
        let _ = tx.send(Reply::Resolve(read));
    });
}

/// Whether a list row's text matches the search box.
fn matches(search: &str, texts: &[&str]) -> bool {
    search.is_empty() || texts.iter().any(|t| t.to_lowercase().contains(search))
}

/// The Resolve timeline linked to `video`, if Resolve's projects were read.
fn row_of(s: &State, video: i64) -> Option<&crate::resolve_projects::Row> {
    s.resolve
        .as_ref()?
        .rows
        .iter()
        .find(|r| r.video == Some(video))
}

/// Each committed run by its clip's name ([`crate::library_page::run_key`]).
pub fn runs(shared: &Shared) -> HashMap<String, RunLabel> {
    let Some(db) = shared
        .settings()
        .run_database
        .clone()
        .and_then(|path| timer_core::TimerDatabase::load(path).ok())
    else {
        return HashMap::new();
    };
    let names: HashMap<&str, &str> = db
        .courses
        .iter()
        .map(|c| (c.id.as_str(), c.name.as_str()))
        .collect();
    db.runs
        .iter()
        .filter(|r| r.committed && !r.ignored)
        .map(|r| {
            (
                crate::library_page::run_key(std::path::Path::new(&r.filename)),
                RunLabel {
                    id: r.id.clone(),
                    course: names.get(r.course_id.as_str()).unwrap_or(&"").to_string(),
                },
            )
        })
        .collect()
}

fn fill_list(p: &Page) {
    let s = p.state.borrow();
    p.filling.set(true);
    while let Some(row) = p.list.first_child() {
        p.list.remove(&row);
    }
    if s.projects_view {
        fill_projects(p, &s);
        p.note.set_text(&s.resolve_note);
        p.note.set_visible(!s.resolve_note.is_empty());
    } else {
        fill_videos(p, &s);
        p.note.set_visible(false);
    }
    p.filling.set(false);
}

/// One sidebar row: a title and a dim line under it.
fn list_row(name: &str, title: &str, sub: &str, tooltip: &str) -> (gtk::ListBoxRow, gtk::Box) {
    let line = gtk::Box::new(gtk::Orientation::Vertical, 2);
    let t = label(title, "");
    t.set_ellipsize(gtk::pango::EllipsizeMode::End);
    line.append(&t);
    let s = label(sub, "dim-label");
    s.add_css_class("caption");
    s.set_ellipsize(gtk::pango::EllipsizeMode::End);
    line.append(&s);
    line.set_hexpand(true);
    let outer = gtk::Box::new(gtk::Orientation::Horizontal, 6);
    outer.append(&line);
    let row = gtk::ListBoxRow::new();
    row.set_child(Some(&outer));
    row.set_widget_name(name);
    row.set_tooltip_text(Some(tooltip));
    (row, outer)
}

/// The videos, for the Videos side of the sidebar.
fn fill_videos(p: &Page, s: &State) {
    for v in &s.videos {
        if !matches(
            &s.search,
            &[
                &v.title,
                v.project.as_deref().unwrap_or_default(),
                v.timeline.as_deref().unwrap_or_default(),
            ],
        ) {
            continue;
        }
        let line = gtk::Box::new(gtk::Orientation::Vertical, 2);
        let title = label(&v.title, "");
        title.set_ellipsize(gtk::pango::EllipsizeMode::End);
        line.append(&title);
        let sub = label(
            &{
                let n = v.items.iter().filter(|i| i.card.is_none()).count();
                let mut text = format!(
                    "{} · {n} {}",
                    v.status.label(),
                    if n == 1 { "clip" } else { "clips" }
                );
                if let Some(kind) = s.kinds.get(&v.kind) {
                    text = format!("{kind} · {text}");
                }
                if let Some(row) = row_of(s, v.id).filter(|_| v.status != Status::Published) {
                    text = format!("{text} · {}", row.footage.text());
                }
                text
            },
            "dim-label",
        );
        sub.add_css_class("caption");
        line.append(&sub);
        let row = gtk::ListBoxRow::new();
        row.set_child(Some(&line));
        row.set_widget_name(&v.id.to_string());
        row.set_tooltip_text(Some(&v.title));
        p.list.append(&row);
        if s.selected == Some(v.id) && s.picked.is_none() {
            p.list.select_row(Some(&row));
        }
    }
}

/// A Resolve project's timelines that use footage, newest first.
fn project_rows<'a>(s: &'a State, project: &str) -> Vec<&'a crate::resolve_projects::Row> {
    s.resolve
        .iter()
        .flat_map(|r| &r.rows)
        .filter(|r| r.project == project)
        .collect()
}

/// What a timeline row says: its video's title and status if it's a video,
/// else when it was saved and its footage.
fn timeline_text(s: &State, r: &crate::resolve_projects::Row) -> (String, String) {
    match r.video.and_then(|id| s.videos.iter().find(|v| v.id == id)) {
        Some(v) => (v.title.clone(), format!("Video · {}", v.status.label())),
        None => (
            r.timeline.clone(),
            [crate::resolve_projects::when(r.modified), r.footage.text()]
                .into_iter()
                .filter(|t| !t.is_empty())
                .collect::<Vec<_>>()
                .join(" · "),
        ),
    }
}

/// A timeline's sidebar row name: its video's id, else `r\t<project>\t<timeline>`.
fn timeline_name(r: &crate::resolve_projects::Row) -> String {
    match r.video {
        Some(id) => id.to_string(),
        None => format!("r\t{}\t{}", r.project, r.timeline),
    }
}

/// Whether the sidebar row for `r` is the one shown.
fn is_shown(s: &State, r: &crate::resolve_projects::Row) -> bool {
    match (&s.picked, r.video) {
        (Some((project, timeline)), _) => *project == r.project && *timeline == r.timeline,
        (None, Some(id)) => s.selected == Some(id),
        (None, None) => false,
    }
}

/// A project's open/close button, or (invisible) the room it takes.
fn toggle_space() -> gtk::Button {
    let b = gtk::Button::from_icon_name("pan-end-symbolic");
    b.add_css_class("flat");
    b.set_valign(gtk::Align::Center);
    b.set_opacity(0.0);
    b.set_can_target(false);
    b.set_can_focus(false);
    b
}

/// Resolve's projects, for the Projects side of the sidebar: newest first,
/// a project with one timeline as one row, one with more opening to them.
fn fill_projects(p: &Page, s: &State) {
    let mut order: Vec<&str> = Vec::new();
    for r in s.resolve.iter().flat_map(|r| &r.rows) {
        if !order.contains(&r.project.as_str()) {
            order.push(&r.project);
        }
    }
    for project in order {
        let rows = project_rows(s, project);
        let texts: Vec<(String, String)> = rows.iter().map(|r| timeline_text(s, r)).collect();
        let project_hit = matches(&s.search, &[project]);
        let hits: Vec<usize> = (0..rows.len())
            .filter(|&i| matches(&s.search, &[&rows[i].timeline, &texts[i].0]))
            .collect();
        if !project_hit && hits.is_empty() {
            continue;
        }
        if let [r] = rows.as_slice() {
            let (title, what) = &texts[0];
            let sub = if r.video.is_some() {
                format!("{what}: {title}")
            } else if r.timeline == project {
                what.clone()
            } else {
                format!("{} · {what}", r.timeline)
            };
            let (row, outer) = list_row(
                &timeline_name(r),
                project,
                &sub,
                &format!("{} in {project}", r.timeline),
            );
            // Lined up with the projects that open.
            outer.prepend(&toggle_space());
            p.list.append(&row);
            if is_shown(s, r) {
                p.list.select_row(Some(&row));
            }
            continue;
        }
        let videos = rows.iter().filter(|r| r.video.is_some()).count();
        let modified = rows.iter().filter_map(|r| r.modified).max();
        let mut sub = vec![
            crate::resolve_projects::when(modified),
            format!("{} timelines", rows.len()),
        ];
        match videos {
            0 => {}
            1 => sub.push("1 video".into()),
            n => sub.push(format!("{n} videos")),
        }
        sub.retain(|t| !t.is_empty());
        let (row, outer) = list_row(&format!("p\t{project}"), project, &sub.join(" · "), project);
        let searching = !s.search.is_empty() && !project_hit;
        let open = searching || s.expanded.contains(project);
        let toggle = toggle_space();
        toggle.set_icon_name(if open {
            "pan-down-symbolic"
        } else {
            "pan-end-symbolic"
        });
        toggle.set_opacity(1.0);
        toggle.set_can_target(true);
        toggle.set_can_focus(true);
        toggle.set_tooltip_text(Some(if open {
            "Hide its timelines"
        } else {
            "Show its timelines"
        }));
        outer.prepend(&toggle);
        let (pp, name) = (p.clone(), project.to_owned());
        toggle.connect_clicked(move |_| {
            {
                let mut st = pp.state.borrow_mut();
                if !st.expanded.remove(&name) {
                    st.expanded.insert(name.clone());
                }
            }
            let pp = pp.clone();
            gtk::glib::idle_add_local_once(move || fill_list(&pp));
        });
        p.list.append(&row);
        if s.picked.as_ref() == Some(&(project.to_owned(), String::new())) {
            p.list.select_row(Some(&row));
        }
        if !open {
            continue;
        }
        for (i, r) in rows.iter().enumerate() {
            if searching && !hits.contains(&i) {
                continue;
            }
            let (title, what) = &texts[i];
            let (row, outer) = list_row(
                &timeline_name(r),
                title,
                what,
                &format!("{} in {project}", r.timeline),
            );
            outer.prepend(&toggle_space());
            outer.set_margin_start(24);
            p.list.append(&row);
            if is_shown(s, r) {
                p.list.select_row(Some(&row));
            }
        }
    }
}

/// Saves `edit` applied to the selected video (not its items), then reloads.
fn save(p: &Page, edit: impl FnOnce(&mut Video)) {
    let s = p.state.borrow();
    let Some(mut video) = s.videos.iter().find(|v| Some(v.id) == s.selected).cloned() else {
        return;
    };
    drop(s);
    edit(&mut video);
    match Library::open_default().and_then(|l| l.save_video(&video)) {
        Ok(()) => p.shared.videos_changed(),
        Err(e) => p.status.set_text(&format!("Not saved: {e:#}")),
    }
}

/// Saves the selected video's items as `edit` leaves them, then reloads.
fn save_items(p: &Page, edit: impl FnOnce(&mut Vec<Item>)) {
    let s = p.state.borrow();
    let Some(video) = s.videos.iter().find(|v| Some(v.id) == s.selected).cloned() else {
        return;
    };
    drop(s);
    let mut items = video.items;
    edit(&mut items);
    match Library::open_default().and_then(|l| l.set_items(video.id, &items)) {
        Ok(()) => p.shared.videos_changed(),
        Err(e) => p.status.set_text(&format!("Not saved: {e:#}")),
    }
}

/// The picked video's details.
fn show(p: &Page) {
    while let Some(w) = p.detail.first_child() {
        p.detail.remove(&w);
    }
    while let Some(w) = p.bar.first_child() {
        p.bar.remove(&w);
    }
    let s = p.state.borrow();
    if let Some((project, timeline)) = s.picked.clone() {
        if timeline.is_empty() && !project_rows(&s, &project).is_empty() {
            drop(s);
            p.stack.set_visible_child_name("detail");
            show_project(p, &project);
            return;
        }
        let row = s
            .resolve
            .iter()
            .flat_map(|r| &r.rows)
            .find(|r| r.project == project && r.timeline == timeline)
            .cloned();
        drop(s);
        if let Some(row) = row {
            p.stack.set_visible_child_name("detail");
            show_timeline(p, &row);
            return;
        }
        p.state.borrow_mut().picked = None;
        return show(p);
    }
    let Some(video) = s.videos.iter().find(|v| Some(v.id) == s.selected).cloned() else {
        p.stack.set_visible_child_name("empty");
        return;
    };
    p.stack.set_visible_child_name("detail");

    let about = adw::PreferencesGroup::new();
    about.set_title("Video");
    let title = adw::EntryRow::new();
    title.set_title("Title");
    title.set_text(&video.title);
    title.set_show_apply_button(true);
    let pp = p.clone();
    title.connect_apply(move |row| {
        let text = row.text().to_string();
        save(&pp, |v| v.title = text);
    });
    about.add(&title);
    let status = adw::ComboRow::new();
    status.set_title("Status");
    status.set_model(Some(&gtk::StringList::new(&Status::ALL.map(|s| s.label()))));
    status.set_selected(
        Status::ALL
            .iter()
            .position(|s| *s == video.status)
            .unwrap_or(0) as u32,
    );
    let pp = p.clone();
    let was = video.status;
    status.connect_selected_notify(move |row| {
        let wanted = Status::ALL[row.selected() as usize];
        save(&pp, |v| {
            if wanted == Status::Published && v.published.is_none() {
                v.published = Some(chrono::Local::now().format("%Y-%m-%d").to_string());
            }
            v.status = wanted;
        });
        if wanted == Status::Published && was != Status::Published {
            published(&pp);
        }
    });
    about.add(&status);
    let link = adw::EntryRow::new();
    link.set_title("YouTube link");
    link.set_text(video.link.as_deref().unwrap_or_default());
    link.set_show_apply_button(true);
    let pp = p.clone();
    link.connect_apply(move |row| {
        let text = row.text().trim().to_owned();
        save(&pp, |v| v.link = (!text.is_empty()).then_some(text));
    });
    about.add(&link);
    let date = adw::EntryRow::new();
    date.set_title("Published on (YYYY-MM-DD)");
    date.set_text(video.published.as_deref().unwrap_or_default());
    date.set_show_apply_button(true);
    let pp = p.clone();
    date.connect_apply(move |row| {
        let text = row.text().trim().to_owned();
        if !text.is_empty() && chrono::NaiveDate::parse_from_str(&text, "%Y-%m-%d").is_err() {
            pp.status
                .set_text("Write the date as YYYY-MM-DD, e.g. 2026-11-27.");
            return;
        }
        save(&pp, |v| v.published = (!text.is_empty()).then_some(text));
    });
    about.add(&date);
    let resolve = adw::ActionRow::new();
    resolve.set_title("In Resolve");
    let used = s.usage.get(&video.id).map_or(0, |u| u.len());
    resolve.set_subtitle(&glib_escape(&match (&video.project, &video.timeline) {
        (Some(project), Some(timeline)) => format!(
            "Project {project}, timeline {timeline} · {used} {} {}",
            if used == 1 { "clip" } else { "clips" },
            if s.read_back.contains(&video.id) {
                "on the timeline when last read"
            } else {
                "as built"
            }
        ),
        _ => "Not built yet".to_owned(),
    }));
    if let Some(row) = row_of(&s, video.id) {
        resolve.set_subtitle(&glib_escape(&format!(
            "Project {}, timeline {} · {used} {} on it · {}",
            row.project,
            row.timeline,
            if used == 1 { "clip" } else { "clips" },
            row.footage.text()
        )));
    }
    if video.project.is_some() {
        let read = gtk::Button::with_label("Read back");
        read.set_valign(gtk::Align::Center);
        read.set_sensitive(!s.busy);
        read.set_tooltip_text(Some(
            "Record which clips the timeline uses now (open its project in Resolve first)",
        ));
        let (pp, id) = (p.clone(), video.id);
        read.connect_clicked(move |_| read_back(&pp, id, false));
        resolve.add_suffix(&read);
    }
    about.add(&resolve);
    p.detail.append(&about);

    let group = adw::PreferencesGroup::new();
    group.set_title(if video.items.iter().any(|i| i.card.is_some()) {
        "Clips and cards"
    } else {
        "Clips"
    });
    group.set_description(Some(if video.items.is_empty() {
        "None yet: tick clips in the Library and choose Organise → Add to video…."
    } else {
        "In this order. Timer puts the run's overlay over its timed part. Trim in Resolve."
    }));
    let count = video.items.len();
    for (index, item) in video.items.iter().enumerate() {
        let clip = s.clips.get(&item.clip);
        let row = adw::ActionRow::new();
        if let Some(card) = &item.card {
            row.set_title(card.kind.label());
            let mut parts = vec![card.text.clone()];
            if !card.subtitle.is_empty() {
                parts.push(card.subtitle.clone());
            }
            parts.push(format!("{} s", card.seconds));
            row.set_subtitle(&glib_escape(&parts.join(" · ")));
            let edit = gtk::Button::from_icon_name("document-edit-symbolic");
            edit.add_css_class("flat");
            edit.set_valign(gtk::Align::Center);
            edit.set_tooltip_text(Some("Change its words and length"));
            let (pp, card) = (p.clone(), card.clone());
            edit.connect_clicked(move |_| edit_card(&pp, index, card.clone()));
            row.add_suffix(&edit);
        }
        let name = item
            .path
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned();
        let run = clip.and_then(|c| s.runs.get(&crate::library_page::run_key(&c.path)));
        if item.card.is_none() {
            row.set_title(&glib_escape(&name));
            let mut subtitle = item_text(item, clip, run);
            if let Some(c) = &item.caption {
                subtitle.push_str(&format!(" · “{c}”"));
            }
            row.set_subtitle(&glib_escape(&subtitle));
            let caption = gtk::Button::from_icon_name("insert-text-symbolic");
            caption.add_css_class("flat");
            caption.set_valign(gtk::Align::Center);
            caption.set_tooltip_text(Some(
                "A caption over the start of this clip, like \"Attempt 3 · Landed\"",
            ));
            caption.update_property(&[gtk::accessible::Property::Label(&format!(
                "Caption on {name}"
            ))]);
            let (pp, current) = (p.clone(), item.caption.clone().unwrap_or_default());
            caption.connect_clicked(move |_| edit_caption(&pp, index, &current));
            row.add_suffix(&caption);
        }
        if let Some(run) = run {
            let timer = gtk::Switch::new();
            timer.set_valign(gtk::Align::Center);
            timer.set_active(item.timer.is_some());
            timer.set_tooltip_text(Some("Put this run's timer overlay over it"));
            timer.update_property(&[gtk::accessible::Property::Label(&format!(
                "Timer on {name}"
            ))]);
            let (pp, run_id) = (p.clone(), run.id.clone());
            timer.connect_active_notify(move |t| {
                let on = t.is_active().then(|| run_id.clone());
                save_items(&pp, |items| items[index].timer = on);
            });
            let timer_label = label("Timer", "dim-label");
            row.add_suffix(&timer_label);
            row.add_suffix(&timer);
        }
        for (icon, tip, enabled, delta) in [
            ("go-up-symbolic", "Move up", index > 0, -1isize),
            ("go-down-symbolic", "Move down", index + 1 < count, 1),
        ] {
            let b = gtk::Button::from_icon_name(icon);
            b.add_css_class("flat");
            b.set_valign(gtk::Align::Center);
            b.set_tooltip_text(Some(tip));
            b.set_sensitive(enabled);
            let pp = p.clone();
            b.connect_clicked(move |_| {
                save_items(&pp, |items| {
                    items.swap(index, (index as isize + delta) as usize);
                })
            });
            row.add_suffix(&b);
        }
        let remove = gtk::Button::from_icon_name("list-remove-symbolic");
        remove.add_css_class("flat");
        remove.set_valign(gtk::Align::Center);
        remove.set_tooltip_text(Some(
            "Take it out of the video (the clip stays in the Library)",
        ));
        let pp = p.clone();
        remove.connect_clicked(move |_| {
            save_items(&pp, |items| {
                items.remove(index);
            })
        });
        row.add_suffix(&remove);
        group.add(&row);
    }
    p.detail.append(&group);

    let actions = gtk::Box::new(gtk::Orientation::Horizontal, 8);
    let delete = gtk::Button::with_label("Delete video…");
    delete.add_css_class("destructive-action");
    let spacer = gtk::Box::new(gtk::Orientation::Horizontal, 0);
    spacer.set_hexpand(true);
    let build = gtk::Button::with_label(if video.project.is_some() {
        "Build again in Resolve"
    } else {
        "Build in Resolve"
    });
    build.add_css_class("suggested-action");
    build.set_sensitive(!video.items.is_empty());
    build.set_tooltip_text(Some(
        "Make a Resolve project with these clips back to back (timers rendered, NAS clips copied here first); see Jobs",
    ));
    actions.append(&delete);
    actions.append(&spacer);
    let keys = library::videos::freeable(video.id, &s.videos, &s.usage);
    let local: Vec<Clip> = keys
        .iter()
        .filter_map(|k| s.clips.get(k))
        .filter(|c| c.local.is_some())
        .cloned()
        .collect();
    if !local.is_empty() {
        let free = gtk::Button::with_label("Remove local copies…");
        free.set_sensitive(!s.busy);
        free.set_tooltip_text(Some(
            "Remove the copies of its clips on this machine that no other unfinished video needs (the originals stay on the NAS)",
        ));
        let pp = p.clone();
        free.connect_clicked(move |_| offer_to_free(&pp, local.clone(), String::new()));
        actions.append(&free);
    }
    let open = (video.project.is_some()).then(|| {
        let footage = row_of(&s, video.id).map(|r| r.footage.on_nas + r.footage.elsewhere);
        let open = gtk::Button::with_label(if footage.unwrap_or(0) > 0 {
            "Copy footage and open in Resolve"
        } else {
            "Open in Resolve"
        });
        open.add_css_class("suggested-action");
        open.set_sensitive(!s.busy);
        open.set_tooltip_text(Some(
            "Copy what its timeline uses from the NAS, then open it in Resolve, starting Resolve if need be",
        ));
        open
    });
    actions.append(&build);
    if let Some(open) = &open {
        build.remove_css_class("suggested-action");
        actions.append(open);
    }
    p.bar.append(&actions);
    drop(s);
    if let Some(open) = open {
        let (pp, project, timeline) = (p.clone(), video.project.clone(), video.timeline.clone());
        open.connect_clicked(move |_| {
            hydrate_and_open(&pp, project.clone().unwrap_or_default(), timeline.clone())
        });
    }

    let (pp, id) = (p.clone(), video.id);
    build.connect_clicked(move |_| pp.shared.build_video(id));
    let (pp, title) = (p.clone(), video.title.clone());
    delete.connect_clicked(move |_| {
        let dialog = adw::AlertDialog::new(
            Some("Delete this video?"),
            Some(&format!(
                "{title} leaves the catalog, with what it used. Its clips stay in the Library, and the Resolve project isn't touched."
            )),
        );
        dialog.add_responses(&[("cancel", "Cancel"), ("delete", "Delete")]);
        dialog.set_response_appearance("delete", adw::ResponseAppearance::Destructive);
        dialog.set_close_response("cancel");
        let p2 = pp.clone();
        dialog.connect_response(None, move |_, r| {
            if r == "delete" {
                match Library::open_default().and_then(|l| l.delete_video(id)) {
                    Ok(()) => p2.shared.videos_changed(),
                    Err(e) => p2.status.set_text(&format!("Not deleted: {e:#}")),
                }
            }
        });
        dialog.present(Some(&pp.shared.window));
    });
}

/// The Videos page's key in the jobs drawer's task list.
const TASK: &str = "videos";

/// Runs `job` on a thread with the Resolve bridge; its reply comes back to
/// [`handle`].
fn with_bridge(
    p: &Page,
    doing: &str,
    job: impl FnOnce(&crate::resolve::Bridge, &mpsc::Sender<Reply>) -> Reply + Send + 'static,
) {
    if std::mem::replace(&mut p.state.borrow_mut().busy, true) {
        return;
    }
    p.link.set_sensitive(false);
    p.bring.set_sensitive(false);
    p.status.set_text(doing);
    show(p);
    let container = p.shared.settings().resolve_container.clone();
    let tx = p.replies.clone();
    std::thread::spawn(move || {
        let bridge = crate::resolve::Bridge::new(container.as_deref());
        let reply = job(&bridge, &tx);
        let _ = tx.send(reply);
    });
}

fn handle(p: &Page, reply: Reply) {
    if let Reply::Progress(text) = &reply {
        p.shared.task_progress(TASK, text, None);
        p.status.set_text(text);
        return;
    }
    // Ends the drawer's task, if one is running (bringing footage back).
    match &reply {
        Reply::Done(text) | Reply::Linked(_, text) => p.shared.task_finish(TASK, true, text),
        Reply::Error(text) => p.shared.task_finish(TASK, false, text),
        _ => {}
    }
    if let Reply::Resolve(read) = reply {
        let mut s = p.state.borrow_mut();
        s.reading = false;
        let again = std::mem::take(&mut s.read_again);
        let mut updated = 0;
        let mut projects = false;
        match read {
            Ok(Some(loaded)) => {
                updated = loaded.updated;
                s.resolve_note.clear();
                // On the first read, showing Resolve's projects (the default)
                // or with no videos yet: open the newest project rather than
                // an empty page. Later reads keep what was picked.
                if s.resolve.is_none()
                    && (s.projects_view || s.selected.is_none())
                    && s.picked.is_none()
                {
                    s.picked = loaded
                        .rows
                        .first()
                        .map(|r| (r.project.clone(), String::new()));
                    projects = s.picked.is_some();
                }
                s.resolve = Some(loaded);
            }
            Ok(None) => s.resolve_note = crate::resolve_projects::NOT_SET_UP.into(),
            // Keep what was read last; say why it isn't fresh.
            Err(e) => s.resolve_note = e,
        }
        // Nothing of Resolve's to show (not set up, or never read): the
        // videos instead of an empty list.
        let nothing = s.projects_view && s.resolve.is_none();
        drop(s);
        if projects {
            p.show_projects.set_active(true);
        } else if nothing {
            p.show_videos.set_active(true);
        }
        if updated > 0 {
            // Usage read from the timelines: the Library's views too.
            p.shared.videos_changed();
        } else if again {
            read_resolve(p);
        } else {
            fill_list(p);
            show(p);
        }
        return;
    }
    p.state.borrow_mut().busy = false;
    p.link.set_sensitive(true);
    p.bring.set_sensitive(true);
    match reply {
        Reply::Progress(_) | Reply::Resolve(_) => {}
        Reply::Plan(found) => {
            p.status.set_text("");
            show(p);
            confirm_bring_back(p, *found);
            return;
        }
        Reply::Done(text) => p.status.set_text(&text),
        Reply::Linked(id, text) => {
            p.status.set_text(&text);
            let mut s = p.state.borrow_mut();
            s.selected = Some(id);
            s.picked = None;
        }
        Reply::Error(text) => p.status.set_text(&text),
        Reply::Freeable(clips, note) => {
            p.status.set_text(&note);
            if !clips.is_empty() {
                offer_to_free(p, clips, note);
            }
        }
    }
    p.shared.videos_changed();
}

/// What the bridge reads from a timeline: project, timeline, the clips on it.
fn read_timeline(
    bridge: &crate::resolve::Bridge,
    project: Option<&str>,
    timeline: Option<&str>,
) -> Result<(String, String, Vec<OnTimeline>)> {
    let reply = bridge.request(&serde_json::json!({
        "command": "read_timeline",
        "project": project,
        "timeline": timeline,
    }))?;
    let found = reply["items"]
        .as_array()
        .context("Resolve's reply had no items")?
        .iter()
        .filter_map(|i| {
            Some(OnTimeline {
                path: i["path"].as_str()?.into(),
                first_frame: i["first_frame"].as_i64()?,
                frames: i["frames"].as_i64()?,
            })
        })
        .collect();
    Ok((
        reply["project"].as_str().unwrap_or_default().to_owned(),
        reply["timeline"].as_str().unwrap_or_default().to_owned(),
        found,
    ))
}

/// Reads `video`'s timeline and records what it uses; returns a sentence.
fn record_timeline(bridge: &crate::resolve::Bridge, video: i64) -> Result<String> {
    let library = Library::open_default()?;
    let v = library
        .video(video)?
        .context("that video isn't in the catalog any more")?;
    let (_, _, found) = read_timeline(bridge, v.project.as_deref(), v.timeline.as_deref())?;
    let (items, missing) = library::videos::match_timeline(&library.clips()?, &found);
    let uses: Vec<Use> = items
        .iter()
        .map(|i| Use {
            video,
            clip: i.clip.clone(),
            first_frame: i.first_frame,
            frames: i.frames,
        })
        .collect();
    library.set_usage(video, "timeline", &uses)?;
    Ok(format!(
        "Read {}: {} {} from the Library{}.",
        v.timeline.as_deref().unwrap_or("its timeline"),
        uses.len(),
        if uses.len() == 1 { "clip" } else { "clips" },
        missing_text(&missing)
    ))
}

fn missing_text(missing: &[String]) -> String {
    match missing {
        [] => String::new(),
        [one] => format!(", and {one}, which isn't in it"),
        [first, rest @ ..] => format!(
            ", and {} files that aren't in it ({first}…)",
            rest.len() + 1
        ),
    }
}

/// Read back: what `video`'s timeline uses now. With `then_free`, after it
/// is published: then the local copies it alone needed.
fn read_back(p: &Page, video: i64, then_free: bool) {
    let roots = crate::library_page::roots();
    with_bridge(p, "Reading the timeline in Resolve…", move |bridge, _| {
        let read = record_timeline(bridge, video);
        if !then_free {
            return match read {
                Ok(text) => Reply::Done(text),
                Err(e) => Reply::Error(format!("Not read: {e:#}")),
            };
        }
        let note = match read {
            Ok(text) => text,
            Err(e) => format!("Its timeline wasn't read ({e:#}), so this goes by what was built."),
        };
        match freeable_clips(video, &roots) {
            Ok(clips) => Reply::Freeable(clips, note),
            Err(e) => Reply::Error(format!("{note} {e:#}")),
        }
    });
}

/// Once a video is published: read its timeline back if it has one, then
/// offer to free its clips' local copies.
fn published(p: &Page) {
    let s = p.state.borrow();
    let Some(video) = s.videos.iter().find(|v| Some(v.id) == s.selected).cloned() else {
        return;
    };
    drop(s);
    if video.project.is_some() {
        read_back(p, video.id, true);
        return;
    }
    match freeable_clips(video.id, &crate::library_page::roots()) {
        Ok(clips) if !clips.is_empty() => offer_to_free(p, clips, String::new()),
        Ok(_) => {}
        Err(e) => p.status.set_text(&format!("{e:#}")),
    }
}

/// `video`'s clips that no unfinished video needs and that have a local copy
/// of a NAS original here.
fn freeable_clips(video: i64, roots: &library::footage::Roots) -> Result<Vec<Clip>> {
    let library = Library::open_default()?;
    let keys = library::videos::freeable(video, &library.videos()?, &library.usage()?);
    Ok(library
        .clips()?
        .into_iter()
        .filter(|c| keys.contains(&library::organise::key(c)))
        .filter(|c| roots.on_nas(&c.path) && c.local.as_ref().is_some_and(|l| l.is_file()))
        .collect())
}

/// Asks whether to remove these clips' local copies.
fn offer_to_free(p: &Page, clips: Vec<Clip>, note: String) {
    let roots = crate::library_page::roots();
    let bytes = library::hydrate::local_bytes(&clips, &roots);
    let n = clips.len();
    let dialog = adw::AlertDialog::new(
        Some("Remove the local copies?"),
        Some(&format!(
            "{}{} here ({}) that no other unfinished video needs. The originals stay on the NAS; Copy here in the Library brings them back.",
            if note.is_empty() {
                String::new()
            } else {
                format!("{note}\n\n")
            },
            if n == 1 {
                "One of this video's clips has a local copy".to_owned()
            } else {
                format!("{n} of this video's clips have local copies")
            },
            library::hydrate::size_text(bytes)
        )),
    );
    dialog.add_responses(&[("keep", "Keep them"), ("remove", "Remove")]);
    dialog.set_response_appearance("remove", adw::ResponseAppearance::Destructive);
    dialog.set_close_response("keep");
    let p2 = p.clone();
    dialog.connect_response(None, move |_, r| {
        if r != "remove" {
            return;
        }
        let (clips, roots) = (clips.clone(), roots.clone());
        p2.state.borrow_mut().busy = true;
        p2.status.set_text("Removing local copies…");
        let tx = p2.replies.clone();
        std::thread::spawn(move || {
            let (clips, kept) = crate::resolve_projects::guard(clips, &roots);
            let reply = match Library::open_default() {
                Ok(l) => Reply::Done(
                    library::hydrate::remove_local_copies(&l, &clips, &roots).text() + &kept,
                ),
                Err(e) => Reply::Error(format!("Not removed: {e:#}")),
            };
            let _ = tx.send(reply);
        });
    });
    dialog.present(Some(&p.shared.window));
}

/// Makes a video of the timeline open in Resolve (or brings an existing
/// video of it up to date), with the clips it uses.
fn link_open_timeline(p: &Page) {
    with_bridge(
        p,
        "Reading the open timeline in Resolve…",
        |bridge, _| match link_timeline(bridge) {
            Ok((id, text)) => Reply::Linked(id, text),
            Err(e) => Reply::Error(format!("Not linked: {e:#}")),
        },
    );
}

/// Links the timeline open in Resolve as a video (making one, or bringing
/// the one already linked to it up to date); its id and a sentence.
fn link_timeline(bridge: &crate::resolve::Bridge) -> Result<(i64, String)> {
    let (project, timeline, found) = read_timeline(bridge, None, None)?;
    link_found(&project, &timeline, &found)
}

/// Links `timeline` in `project`, which uses `found`, as a video.
fn link_found(project: &str, timeline: &str, found: &[OnTimeline]) -> Result<(i64, String)> {
    let (project, timeline) = (project.to_owned(), timeline.to_owned());
    let library = Library::open_default()?;
    let (items, missing) = library::videos::match_timeline(&library.clips()?, found);
    let existing = library.videos()?.into_iter().find(|v| {
        v.project.as_deref() == Some(project.as_str())
            && v.timeline.as_deref() == Some(timeline.as_str())
    });
    let mut video = match existing {
        Some(v) => v,
        None => {
            let id = library.new_video(&timeline, "clips")?;
            library.video(id)?.context("the new video went missing")?
        }
    };
    video.project = Some(project.clone());
    video.timeline = Some(timeline.clone());
    if video.status == Status::Planned {
        video.status = Status::InResolve;
    }
    library.save_video(&video)?;
    if video.items.is_empty() {
        // Each clip once, in the order first used.
        let mut seen = HashSet::new();
        let firsts: Vec<Item> = items
            .iter()
            .filter(|i| seen.insert(i.clip.clone()))
            .cloned()
            .collect();
        library.set_items(video.id, &firsts)?;
    }
    let uses: Vec<Use> = items
        .iter()
        .map(|i| Use {
            video: video.id,
            clip: i.clip.clone(),
            first_frame: i.first_frame,
            frames: i.frames,
        })
        .collect();
    library.set_usage(video.id, "timeline", &uses)?;
    Ok((
        video.id,
        format!(
            "Linked {timeline} in {project}: {} {} from the Library{}.",
            uses.len(),
            if uses.len() == 1 { "clip" } else { "clips" },
            missing_text(&missing)
        ),
    ))
}

/// Opens `project` at `timeline` in Resolve, starting Resolve if it isn't
/// running (the project open there is saved first).
fn open_in_resolve(
    bridge: &crate::resolve::Bridge,
    project: &str,
    timeline: Option<&str>,
    tx: &mpsc::Sender<Reply>,
) -> Result<()> {
    let _ = tx.send(Reply::Progress(format!("Opening {project} in Resolve…")));
    let reply = bridge.request_starting(
        &serde_json::json!({"command": "open", "project": project, "timeline": timeline}),
        |line| {
            let _ = tx.send(Reply::Progress(line.to_owned()));
        },
    )?;
    if let Some(note) = reply["notes"].as_array().and_then(|n| n.first()) {
        let _ = tx.send(Reply::Progress(
            note.as_str().unwrap_or_default().to_owned(),
        ));
    }
    Ok(())
}

/// Hydrate and open (decision 0008): copies the footage `timeline` in
/// `project` uses here from the NAS (asking first, with the size), opens it
/// in Resolve, and points Resolve at copies whose paths it doesn't know.
/// Without Resolve's database it just opens it.
fn hydrate_and_open(p: &Page, project: String, timeline: Option<String>) {
    let files: Option<Vec<library::relink::PoolFile>> = {
        let s = p.state.borrow();
        s.resolve
            .iter()
            .flat_map(|r| &r.projects)
            .filter(|pr| pr.name == project)
            .flat_map(|pr| &pr.timelines)
            .find(|t| Some(&t.name) == timeline.as_ref())
            .map(|t| {
                t.files()
                    .into_iter()
                    .map(|path| library::relink::PoolFile {
                        path: path.to_owned(),
                        online: path.is_file(),
                        ..Default::default()
                    })
                    .collect()
            })
    };
    let roots = crate::library_page::roots();
    with_bridge(p, "Looking for its footage…", move |bridge, tx| {
        let plan = match files {
            Some(files) => match Library::open_default().and_then(|l| Ok((l.clips()?, l))) {
                Ok((clips, lib)) => {
                    library::relink::plan(&clips, &roots.clone().with_others(&lib), &files)
                }
                Err(e) => return Reply::Error(format!("Not opened: {e:#}")),
            },
            None => library::relink::Plan::default(),
        };
        let found = Found {
            project,
            timeline,
            whole: false,
            plan,
            free: roots.local.as_deref().and_then(library::relink::free_bytes),
            open: true,
        };
        if found.plan.proxies_ready(&roots) && found.plan.missing.is_empty() {
            // Edited here on proxies (decision 0009): open it, their links checked.
            let cancel = library::Cancel::default();
            return match bring_back(bridge, &roots, &found, true, &cancel, tx) {
                Ok((_, text)) => Reply::Done(text),
                Err(e) => Reply::Error(format!("Not opened: {e:#}")),
            };
        }
        if found.plan.steps.is_empty() {
            // Nothing to copy or relink: open it now.
            return match open_in_resolve(bridge, &found.project, found.timeline.as_deref(), tx) {
                Ok(()) => Reply::Done(match found.plan.missing.len() {
                    0 => format!("Opened {} in Resolve.", found.project),
                    n => format!(
                        "Opened {} in Resolve. {n} of its files aren't in the Library or here ({}).",
                        found.project, found.plan.missing[0].0
                    ),
                }),
                Err(e) => Reply::Error(format!("Not opened: {e:#}")),
            };
        }
        Reply::Plan(Box::new(found))
    });
}

/// Asks whether to bring back the open timeline's footage or the whole
/// project's, then reads what it uses.
fn bring_back_dialog(p: &Page) {
    let dialog = adw::AlertDialog::new(
        Some("Bring back footage?"),
        Some(
            "Ghost Run reads the project open in Resolve and finds the files it can't open in the Library. It copies the ones on the NAS here, with proxies, and points Resolve at them. You'll see what it found before anything is copied or changed. Files Resolve can open are left alone.",
        ),
    );
    dialog.add_responses(&[
        ("cancel", "Cancel"),
        ("project", "Whole project"),
        ("timeline", "Open timeline"),
    ]);
    dialog.set_response_appearance("timeline", adw::ResponseAppearance::Suggested);
    dialog.set_default_response(Some("timeline"));
    dialog.set_close_response("cancel");
    let p2 = p.clone();
    dialog.connect_response(None, move |_, r| {
        if r == "cancel" {
            return;
        }
        let whole = r == "project";
        let roots = crate::library_page::roots();
        with_bridge(
            &p2,
            "Reading the project in Resolve…",
            move |bridge, _| match find_footage(bridge, &roots, whole) {
                Ok(found) => Reply::Plan(Box::new(found)),
                Err(e) => Reply::Error(format!("Not read: {e:#}")),
            },
        );
    });
    dialog.present(Some(&p.shared.window));
}

/// The files the open project uses, matched to the Library.
fn find_footage(
    bridge: &crate::resolve::Bridge,
    roots: &library::footage::Roots,
    whole: bool,
) -> Result<Found> {
    let reply = bridge.request(&serde_json::json!({
        "command": "list_media",
        "whole_project": whole,
    }))?;
    let files: Vec<library::relink::PoolFile> = reply["files"]
        .as_array()
        .context("Resolve's reply had no files")?
        .iter()
        .filter_map(|f| {
            Some(library::relink::PoolFile {
                path: f["path"].as_str()?.into(),
                frames: f["frames"].as_i64(),
                timecode: f["timecode"].as_str().map(str::to_owned),
                online: f["online"].as_bool().unwrap_or(false),
            })
        })
        .collect();
    let lib = Library::open_default()?;
    let clips = lib.clips()?;
    Ok(Found {
        project: reply["project"].as_str().unwrap_or_default().to_owned(),
        timeline: reply["timeline"].as_str().map(str::to_owned),
        whole,
        plan: library::relink::plan(&clips, &roots.clone().with_others(&lib), &files),
        free: roots.local.as_deref().and_then(library::relink::free_bytes),
        open: false,
    })
}

/// What bringing the footage back will do, in a few sentences.
fn plan_text(found: &Found) -> String {
    use library::hydrate::size_text;
    let plan = &found.plan;
    let of = match (&found.timeline, found.whole) {
        (Some(t), false) => format!("Timeline {t} in {}", found.project),
        _ => format!("Project {}", found.project),
    };
    let copies = plan.to_copy().count();
    let here = plan.steps.len() - copies;
    let mut lines = vec![format!(
        "{of} uses {} {} Resolve can't open now.",
        plan.steps.len() + plan.missing.len(),
        if plan.steps.len() + plan.missing.len() == 1 {
            "file"
        } else {
            "files"
        }
    )];
    if copies > 0 {
        lines.push(format!(
            "{copies} {} on the NAS: copied here with proxies, about {}{}.",
            if copies == 1 { "is" } else { "are" },
            size_text(plan.bytes()),
            found
                .free
                .map(|f| format!(" ({} free)", size_text(f)))
                .unwrap_or_default()
        ));
    }
    if here > 0 {
        lines.push(format!(
            "{here} {} on this machine already.",
            if here == 1 { "is" } else { "are" }
        ));
    }
    if !plan.steps.is_empty() {
        lines.push("Resolve is then pointed at them and the project saved.".into());
    }
    if !plan.missing.is_empty() {
        let mut shown: Vec<String> = plan
            .missing
            .iter()
            .take(6)
            .map(|(name, why)| format!("{name}: {why}"))
            .collect();
        if plan.missing.len() > 6 {
            shown.push(format!("and {} more", plan.missing.len() - 6));
        }
        lines.push(format!(
            "Not found ({}), so left as they are:\n{}",
            plan.missing.len(),
            shown.join("\n")
        ));
    }
    lines.join("\n\n")
}

/// Shows what was found and, if there's room, copies and relinks.
fn confirm_bring_back(p: &Page, found: Found) {
    let plan = &found.plan;
    if plan.steps.is_empty() && plan.missing.is_empty() {
        p.status.set_text(&format!(
            "Resolve can open all {} files in {} already.",
            plan.online, found.project
        ));
        return;
    }
    let roots = crate::library_page::roots();
    let room = found.free.is_none_or(|f| f >= plan.bytes());
    // Decision 0009: files the project names at their fixed local paths can
    // be edited on their proxies alone.
    let proxy_steps = plan.proxy_steps(&roots).count();
    let proxy_bytes = plan.proxy_bytes(&roots);
    let proxy_room = found.free.is_none_or(|f| f >= proxy_bytes);
    let mut body = plan_text(&found);
    if proxy_steps > 0 {
        body.push_str(&format!(
            "\n\nOr bring only their proxies, about {}, to edit on here: Resolve plays the proxies, and the originals are needed only to render (on a machine that has them).",
            library::hydrate::size_text(proxy_bytes)
        ));
        if proxy_steps < plan.to_copy().count() {
            body.push_str(&format!(
                " {} of the files have moved since the project used them, so they're left out of that.",
                plan.to_copy().count() - proxy_steps
            ));
        }
    }
    if !room {
        body.push_str("\n\nThere isn't room for the copies here: remove some local copies first (Library → Local copies).");
    }
    let n = plan.steps.len();
    let dialog = adw::AlertDialog::new(
        Some(&match (n, found.open) {
            (0, _) => "Nothing to bring back".to_owned(),
            (_, true) => format!(
                "Copy {n} {} here and open {}?",
                if n == 1 { "clip" } else { "clips" },
                found.timeline.as_deref().unwrap_or(&found.project)
            ),
            (_, false) => format!("Bring back {n} {}?", if n == 1 { "clip" } else { "clips" }),
        }),
        Some(&body),
    );
    if n == 0 {
        dialog.add_responses(&[("cancel", "Close")]);
    } else {
        dialog.add_responses(&[
            ("cancel", "Cancel"),
            (
                "go",
                if found.open {
                    "Copy and open"
                } else {
                    "Copy and relink"
                },
            ),
        ]);
        dialog.set_response_enabled("go", room);
        if proxy_steps > 0 {
            dialog.add_response("proxies", "Proxies only");
            dialog.set_response_enabled("proxies", proxy_room);
        }
        // A laptop edits on proxies; a machine without a battery copies.
        let suggested = if proxy_steps > 0 && library::power::has_battery() {
            "proxies"
        } else {
            "go"
        };
        dialog.set_response_appearance(suggested, adw::ResponseAppearance::Suggested);
        dialog.set_default_response(Some(suggested));
    }
    dialog.set_close_response("cancel");
    let p2 = p.clone();
    let found = Rc::new(found);
    dialog.connect_response(None, move |_, r| {
        if r != "go" && r != "proxies" {
            return;
        }
        let proxies = r == "proxies";
        let found = Found {
            project: found.project.clone(),
            timeline: found.timeline.clone(),
            whole: found.whole,
            plan: found.plan.clone(),
            free: found.free,
            open: found.open,
        };
        let roots = crate::library_page::roots();
        let copying = if proxies {
            found.plan.proxy_steps(&roots).count()
        } else {
            found.plan.to_copy().count()
        };
        let doing = match (copying > 0, proxies) {
            (true, true) => "Bringing proxies from the NAS…",
            (true, false) => "Copying from the NAS…",
            _ => "Opening it in Resolve…",
        };
        if p2.state.borrow().busy {
            return;
        }
        // In the jobs drawer too (#52), where Stop stops the copying.
        let cancel = library::Cancel::default();
        let stop = cancel.clone();
        p2.shared.task_start(
            TASK,
            &if copying > 0 && proxies {
                format!(
                    "Bringing {copying} {} of {} here",
                    if copying == 1 { "proxy" } else { "proxies" },
                    found.project
                )
            } else if copying > 0 {
                format!(
                    "Copying {copying} {} of {} here",
                    if copying == 1 { "clip" } else { "clips" },
                    found.project
                )
            } else {
                format!("Pointing {} at its footage", found.project)
            },
            Some(Rc::new(move || {
                stop.store(true, std::sync::atomic::Ordering::Relaxed)
            })),
        );
        with_bridge(&p2, doing, move |bridge, tx| {
            let brought = bring_back(bridge, &roots, &found, proxies, &cancel, tx);
            match brought {
                Ok((Some(id), text)) => Reply::Linked(id, text),
                Ok((None, text)) => Reply::Done(text),
                Err(e) => Reply::Error(format!("Not brought back: {e:#}")),
            }
        });
    });
    dialog.present(Some(&p.shared.window));
}

/// Copies the plan's NAS clips here (or, with `proxies`, only the proxies of
/// those the project names at their fixed local paths: decision 0009),
/// points Resolve at each clip's file (or links its proxy) and links the
/// open timeline as a video; the video and a sentence.
fn bring_back(
    bridge: &crate::resolve::Bridge,
    roots: &library::footage::Roots,
    found: &Found,
    proxies: bool,
    cancel: &library::Cancel,
    tx: &mpsc::Sender<Reply>,
) -> Result<(Option<i64>, String)> {
    let library = Library::open_default()?;
    let to_copy: Vec<Clip> = if proxies {
        found
            .plan
            .proxy_steps(roots)
            .filter(|s| !s.proxy(roots).is_some_and(|p| p.is_file()))
            .map(|s| s.clip.clone())
            .collect()
    } else {
        found.plan.to_copy().cloned().collect()
    };
    let mut text = Vec::new();
    if !to_copy.is_empty() {
        let progress = |line: String, f: f64| {
            let _ = tx.send(Reply::Progress(format!("{line} · {:.0}%", f * 100.0)));
        };
        let copied = if proxies {
            library::hydrate::proxies_here(&library, &to_copy, roots, cancel, progress)
        } else {
            library::hydrate::copy_here(&library, &to_copy, roots, cancel, progress)
        };
        text.push(copied.text());
        if cancel.load(std::sync::atomic::Ordering::Relaxed) {
            text.push("Stopped: Resolve wasn't changed.".into());
            return Ok((None, text.join(" ")));
        }
    }
    let files: Vec<serde_json::Value> = found
        .plan
        .steps
        .iter()
        .filter_map(|step| {
            let target = step.target(roots);
            let proxy = step.proxy(roots).filter(|p| p.is_file());
            if target.is_file() {
                Some(serde_json::json!({"path": step.old, "new": target, "proxy": proxy}))
            } else if proxies && step.at_fixed_path(roots) {
                // The original stays offline here: only its proxy is linked.
                proxy.map(|p| serde_json::json!({"path": step.old, "new": null, "proxy": p}))
            } else {
                None
            }
        })
        .collect();
    if found.open {
        open_in_resolve(bridge, &found.project, found.timeline.as_deref(), tx)?;
        if files.is_empty() {
            text.push(format!("Opened in Resolve: {}.", found.project));
            return Ok((None, text.join(" ")));
        }
    }
    let _ = tx.send(Reply::Progress("Pointing Resolve at the files…".into()));
    let reply = bridge.request(&serde_json::json!({
        "command": "relink",
        "project": found.project,
        "files": files,
    }))?;
    let relinked = reply["relinked"].as_u64().unwrap_or(0);
    let linked = reply["proxies"].as_u64().unwrap_or(0);
    let mut line = match (relinked, linked) {
        (0, n) if n > 0 => format!(
            "Resolve plays the proxies of {n} of them in {}: render where the originals are.",
            found.project
        ),
        (r, 0) => format!("Resolve now uses {r} of them in {}.", found.project),
        (r, n) => format!(
            "Resolve now uses {r} of them in {}, and plays the proxies of {n} more.",
            found.project
        ),
    };
    let notes: Vec<&str> = reply["notes"]
        .as_array()
        .map(|n| n.iter().filter_map(|v| v.as_str()).collect())
        .unwrap_or_default();
    if let Some(first) = notes.first() {
        line.push_str(&format!(" {} not: {first}.", notes.len()));
    }
    text.push(line);
    if !found.plan.missing.is_empty() {
        text.push(format!(
            "{} not found in the Library.",
            found.plan.missing.len()
        ));
    }
    if found.timeline.is_none() || found.open {
        return Ok((None, text.join(" ")));
    }
    match link_timeline(bridge) {
        Ok((id, linked)) => {
            text.push(linked);
            Ok((Some(id), text.join(" ")))
        }
        Err(e) => {
            text.push(format!("The timeline wasn't linked as a video: {e:#}"));
            Ok((None, text.join(" ")))
        }
    }
}

/// Asks for a card's words and length, and saves them.
fn edit_card(p: &Page, index: usize, card: library::videos::Card) {
    let form = gtk::Box::new(gtk::Orientation::Vertical, 8);
    let text = gtk::Entry::builder()
        .text(&card.text)
        .activates_default(true)
        .build();
    text.update_property(&[gtk::accessible::Property::Label("Text")]);
    form.append(&text);
    let subtitle = gtk::Entry::builder()
        .text(&card.subtitle)
        .placeholder_text("Smaller line under it (optional)")
        .activates_default(true)
        .build();
    subtitle.update_property(&[gtk::accessible::Property::Label("Smaller line")]);
    if card.kind != library::videos::CardKind::Chart {
        form.append(&subtitle);
    }
    let seconds = gtk::SpinButton::with_range(1.0, 30.0, 0.5);
    seconds.set_value(card.seconds);
    seconds.update_property(&[gtk::accessible::Property::Label("Seconds")]);
    let line = gtk::Box::new(gtk::Orientation::Horizontal, 8);
    line.append(&label("Seconds on screen", ""));
    line.append(&seconds);
    form.append(&line);
    let pp = p.clone();
    let focus = text.clone();
    crate::courses::ask(
        &p.shared,
        card.kind.label(),
        "What it says, and for how long.",
        "Save",
        Some(form.upcast_ref()),
        Some(focus.upcast_ref()),
        move || {
            let mut changed = card.clone();
            changed.text = text.text().trim().to_owned();
            changed.subtitle = subtitle.text().trim().to_owned();
            changed.seconds = seconds.value();
            save_items(&pp, |items| {
                if let Some(item) = items.get_mut(index) {
                    item.card = Some(changed);
                }
            });
        },
    );
}

/// Ids and what the new-video dialog calls them.
type Choices = Vec<(String, String)>;

/// Asks for a clip's caption (empty for none), and saves it.
fn edit_caption(p: &Page, index: usize, current: &str) {
    let entry = gtk::Entry::builder()
        .text(current)
        .placeholder_text("e.g. Attempt 3 · Landed (empty for none)")
        .activates_default(true)
        .build();
    entry.update_property(&[gtk::accessible::Property::Label("Caption")]);
    let (pp, entry2) = (p.clone(), entry.clone());
    crate::courses::ask(
        &p.shared,
        "Caption",
        &format!(
            "Shown low over the first {} seconds of the clip.",
            crate::cards::CAPTION_SECONDS
        ),
        "Save",
        Some(entry.upcast_ref()),
        Some(entry.upcast_ref()),
        move || {
            let text = entry2.text().trim().to_owned();
            save_items(&pp, |items| {
                if let Some(item) = items.get_mut(index) {
                    item.caption = (!text.is_empty()).then_some(text);
                }
            });
        },
    );
}

/// New video: clips picked in the Library, or a kind made from a run, a
/// course, a tag, a collection, a ride or a feature (`library::kinds`).
fn new_video_dialog(p: &Page) {
    let settings = p.shared.settings().clone();
    let (kinds, errors) = library::kinds::all(settings.kinds_folder.as_deref());
    let db = settings
        .run_database
        .as_ref()
        .and_then(|path| timer_core::TimerDatabase::load(path).ok())
        .unwrap_or_default();
    let laps: HashMap<String, f64> = db
        .courses
        .iter()
        .flat_map(|c| timer_core::board::course_board(c, &db.runs).rows)
        .filter_map(|r| Some((r.run_id.clone(), r.lap_seconds?)))
        .collect();
    let course_name = |id: &str| {
        db.courses
            .iter()
            .find(|c| c.id == id)
            .map_or(id.to_owned(), |c| c.name.clone())
    };
    let mut runs: Vec<&timer_core::models::RunRecord> = db
        .runs
        .iter()
        .filter(|r| r.committed && !r.ignored)
        .collect();
    runs.sort_by(|a, b| (&b.date, &b.capture_time).cmp(&(&a.date, &a.capture_time)));
    let run_choices: Vec<(String, String)> = runs
        .iter()
        .map(|r| {
            let lap = laps
                .get(&r.id)
                .map(|l| format!(" · {}", library::kinds::lap_text(*l)))
                .unwrap_or_default();
            (
                r.id.clone(),
                format!("{} · {}{lap}", course_name(&r.course_id), r.date),
            )
        })
        .collect();
    let course_choices: Vec<(String, String)> = db
        .courses
        .iter()
        .filter_map(|c| {
            let n = runs.iter().filter(|r| r.course_id == c.id).count();
            (n > 0).then(|| {
                (
                    c.id.clone(),
                    format!("{} ({n} {})", c.name, if n == 1 { "run" } else { "runs" }),
                )
            })
        })
        .collect();
    let (clips, catalog) = Library::open_default()
        .and_then(|l| Ok((l.clips()?, l.catalog()?)))
        .unwrap_or_default();
    let counted = |n: usize| format!("{n} {}", if n == 1 { "clip" } else { "clips" });
    let tag_choices: Vec<(String, String)> = catalog
        .all_tags()
        .into_iter()
        .map(|(t, n)| (t.clone(), format!("{t} ({})", counted(n))))
        .collect();
    let collection_choices: Vec<(String, String)> = catalog
        .collections
        .iter()
        .map(|c| {
            (
                c.id.to_string(),
                format!("{} ({})", c.name, counted(c.clips.len())),
            )
        })
        .collect();
    let ride_choices: Vec<(String, String)> = catalog
        .rides(&clips)
        .into_iter()
        .map(|r| {
            (
                r.id.clone(),
                format!("{} ({})", r.title(), counted(r.clips.len())),
            )
        })
        .collect();
    let feature_choices: Vec<(String, String)> = catalog
        .features
        .iter()
        .map(|f| {
            let n = f.attempts.len();
            (
                f.id.to_string(),
                format!(
                    "{} ({n} {})",
                    f.name,
                    if n == 1 { "attempt" } else { "attempts" }
                ),
            )
        })
        .collect();
    use library::kinds::Input;
    // Each input's choices, the dropdown for them, and what to say when
    // there are none.
    let inputs: Vec<(Input, Choices, &str, &str)> = vec![
        (
            Input::Run,
            run_choices,
            "Run",
            "No stored runs yet: time one first.",
        ),
        (
            Input::Course,
            course_choices,
            "Course",
            "No course has stored runs yet.",
        ),
        (
            Input::Tag,
            tag_choices,
            "Tag",
            "No clips are tagged yet (Library → Organise → Tags…).",
        ),
        (
            Input::Collection,
            collection_choices,
            "Collection",
            "No collections yet (Library → Organise → Add to collection…).",
        ),
        (
            Input::Ride,
            ride_choices,
            "Ride",
            "No rides in the Library yet.",
        ),
        (
            Input::Feature,
            feature_choices,
            "Feature",
            "No features yet (Library → Organise → Feature attempt…).",
        ),
    ];

    let form = gtk::Box::new(gtk::Orientation::Vertical, 8);
    let mut names = vec!["Clips you pick in the Library"];
    names.extend(kinds.iter().map(|k| k.name.as_str()));
    let kind = gtk::DropDown::from_strings(&names);
    kind.update_property(&[gtk::accessible::Property::Label("Kind")]);
    form.append(&kind);
    let about = label("", "dim-label");
    about.set_wrap(true);
    about.set_max_width_chars(40);
    form.append(&about);
    let pickers: Rc<Vec<(Input, Choices, gtk::DropDown, String)>> = Rc::new(
        inputs
            .into_iter()
            .map(|(input, choices, name, none)| {
                let pick = gtk::DropDown::from_strings(
                    &choices.iter().map(|(_, t)| t.as_str()).collect::<Vec<_>>(),
                );
                pick.update_property(&[gtk::accessible::Property::Label(name)]);
                form.append(&pick);
                (input, choices, pick, none.to_owned())
            })
            .collect(),
    );
    let title = gtk::Entry::builder().activates_default(true).build();
    title.update_property(&[gtk::accessible::Property::Label("Title")]);
    form.append(&title);
    if !errors.is_empty() {
        let e = label(&format!("Not read: {}", errors.join("; ")), "error");
        e.set_wrap(true);
        form.append(&e);
    }
    let kinds = Rc::new(kinds);
    let show_kind = {
        let (kinds, about, pickers, title) =
            (kinds.clone(), about.clone(), pickers.clone(), title.clone());
        move |picked: u32| {
            let k = (picked as usize).checked_sub(1).and_then(|i| kinds.get(i));
            let input = k.map(|k| k.input);
            about.set_text(&match k {
                None => "Name it, then tick its clips in the Library and choose Organise → Add to video….".to_owned(),
                Some(k) => match pickers.iter().find(|(i, ..)| Some(*i) == input) {
                    Some((_, choices, _, none)) if choices.is_empty() => {
                        format!("{} {none}", k.description)
                    }
                    _ => k.description.clone(),
                },
            });
            for (i, _, pick, _) in pickers.iter() {
                pick.set_visible(Some(*i) == input);
            }
            title.set_placeholder_text(Some(if k.is_some() {
                "Title (leave empty for the kind's)"
            } else {
                "Title, e.g. Ridge laps, November"
            }));
        }
    };
    show_kind(0);
    kind.connect_selected_notify(move |d| show_kind(d.selected()));
    let pp = p.clone();
    let (kind2, title2) = (kind.clone(), title.clone());
    crate::courses::ask(
        &p.shared,
        "New video",
        "",
        "Make",
        Some(form.upcast_ref()),
        Some(title.upcast_ref()),
        move || {
            let typed = title2.text().trim().to_owned();
            let picked = (kind2.selected() as usize)
                .checked_sub(1)
                .and_then(|i| kinds.get(i));
            let made = (|| -> Result<i64> {
                let library = Library::open_default()?;
                let Some(k) = picked else {
                    return library.new_video(&typed, "clips");
                };
                let input = pickers
                    .iter()
                    .find(|(i, ..)| *i == k.input)
                    .and_then(|(_, choices, pick, _)| choices.get(pick.selected() as usize))
                    .map(|(id, _)| id.clone())
                    .context("there's nothing to make it from yet")?;
                let mut strava = library.strava_index()?;
                library::strava::learn(&mut strava, &db, &library.clips()?);
                let plan = library::kinds::plan(
                    k,
                    &input,
                    library::kinds::Sources {
                        db: &db,
                        clips: &library.clips()?,
                        catalog: &library.catalog()?,
                        strava: Some(&strava),
                    },
                )?;
                let id = library.new_video(
                    if typed.is_empty() {
                        &plan.title
                    } else {
                        &typed
                    },
                    &k.id,
                )?;
                library.set_items(id, &plan.items)?;
                Ok(id)
            })();
            match made {
                Ok(id) => {
                    pp.state.borrow_mut().selected = Some(id);
                    pp.status.set_text("");
                    pp.shared.videos_changed();
                }
                Err(e) => pp.status.set_text(&format!("Not made: {e:#}")),
            }
        },
    );
}

/// An item's subtitle: when it was recorded, its length, and its run.
fn item_text(item: &Item, clip: Option<&Clip>, run: Option<&RunLabel>) -> String {
    let mut parts = Vec::new();
    match clip {
        Some(c) => {
            if let Some(r) = &c.recorded {
                parts.push(r.get(..16).unwrap_or(r).to_owned());
            }
        }
        None => parts.push("not in the Library now".to_owned()),
    }
    let fps = clip
        .and_then(|c| c.info.as_ref())
        .map_or(30.0, |i| i.fps().max(1.0));
    let seconds = (item.frames as f64 / fps).round() as i64;
    parts.push(format!("{}:{:02}", seconds / 60, seconds % 60));
    if let Some(r) = run {
        parts.push(if r.course.is_empty() {
            "timed".to_owned()
        } else {
            r.course.clone()
        });
    }
    parts.join(" · ")
}

/// Row titles and subtitles are markup.
/// A Resolve timeline that isn't a video yet: what it uses and how much of
/// that is here, and Make it a video.
fn show_timeline(p: &Page, row: &crate::resolve_projects::Row) {
    let s = p.state.borrow();
    let about = adw::PreferencesGroup::new();
    about.set_title(&glib_escape(&row.timeline));
    about.set_description(Some(&glib_escape(&format!(
        "A timeline in the Resolve project {}, last saved {}. Make it a video to give it a status and a YouTube link, and so its clips count as used.",
        row.project,
        crate::resolve_projects::when(row.modified)
    ))));
    let f = &row.footage;
    let footage = adw::ActionRow::new();
    footage.set_title("Footage");
    footage.set_subtitle(&glib_escape(&format!(
        "{} {} · {}",
        f.files,
        if f.files == 1 { "file" } else { "files" },
        f.text()
    )));
    about.add(&footage);
    for away in &row.away {
        let line = adw::ActionRow::new();
        line.set_title(&glib_escape(away));
        line.add_css_class("dim-label");
        about.add(&line);
    }
    p.detail.append(&about);

    let actions = gtk::Box::new(gtk::Orientation::Horizontal, 12);
    actions.set_halign(gtk::Align::End);
    let make = gtk::Button::with_label("Make it a video");
    make.add_css_class("suggested-action");
    make.set_sensitive(!s.busy);
    make.set_tooltip_text(Some(
        "Add it to Videos, with the clips it uses from the Library",
    ));
    actions.append(&make);
    let open = gtk::Button::with_label(if f.on_nas + f.elsewhere > 0 {
        "Copy footage and open in Resolve"
    } else {
        "Open in Resolve"
    });
    open.set_sensitive(!s.busy);
    open.set_tooltip_text(Some(
        "Copy what it uses from the NAS (you'll see how much first), then open it in Resolve, starting Resolve if need be",
    ));
    actions.prepend(&open);
    p.bar.append(&actions);
    let (pp, project, timeline) = (p.clone(), row.project.clone(), row.timeline.clone());
    open.connect_clicked(move |_| hydrate_and_open(&pp, project.clone(), Some(timeline.clone())));
    drop(s);
    let (pp, project, timeline) = (p.clone(), row.project.clone(), row.timeline.clone());
    make.connect_clicked(move |_| make_video(&pp, &project, &timeline));
}

/// What a Resolve timeline uses, as read from Resolve's database.
fn found_of(s: &State, project: &str, timeline: &str) -> Vec<OnTimeline> {
    s.resolve
        .iter()
        .flat_map(|r| &r.projects)
        .filter(|pr| pr.name == project)
        .flat_map(|pr| &pr.timelines)
        .find(|t| t.name == timeline)
        .map(|t| t.on_timeline())
        .unwrap_or_default()
}

/// Make it a video: links the timeline as a video and shows it.
fn make_video(p: &Page, project: &str, timeline: &str) {
    let found = found_of(&p.state.borrow(), project, timeline);
    match link_found(project, timeline, &found) {
        Ok((id, text)) => {
            p.status.set_text(&text);
            let mut s = p.state.borrow_mut();
            s.selected = Some(id);
            s.picked = None;
            drop(s);
            p.shared.videos_changed();
        }
        Err(e) => p.status.set_text(&format!("Not made: {e:#}")),
    }
}

/// Shows a timeline picked from a project's page: its video if it is one.
fn pick_timeline(p: &Page, r: &crate::resolve_projects::Row) {
    {
        let mut s = p.state.borrow_mut();
        s.expanded.insert(r.project.clone());
        match r.video {
            Some(id) => {
                s.selected = Some(id);
                s.picked = None;
            }
            None => s.picked = Some((r.project.clone(), r.timeline.clone())),
        }
    }
    fill_list(p);
    show(p);
}

/// A Resolve project's page: every timeline that uses footage, newest
/// first, each to open (its video, if it's one) or make a video of, and
/// Open in Resolve at the newest.
fn show_project(p: &Page, project: &str) {
    let s = p.state.borrow();
    let rows: Vec<crate::resolve_projects::Row> =
        project_rows(&s, project).into_iter().cloned().collect();
    let videos = rows.iter().filter(|r| r.video.is_some()).count();
    let about = adw::PreferencesGroup::new();
    about.set_title(&glib_escape(project));
    about.set_description(Some(&glib_escape(&format!(
        "A Resolve project, last saved {}: {} timelines with footage, {}. Make a video of each timeline you export; the others stay here as working timelines.",
        crate::resolve_projects::when(rows.iter().filter_map(|r| r.modified).max()),
        rows.len(),
        match videos {
            0 => "none a video yet".to_owned(),
            1 => "1 a video".to_owned(),
            n => format!("{n} videos"),
        }
    ))));
    for r in &rows {
        let line = adw::ActionRow::new();
        line.set_title(&glib_escape(&r.timeline));
        let f = &r.footage;
        let mut sub = [
            crate::resolve_projects::when(r.modified),
            format!(
                "{} {}",
                f.files,
                if f.files == 1 { "file" } else { "files" }
            ),
            f.text(),
        ]
        .into_iter()
        .filter(|t| !t.is_empty())
        .collect::<Vec<_>>()
        .join(" · ");
        if let Some(v) = r.video.and_then(|id| s.videos.iter().find(|v| v.id == id)) {
            sub = format!("Video: {} ({}) · {sub}", v.title, v.status.label());
        }
        line.set_subtitle(&glib_escape(&sub));
        line.set_activatable(true);
        if r.video.is_none() {
            let make = gtk::Button::with_label("Make it a video");
            make.set_valign(gtk::Align::Center);
            make.set_sensitive(!s.busy);
            line.add_suffix(&make);
            let (pp, project, timeline) = (p.clone(), r.project.clone(), r.timeline.clone());
            make.connect_clicked(move |_| make_video(&pp, &project, &timeline));
        }
        line.add_suffix(&gtk::Image::from_icon_name("go-next-symbolic"));
        let (pp, row) = (p.clone(), r.clone());
        line.connect_activated(move |_| {
            let (pp, row) = (pp.clone(), row.clone());
            gtk::glib::idle_add_local_once(move || pick_timeline(&pp, &row));
        });
        about.add(&line);
    }
    p.detail.append(&about);

    if let Some(newest) = rows.first() {
        let actions = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        actions.set_halign(gtk::Align::End);
        let f = &newest.footage;
        let open = gtk::Button::with_label(if f.on_nas + f.elsewhere > 0 {
            "Copy footage and open in Resolve"
        } else {
            "Open in Resolve"
        });
        open.add_css_class("suggested-action");
        open.set_sensitive(!s.busy);
        open.set_tooltip_text(Some(&format!(
            "Open it at its newest timeline, {}, copying what that uses from the NAS first (you'll see how much), starting Resolve if need be",
            newest.timeline
        )));
        actions.append(&open);
        p.bar.append(&actions);
        let (pp, project, timeline) = (p.clone(), newest.project.clone(), newest.timeline.clone());
        open.connect_clicked(move |_| {
            hydrate_and_open(&pp, project.clone(), Some(timeline.clone()))
        });
    }
}

fn glib_escape(text: &str) -> String {
    gtk::glib::markup_escape_text(text).to_string()
}

fn label(text: &str, class: &str) -> gtk::Label {
    let l = gtk::Label::new(Some(text));
    l.set_xalign(0.0);
    if !class.is_empty() {
        l.add_css_class(class);
    }
    l
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn items_say_when_how_long_and_which_run() {
        let item = Item {
            frames: 3660,
            ..Item::default()
        };
        let clip = Clip {
            recorded: Some("2026-11-22 09:30:12".into()),
            info: Some(library::MediaInfo {
                codec: "h264".into(),
                width: 1920,
                height: 1080,
                fps_num: 60,
                fps_den: 1,
                frames: None,
                duration_seconds: None,
                timecode: None,
                rotation: 0,
                creation_time: None,
                has_audio: true,
            }),
            ..Clip::default()
        };
        let run = RunLabel {
            id: "r1".into(),
            course: "Ridge".into(),
        };
        assert_eq!(
            item_text(&item, Some(&clip), Some(&run)),
            "2026-11-22 09:30 · 1:01 · Ridge"
        );
        assert_eq!(
            item_text(&item, None, None),
            "not in the Library now · 2:02"
        );
    }
}
