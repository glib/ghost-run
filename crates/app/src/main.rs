//! Ghost Run: the desktop app (no arguments) and the headless import commands.

mod appearance;
mod cards;
mod catalog_ui;
mod courses;
mod desktop;
mod import_page;
mod keys;
mod library_page;
mod organise_ui;
mod output_page;
mod resolve;
mod resolve_menu;
mod resolve_projects;
mod runs_page;
mod settings_dialog;
mod shared;
mod shell;
mod strava_ui;
mod time_page;
mod tracks_view;
mod ui;
mod updates;
mod videos_page;

use anyhow::{Context, Result};
use clap::{Parser, Subcommand};
use ingest::{
    diagnostics, discovery,
    jobs::Jobs,
    model::Cancel,
    pipeline,
    settings::{self, Destination, Settings},
};
use std::path::PathBuf;

#[derive(Parser)]
#[command(version = env!("GHOST_RUN_VERSION"), about)]
struct Cli {
    #[command(subcommand)]
    command: Option<Action>,
}
#[derive(Subcommand)]
enum Action {
    /// Scan and preflight. Writes nothing except temporary storage capability checks.
    Plan {
        source: PathBuf,
        archive: PathBuf,
        editing: PathBuf,
        #[arg(long)]
        archive_only: bool,
        #[arg(long, help = "Explicitly allow local archives for testing")]
        allow_local_archive: bool,
    },
    /// Start a new verified batch (originals are never removed).
    Ingest {
        source: PathBuf,
        archive: PathBuf,
        editing: PathBuf,
        #[arg(long)]
        archive_only: bool,
        #[arg(long)]
        allow_local_archive: bool,
    },
    /// Revalidate and resume a previous batch; card is unnecessary for verified archives.
    Retry {
        batch: String,
        #[arg(long)]
        item: Option<usize>,
    },
    History,
    Report {
        batch: String,
        output: PathBuf,
    },
    /// List owned partials; --remove explicitly removes only those partials.
    Cleanup {
        batch: String,
        #[arg(long)]
        remove: bool,
    },
    /// Check installed FFmpeg and required MOV/PCM support.
    Doctor,
    /// Interactive synthetic UI slice, without source or destination writes.
    Demo,
}
fn main() -> Result<()> {
    let cli = Cli::parse();
    // Settings and history from the separate resolve-ingest app move over once.
    if let Err(e) = settings::move_from_resolve_ingest() {
        eprintln!("ghost-run: {e:#}");
    }
    if cli.command.is_none() || matches!(cli.command, Some(Action::Demo)) {
        ui::run(matches!(cli.command, Some(Action::Demo)));
        return Ok(());
    }
    tokio::runtime::Runtime::new()?.block_on(headless(cli.command.unwrap()))
}
async fn headless(action: Action) -> Result<()> {
    let cancel = Cancel::default();
    let signal = cancel.clone();
    tokio::spawn(async move {
        if tokio::signal::ctrl_c().await.is_ok() {
            signal.request();
        }
    });
    let mut jobs = Jobs::open(&settings::data_dir())?;
    let (tx, rx) = std::sync::mpsc::sync_channel(64);
    std::thread::spawn(move || {
        while let Ok(event) = rx.recv() {
            if let ingest::model::Event::Message(m) = event {
                eprintln!("{m}");
            }
        }
    });
    match action {
        Action::Plan {
            source,
            archive,
            editing,
            archive_only,
            allow_local_archive,
        }
        | Action::Ingest {
            source,
            archive,
            editing,
            archive_only,
            allow_local_archive,
        } => {
            let is_plan = std::env::args().nth(1).as_deref() == Some("plan");
            let settings = Settings {
                source: std::fs::canonicalize(source).context("Source unavailable")?,
                archive: Some(Destination::select(archive, !allow_local_archive)?),
                editing: Some(Destination::select(editing, false)?),
                ..Default::default()
            };
            let mut candidates = discovery::scan(&settings.source, &cancel).await?;
            if archive_only {
                for c in &mut candidates {
                    c.selected = true;
                    c.editing = false;
                }
            }
            let mut batch = pipeline::plan(settings, candidates, &cancel).await?;
            if is_plan {
                println!("{}", serde_json::to_string_pretty(&batch)?);
            } else {
                jobs.save(&batch)?;
                println!("Batch {}", batch.id);
                pipeline::run(&mut jobs, &mut batch, None, &cancel, &tx).await?;
                println!("{}: {}", batch.status, batch.summary());
                anyhow::ensure!(
                    batch.status == "Completed",
                    "Batch incomplete; use retry {}",
                    batch.id
                );
            }
        }
        Action::Retry { batch, item } => {
            let mut batch = jobs.load(&batch)?;
            if let Some(i) = item {
                anyhow::ensure!(i < batch.items.len(), "Item index out of range");
            }
            pipeline::run(&mut jobs, &mut batch, item, &cancel, &tx).await?;
            println!("{}: {}", batch.status, batch.summary());
            anyhow::ensure!(batch.status == "Completed", "Batch remains incomplete");
        }
        Action::History => {
            for batch in jobs.history()? {
                println!(
                    "{}  {}  {}  {}",
                    batch.id,
                    batch.created_at,
                    batch.status,
                    batch.summary()
                );
            }
        }
        Action::Report { batch, output } => diagnostics::export(&jobs.load(&batch)?, &output)?,
        Action::Cleanup { batch, remove } => {
            let batch = jobs.load(&batch)?;
            if remove {
                println!(
                    "Removed {} bytes of owned partials",
                    pipeline::cleanup(&jobs, &batch)?
                );
            } else {
                for (archive, path, size) in pipeline::stale_partials(&batch)? {
                    println!(
                        "{} {} {}",
                        if archive { "archive" } else { "editing" },
                        size,
                        path.display()
                    );
                }
            }
        }
        Action::Doctor => println!(
            "{}\nMOV muxer and PCM s24le encoder available",
            ingest::media::check_tools(&cancel).await?
        ),
        Action::Demo => unreachable!(),
    }
    Ok(())
}
