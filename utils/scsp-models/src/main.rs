#![windows_subsystem = "windows"]

mod ui;
mod worker;

use gpui::*;
use gpui_ce_elements::editable_text::{
    EditableTextState, StringStorage, TextChanged,
    actions::{DEFAULT_INPUT_CONTEXT, default_bindings},
};
use serde_json::{Value, json};
use std::{
    collections::BTreeSet,
    path::PathBuf,
    sync::{Arc, mpsc},
    time::Duration,
};
use worker::{Event, Model};

const CATEGORIES: [&str; 7] = [
    "All models",
    "Outfits",
    "Hair",
    "Accessories",
    "Faces",
    "Other",
    "Loose meshes",
];
const AVAILABILITY: [&str; 4] = ["All", "Complete", "Partial", "Unavailable"];
const ACCESSORIES: [&str; 6] = ["All types", "Glasses", "Earrings", "Hair", "Hats", "Other"];

impl Model {
    fn ready(&self) -> usize {
        self.parts.iter().filter(|p| !p.digest.is_empty()).count()
    }

    fn availability(&self) -> usize {
        match self.ready() {
            0 => 3,
            n if n == self.parts.len() => 1,
            _ => 2,
        }
    }

    fn label(&self) -> String {
        if self.idol.is_empty() {
            self.title.clone()
        } else {
            format!("{} · {}", self.idol, self.title)
        }
    }

    fn index(&mut self) {
        let mut text = format!("{} {} {}", self.label(), self.code, self.category);
        for part in &self.parts {
            text.push(' ');
            text.push_str(&part.name);
        }
        self.search = text.to_lowercase();
    }

    fn matches(&self, term: &str) -> bool {
        self.search.contains(term)
            || (term.len() >= 6
                && (self
                    .file
                    .rsplit(['\\', '/'])
                    .next()
                    .unwrap_or("")
                    .to_lowercase()
                    .contains(term)
                    || self.parts.iter().any(|p| {
                        p.digest.starts_with(term)
                            || p.path
                                .rsplit(['\\', '/'])
                                .next()
                                .unwrap_or("")
                                .to_lowercase()
                                .contains(term)
                    })))
    }

    fn accessory_type(&self) -> usize {
        ["glass", "earring", "hair", "hat"]
            .iter()
            .position(|s| self.search.contains(s))
            .map_or(5, |i| i + 1)
    }
}

struct Picker {
    worker: mpsc::Sender<Value>,
    game: PathBuf,
    output: PathBuf,
    job: Option<PathBuf>,
    search: Entity<EditableTextState>,
    _subscription: Subscription,
    models: Vec<Model>,
    characters: Vec<String>,
    character: usize,
    category: usize,
    counts: [usize; CATEGORIES.len()],
    availability: usize,
    accessory: usize,
    results: Vec<usize>,
    scroll: UniformListScrollHandle,
    active: Option<usize>,
    checked: Vec<bool>,
    serial: usize,
    preview: Option<Arc<Image>>,
    preview_mode: String,
    enlarged: bool,
    preview_focus: FocusHandle,
    preview_pending: bool,
    preview_delay: Option<Task<()>>,
    busy: Option<String>,
    progress: Option<f32>,
    info: String,
    message: Option<(String, bool)>,
}

impl Picker {
    fn new(cx: &mut Context<Self>) -> Self {
        let game = std::env::current_exe()
            .unwrap()
            .parent()
            .unwrap()
            .to_owned();
        let output = std::fs::read(game.join("scsp-config.json"))
            .ok()
            .and_then(|bytes| serde_json::from_slice::<Value>(&bytes).ok())
            .and_then(|config| {
                config
                    .get("modelOverridePath")?
                    .as_str()
                    .filter(|path| !path.is_empty() && !path.contains('\0'))
                    .map(|path| game.join(path))
            })
            .unwrap_or_else(|| game.join("ModelExports"));
        let search = cx.new(|cx| EditableTextState::new(StringStorage::default(), cx));
        let subscription = cx.subscribe(&search, |this: &mut Self, _, _: &TextChanged, cx| {
            this.filter(cx)
        });
        let (worker, responses) = worker::start();
        cx.spawn(async move |this, cx| {
            while let Ok(event) = responses.recv().await {
                if this
                    .update(cx, |view: &mut Self, cx| view.receive(event, cx))
                    .is_err()
                {
                    break;
                }
            }
        })
        .detach();
        let mut picker = Self {
            worker,
            output,
            game,
            job: None,
            search,
            _subscription: subscription,
            models: vec![],
            characters: vec![],
            character: 0,
            category: 0,
            counts: [0; CATEGORIES.len()],
            availability: 0,
            accessory: 0,
            results: vec![],
            scroll: UniformListScrollHandle::new(),
            active: None,
            checked: vec![],
            serial: 0,
            preview: None,
            preview_mode: String::new(),
            enlarged: false,
            preview_focus: cx.focus_handle(),
            preview_pending: false,
            preview_delay: None,
            busy: None,
            progress: None,
            info: String::new(),
            message: None,
        };
        picker.request(
            json!({"action":"load","game":picker.game}),
            "Opening library…",
            cx,
        );
        picker
    }

    fn request(&mut self, request: Value, status: &str, cx: &mut Context<Self>) {
        self.busy = Some(status.to_owned());
        self.message = None;
        if self.worker.send(request).is_err() {
            self.receive(
                Event::Failed {
                    error: "Worker stopped. Restart SCSP Models.".into(),
                },
                cx,
            );
        }
        cx.notify();
    }

    fn receive(&mut self, event: Event, cx: &mut Context<Self>) {
        match event {
            Event::Progress { done, total } => {
                self.progress = Some(done as f32 / total as f32);
                self.busy = Some(format!(
                    "Scanning {} of {} files",
                    number(done),
                    number(total)
                ));
            }
            Event::Catalog {
                mut models,
                total,
                skipped,
            } => {
                self.busy = None;
                self.progress = None;
                let mut names = BTreeSet::new();
                for model in &mut models {
                    model.index();
                    if !model.idol.is_empty() {
                        names.insert(model.idol.clone());
                    }
                }
                self.characters = vec!["All".into(), "No ID".into()];
                self.characters.extend(names);
                self.models = models;
                self.info = format!("{} files indexed", number(total));
                if skipped > 0 {
                    self.info.push_str(&format!(" · {skipped} skipped"));
                }
                self.reset(cx);
            }
            Event::Preview {
                serial,
                preview,
                mode,
            } => {
                if self.serial == serial {
                    self.preview_pending = false;
                    self.preview_mode = mode;
                    if !preview.is_empty() {
                        self.preview = Some(Arc::new(Image::from_bytes(ImageFormat::Png, preview)));
                    }
                }
            }
            Event::Extracted {
                extracted,
                textures,
            } => {
                self.busy = None;
                let maps = match textures {
                    0 => "no linked textures found".to_owned(),
                    1 => "1 texture".to_owned(),
                    n => format!("{n} textures"),
                };
                self.message = Some((format!("Extracted {} · {maps}", parts(extracted)), false));
            }
            Event::Failed { error } => {
                self.busy = None;
                self.progress = None;
                self.message = Some((error, true));
            }
        }
        cx.notify();
    }

    fn scan(&mut self, job: Option<PathBuf>, cx: &mut Context<Self>) {
        self.job = job;
        self.models.clear();
        self.info.clear();
        self.characters.clear();
        self.reset(cx);
        self.request(
            json!({"action":"scan","game":self.game,"job":self.job}),
            "Reading files…",
            cx,
        );
    }

    fn pick_directory(&self, job: bool, cx: &mut Context<Self>) {
        let picked = cx.prompt_for_paths(PathPromptOptions {
            files: false,
            directories: true,
            multiple: false,
            prompt: Some(
                if job {
                    "Open Downloader job"
                } else {
                    "Choose output folder"
                }
                .into(),
            ),
        });
        cx.spawn(async move |this, cx| {
            if let Ok(Ok(Some(paths))) = picked.await
                && let Some(path) = paths.into_iter().next()
            {
                let _ = this.update(cx, |view, cx| {
                    if job {
                        view.scan(Some(path), cx);
                    } else {
                        view.output = path;
                        view.message = None;
                        cx.notify();
                    }
                });
            }
        })
        .detach();
    }

    fn reset(&mut self, cx: &mut Context<Self>) {
        self.category = 0;
        self.character = 0;
        self.availability = 0;
        self.accessory = 0;
        self.search.update(cx, |field, cx| field.emplace("", cx));
        self.filter(cx);
    }

    fn filter(&mut self, cx: &mut Context<Self>) {
        let query = self.search.read(cx).as_str().to_lowercase();
        let terms: Vec<_> = query.split_whitespace().collect();
        self.results.clear();
        self.counts.fill(0);
        for (i, model) in self.models.iter().enumerate() {
            let character_match = match self.character {
                0 => true,
                1 => model.idol.is_empty(),
                c => self.characters[c] == model.idol,
            };
            if character_match
                && (self.availability == 0 || self.availability == model.availability())
                && terms.iter().all(|t| model.matches(t))
            {
                self.counts[0] += 1;
                let category = CATEGORIES
                    .iter()
                    .position(|&s| s == model.category)
                    .unwrap_or(5);
                self.counts[category] += 1;
                if (self.category == 0 || self.category == category)
                    && (self.accessory == 0 || model.accessory_type() == self.accessory)
                {
                    self.results.push(i);
                }
            }
        }
        self.scroll.scroll_to_item_strict(0, ScrollStrategy::Top);
        self.select(self.results.first().copied(), cx);
    }

    fn select(&mut self, active: Option<usize>, cx: &mut Context<Self>) {
        if matches!(self.message, Some((_, false))) {
            self.message = None;
        }
        self.active = active;
        self.checked.clear();
        self.preview = None;
        self.enlarged = false;
        self.preview_mode.clear();
        self.preview_delay = None;
        self.preview_pending = false;
        self.serial += 1;
        if let Some(i) = active {
            let model = &self.models[i];
            self.checked = model.parts.iter().map(|p| !p.digest.is_empty()).collect();
            if model.ready() > 0 {
                self.preview_pending = true;
                let request = json!({"action":"preview","serial":self.serial,"prefab":model.file,"parts":model.parts});
                let worker = self.worker.clone();
                self.preview_delay = Some(cx.spawn(async move |_, cx| {
                    cx.background_executor()
                        .timer(Duration::from_millis(180))
                        .await;
                    let _ = worker.send(request);
                }));
            }
        }
        cx.notify();
    }

    fn destination(&self) -> PathBuf {
        if let Some(i) = self.active {
            let code = &self.models[i].code;
            if code
                .chars()
                .all(|c| c.is_ascii_alphanumeric() || matches!(c, '_' | '-'))
            {
                return self.output.join(code);
            }
        }
        self.output.clone()
    }

    fn extract(&mut self, cx: &mut Context<Self>) {
        if let Some(i) = self.active {
            let parts: Vec<_> = self.models[i]
                .parts
                .iter()
                .zip(&self.checked)
                .filter_map(|(part, &checked)| checked.then_some(part))
                .collect();
            self.request(
                json!({"action":"extract","parts":parts,"prefab":self.models[i].file,
                       "code":self.models[i].code,"folder":self.destination()}),
                "Extracting…",
                cx,
            );
        }
    }
}

fn parts(n: usize) -> String {
    format!("{n} {}", if n == 1 { "part" } else { "parts" })
}

fn number(n: usize) -> String {
    if n < 1000 {
        n.to_string()
    } else {
        format!("{},{:03}", number(n / 1000), n % 1000)
    }
}

fn main() {
    let mut args = std::env::args_os().skip(1);
    if args.next().as_deref() == Some(std::ffi::OsStr::new("--prepare")) {
        let Some(dir) = args.next() else {
            std::process::exit(2);
        };
        if let Err(error) = worker::prepare(PathBuf::from(dir)) {
            eprintln!("{error}");
            std::process::exit(1);
        }
        return;
    }
    gpui_platform::application()
        .with_quit_mode(QuitMode::LastWindowClosed)
        .run(|cx: &mut App| {
            cx.bind_keys(default_bindings().as_keybindings(Some(DEFAULT_INPUT_CONTEXT)));
            let bounds = Bounds::centered(None, size(px(1160.), px(800.)), cx);
            cx.open_window(
                WindowOptions {
                    window_bounds: Some(WindowBounds::Windowed(bounds)),
                    window_min_size: Some(size(px(940.), px(610.))),
                    ..Default::default()
                },
                |window, cx| {
                    window.set_window_title("SCSP Models");
                    cx.new(Picker::new)
                },
            )
            .unwrap();
            cx.activate(true);
        });
}
