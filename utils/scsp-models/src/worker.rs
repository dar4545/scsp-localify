use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::{
    env, fs,
    io::{self, BufRead, BufReader, Write},
    os::windows::process::CommandExt,
    path::PathBuf,
    process::{Command, Stdio},
    sync::mpsc,
    thread,
};

#[derive(Deserialize, Serialize)]
pub struct Part {
    pub name: String,
    pub path: String,
    pub digest: String,
    pub vertices: usize,
}

#[derive(Deserialize)]
pub struct Model {
    pub title: String,
    pub category: String,
    pub code: String,
    pub file: String,
    pub idol: String,
    pub parts: Vec<Part>,
    #[serde(skip)]
    pub search: String,
}

#[derive(Deserialize)]
#[serde(untagged)]
pub enum Event {
    Progress {
        done: usize,
        total: usize,
    },
    Catalog {
        models: Vec<Model>,
        total: usize,
        skipped: usize,
    },
    Preview {
        serial: usize,
        preview: Vec<u8>,
        mode: String,
    },
    Extracted {
        extracted: usize,
        textures: usize,
    },
    Failed {
        error: String,
    },
}

pub fn start() -> (mpsc::Sender<Value>, async_channel::Receiver<Event>) {
    let (requests, input) = mpsc::channel();
    let (output, events) = async_channel::unbounded();
    thread::spawn(move || {
        if let Err(error) = run(input, &output) {
            let _ = output.send_blocking(Event::Failed {
                error: error.to_string(),
            });
        }
    });
    (requests, events)
}

// Use the very same embedded converter for the picker and offline game startup.
fn converter(offline: bool) -> io::Result<Command> {
    let dir = PathBuf::from(env::var_os("LOCALAPPDATA").unwrap()).join("SCSP Models");
    fs::create_dir_all(&dir)?;
    fs::write(
        dir.join("scsp_mesh.py"),
        include_bytes!("../../scsp_mesh.py"),
    )?;
    fs::write(dir.join("catalog.py"), include_bytes!("../catalog.py"))?;
    fs::write(
        dir.join("mesh_preview.py"),
        include_bytes!("../mesh_preview.py"),
    )?;
    let uv = PathBuf::from(env::var_os("USERPROFILE").unwrap()).join(".local/bin/uv.exe");
    let mut command = Command::new(if uv.is_file() { uv } else { "uv".into() });
    command.arg("--no-config");
    if offline {
        command.args(["--offline", "--no-python-downloads"]);
    }
    command
        .args(["run", "--no-project", "--script", "catalog.py"])
        .current_dir(dir)
        .env("PYTHONUTF8", "1")
        .env("UV_NO_PROGRESS", "1")
        .creation_flags(0x08000000); // CREATE_NO_WINDOW
    Ok(command)
}

pub fn prepare(batch: PathBuf) -> io::Result<()> {
    let result = converter(true)?
        .arg("--prepare")
        .arg(batch)
        .stdin(Stdio::null())
        .output()?;
    if !result.status.success() {
        return Err(io::Error::other(
            String::from_utf8_lossy(&result.stderr).trim().to_owned(),
        ));
    }
    Ok(())
}

// One worker keeps UnityPy and the graphics context warm.
fn run(input: mpsc::Receiver<Value>, output: &async_channel::Sender<Event>) -> io::Result<()> {
    let mut child = converter(false)?
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| {
            io::Error::other(format!("Could not start uv. Install uv and restart. {e}"))
        })?;
    let mut stdin = child.stdin.take().unwrap();
    thread::spawn(move || {
        for request in input {
            if writeln!(stdin, "{request}").is_err() {
                break;
            }
        }
    });
    let stdout = child.stdout.take().unwrap();
    let status = thread::spawn(move || child.wait_with_output());
    for line in BufReader::new(stdout).lines() {
        // Blender writes informational messages to stdout when saving projects.
        let line = line?;
        let Some(json) = line.strip_prefix("SCSP:") else {
            continue;
        };
        let event = serde_json::from_str(json).map_err(io::Error::other)?;
        if output.send_blocking(event).is_err() {
            return Ok(());
        }
    }
    let result = status.join().unwrap()?;
    if !result.status.success() {
        return Err(io::Error::other(
            String::from_utf8_lossy(&result.stderr).trim().to_owned(),
        ));
    }
    Ok(())
}
