//! rtimer's help, usage errors and exit codes are the ones in
//! `tests/fixtures/cli/transcript.txt`, which the C++ rtimer-next is held to
//! too (decision 0010, step 4). `scripts/cli.sh --update` rewrites it.

use std::path::Path;
use std::process::Command;

#[test]
fn command_line_matches_the_transcript() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let out = Command::new("bash")
        .arg(root.join("scripts/cli.sh"))
        .arg("--check")
        .env("RTIMER", env!("CARGO_BIN_EXE_rtimer"))
        .output()
        .expect("running scripts/cli.sh");
    assert!(
        out.status.success(),
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}
