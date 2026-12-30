use super::*;
use gpui::prelude::*;
use gpui_ce_elements::editable_text::text_input;

const INK: u32 = 0x1e283e;
const MUTED: u32 = 0x64718a;
const LINE: u32 = 0xe0e5ef;
const TINT: u32 = 0xf6f8fc;
const ACCENT: u32 = 0x4858cc;
const PALE: u32 = 0xe9edff;
const WHITE: u32 = 0xffffff;
const GOOD: u32 = 0x15826d;
const RED: u32 = 0xb94346;

fn row() -> Div {
    div().flex().items_center()
}
fn col() -> Div {
    div().flex().flex_col()
}
fn small() -> Div {
    div().text_size(px(13.)).text_color(rgb(MUTED))
}
fn heading() -> Div {
    div().text_size(px(16.)).font_weight(FontWeight::SEMIBOLD)
}

fn icon(name: &str, size: f32, color: u32) -> impl IntoElement {
    let path = match name {
        "All models" => "M3 3h7v7H3zM14 3h7v7h-7zM3 14h7v7H3zM14 14h7v7h-7z",
        "Outfits" => "M8 3l-6 3 2 5 3-1v11h10V10l3 1 2-5-6-3a4 4 0 0 1-8 0Z",
        "Hair" => {
            "M4 20C7 14 1 4 11 3c11-1 7 11 10 17M7 21c2-4 0-7 2-10 2-2 3-2 4-5 0 5 5 6 4 15M10 21c1-2 1-3 1-5"
        }
        "Accessories" => "M2 9l5-6h10l5 6-10 12ZM2 9h20M12 21 8 9l4-6 4 6-4 12",
        "Faces" => "M4 11C4 5 7 3 12 3s8 2 8 8-5 10-8 10-8-4-8-10ZM9 10v1M15 10v1M10 15q2 2 4 0",
        "Other" => "M3 7l9-4 9 4-9 4ZM3 12l9 4 9-4M3 17l9 4 9-4",
        "search" => "M17 10a7 7 0 1 1-14 0 7 7 0 1 1 14 0ZM15 15l6 6",
        "folder" => "M3 19V5h7l2 2h9v12ZM3 10h18",
        "refresh" => "M20 10a8 8 0 1 0-1 7M20 4v6h-6",
        "extract" => "M12 3v12m-5-5 5 5 5-5M4 15v5h16v-5",
        "check" => "M4 12l5 5L20 6",
        "clear" => "M6 6l12 12M18 6 6 18",
        "next" => "M9 6l6 6-6 6",
        "enlarge" => "M14 4h6v6M20 4l-7 7M4 14v6h6M4 20l7-7",
        _ => "M12 2 3 7v10l9 5 9-5V7ZM3 7l9 5 9-5M12 12v10M7.5 4.5l9 5",
    };
    let svg_data = format!(
        r#"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24"><path fill="none" stroke="black" stroke-width="1.75" stroke-linecap="round" stroke-linejoin="round" d="{path}"/></svg>"#
    );
    svg()
        .data(svg_data.as_bytes())
        .size(px(size))
        .flex_none()
        .text_color(rgb(color))
}

fn button(id: &'static str, label: impl Into<SharedString>, symbol: &str) -> Stateful<Div> {
    row()
        .id(id)
        .gap_2()
        .px_3()
        .h(px(35.))
        .flex_none()
        .rounded_md()
        .cursor_pointer()
        .border_1()
        .border_color(rgb(LINE))
        .bg(rgb(WHITE))
        .hover(|s| s.bg(rgb(TINT)))
        .text_size(px(13.))
        .font_weight(FontWeight::MEDIUM)
        .when(!symbol.is_empty(), |d| d.child(icon(symbol, 16., MUTED)))
        .child(label.into())
}

impl Picker {
    fn toolbar(&self, cx: &mut Context<Self>) -> Div {
        row()
            .h(px(74.))
            .px_5()
            .gap_3()
            .flex_none()
            .border_b_1()
            .border_color(rgb(LINE))
            .child(
                row()
                    .w(px(207.))
                    .gap_3()
                    .child(
                        row()
                            .size(px(38.))
                            .justify_center()
                            .rounded_lg()
                            .bg(rgb(ACCENT))
                            .child(icon("cube", 25., WHITE)),
                    )
                    .child(
                        div()
                            .text_size(px(20.))
                            .font_weight(FontWeight::BOLD)
                            .child("SCSP Models"),
                    ),
            )
            .child(
                row()
                    .flex_1()
                    .min_w_0()
                    .h(px(39.))
                    .gap_2()
                    .px_3()
                    .rounded_lg()
                    .border_1()
                    .border_color(rgb(LINE))
                    .bg(rgb(TINT))
                    .child(icon("search", 18., MUTED))
                    .child(
                        text_input("search")
                            .state(self.search.downgrade())
                            .placeholder("Search characters, parts or model IDs")
                            .placeholder_color(rgb(MUTED))
                            .caret_color(rgb_to_hsla(rgb(ACCENT)))
                            .caret_blink_interval_500ms()
                            .flex_1()
                            .min_w_0()
                            .min_h_auto()
                            .max_h_auto()
                            .whitespace_nowrap(),
                    )
                    .when(!self.search.read(cx).as_str().is_empty(), |d| {
                        d.child(
                            row()
                                .id("clear")
                                .cursor_pointer()
                                .child(icon("clear", 16., MUTED))
                                .on_click(cx.listener(|s, _, _, cx| {
                                    s.search.update(cx, |v, cx| v.emplace("", cx))
                                })),
                        )
                    }),
            )
            .child(
                button(
                    "job",
                    if self.job.is_some() {
                        "Game files"
                    } else {
                        "Open Downloader job"
                    },
                    "folder",
                )
                .when(self.busy.is_none(), |d| {
                    d.on_click(cx.listener(|s, _, _, cx| {
                        if s.job.is_some() {
                            s.scan(None, cx);
                        } else {
                            s.pick_directory(true, cx);
                        }
                    }))
                })
                .when(self.busy.is_some(), |d| d.opacity(0.5).cursor_default()),
            )
            .child(
                button("refresh", "Rescan", "refresh")
                    .when(self.busy.is_none(), |d| {
                        d.on_click(cx.listener(|s, _, _, cx| s.scan(s.job.clone(), cx)))
                    })
                    .when(self.busy.is_some(), |d| d.opacity(0.5).cursor_default()),
            )
    }

    fn sidebar(&self, cx: &mut Context<Self>) -> impl IntoElement {
        col()
            .id("filters")
            .w(px(233.))
            .flex_none()
            .overflow_y_scroll()
            .bg(rgb(TINT))
            .border_r_1()
            .border_color(rgb(LINE))
            .px_4()
            .py_3()
            .gap(px(2.))
            .child(
                row()
                    .mb_2()
                    .justify_between()
                    .child(heading().child("Categories"))
                    .child(
                        small()
                            .id("reset")
                            .text_color(rgb(ACCENT))
                            .cursor_pointer()
                            .hover(|s| s.underline())
                            .child("Reset")
                            .on_click(cx.listener(|s, _, _, cx| s.reset(cx))),
                    ),
            )
            .children(CATEGORIES.iter().enumerate().map(|(i, &item)| {
                let active = self.category == i;
                let color = if active { ACCENT } else { MUTED };
                row()
                    .id(("category", i))
                    .h(px(31.))
                    .px_2()
                    .flex_none()
                    .gap_2()
                    .rounded_md()
                    .cursor_pointer()
                    .when(active, |d| {
                        d.bg(rgb(PALE))
                            .text_color(rgb(ACCENT))
                            .font_weight(FontWeight::SEMIBOLD)
                    })
                    .when(!active, |d| d.hover(|s| s.bg(rgb(0xedeff7))))
                    .child(icon(item, 17., color))
                    .child(div().flex_1().child(item))
                    .child(small().text_color(rgb(color)).child(number(self.counts[i])))
                    .on_click(cx.listener(move |s, _, _, cx| {
                        s.category = i;
                        s.accessory = 0;
                        s.filter(cx);
                    }))
            }))
            .child(
                heading()
                    .mt_3()
                    .mb_1()
                    .pt_3()
                    .border_t_1()
                    .border_color(rgb(LINE))
                    .child("Character"),
            )
            .children(self.characters.chunks(3).enumerate().map(|(y, pair)| {
                row()
                    .gap_1()
                    .flex_none()
                    .children(pair.iter().enumerate().map(|(x, name)| {
                        let i = 3 * y + x;
                        row()
                            .id(("character", i))
                            .h(px(26.))
                            .min_w_0()
                            .flex_1()
                            .px_1()
                            .rounded_md()
                            .cursor_pointer()
                            .text_size(px(13.))
                            .child(div().truncate().child(name.clone()))
                            .when(self.character == i, |d| {
                                d.bg(rgb(PALE))
                                    .text_color(rgb(ACCENT))
                                    .font_weight(FontWeight::SEMIBOLD)
                            })
                            .when(self.character != i, |d| d.hover(|s| s.bg(rgb(0xedeff7))))
                            .on_click(cx.listener(move |s, _, _, cx| {
                                s.character = if s.character == i { 0 } else { i };
                                s.filter(cx);
                            }))
                    }))
            }))
    }

    fn result_row(&self, i: usize, cx: &mut Context<Self>) -> impl IntoElement + use<> {
        let model = &self.models[i];
        let active = self.active == Some(i);
        let (fg, bg) = match model.category.as_str() {
            "Outfits" => (0x535cc6, 0xeceeff),
            "Hair" => (0xa14b76, 0xfbeaf2),
            "Faces" => (0x99612a, 0xffefd9),
            "Accessories" => (0x128378, 0xe2f6f2),
            _ => (MUTED, TINT),
        };
        let state = model.availability();
        let summary = match state {
            1 => parts(model.parts.len()),
            2 => format!("{} / {} parts", model.ready(), model.parts.len()),
            _ => "Unavailable".to_owned(),
        };
        row()
            .id(("model", i))
            .w_full()
            .h(px(65.))
            .px_4()
            .gap_3()
            .cursor_pointer()
            .border_b_1()
            .border_color(rgb(LINE))
            .when(active, |d| {
                d.bg(rgb(0xeef1ff))
                    .border_l_3()
                    .border_color(rgb(ACCENT))
                    .pl(px(13.))
            })
            .when(!active, |d| d.hover(|s| s.bg(rgb(TINT))))
            .child(
                row()
                    .size(px(36.))
                    .justify_center()
                    .flex_none()
                    .rounded_lg()
                    .bg(rgb(if active { WHITE } else { bg }))
                    .child(icon(&model.category, 20., fg)),
            )
            .child(
                col()
                    .flex_1()
                    .min_w_0()
                    .gap_1()
                    .child(
                        div()
                            .truncate()
                            .font_weight(FontWeight::SEMIBOLD)
                            .child(model.label()),
                    )
                    .child(small().truncate().child(model.code.clone())),
            )
            .child(
                small()
                    .flex_none()
                    .text_color(rgb(match state {
                        2 => 0x9e631c,
                        3 => RED,
                        _ => MUTED,
                    }))
                    .child(summary),
            )
            .child(icon("next", 14., if active { ACCENT } else { 0xa5adc1 }))
            .on_click(cx.listener(move |s, _, _, cx| s.select(Some(i), cx)))
    }

    fn results(&self, cx: &mut Context<Self>) -> Div {
        let weak = cx.weak_entity();
        let list = uniform_list("results", self.results.len(), move |range, _, cx| {
            weak.update(cx, |view, cx| {
                range
                    .map(|ix| view.result_row(view.results[ix], cx))
                    .collect()
            })
            .unwrap_or_default()
        })
        .track_scroll(&self.scroll)
        .w_full()
        .flex_1()
        .min_h_0();
        col()
            .flex_1()
            .min_w_0()
            .child(
                col()
                    .gap_3()
                    .p_4()
                    .border_b_1()
                    .border_color(rgb(LINE))
                    .flex_none()
                    .child(
                        row()
                            .gap_2()
                            .child(heading().truncate().child(CATEGORIES[self.category]))
                            .child(
                                small()
                                    .text_color(rgb(ACCENT))
                                    .bg(rgb(PALE))
                                    .px_2()
                                    .rounded_md()
                                    .child(number(self.results.len())),
                            )
                            .when(self.character > 0, |d| {
                                d.child(small().child(self.characters[self.character].clone()))
                            }),
                    )
                    .child(self.filters(false, cx))
                    .when(CATEGORIES[self.category] == "Accessories", |d| {
                        d.child(self.filters(true, cx))
                    }),
            )
            .when(!self.results.is_empty(), |d| d.child(list))
            .when(self.results.is_empty(), |d| {
                d.child(
                    col()
                        .flex_1()
                        .items_center()
                        .justify_center()
                        .gap_3()
                        .child(icon("search", 31., MUTED))
                        .when_some(self.busy.clone(), |d, msg| {
                            d.child(msg).when_some(self.progress, |d, progress| {
                                d.child(
                                    div()
                                        .w(px(215.))
                                        .h(px(5.))
                                        .bg(rgb(LINE))
                                        .rounded_md()
                                        .child(
                                            div()
                                                .h_full()
                                                .w(relative(progress))
                                                .bg(rgb(ACCENT))
                                                .rounded_md(),
                                        ),
                                )
                            })
                        })
                        .when(self.busy.is_none(), |d| {
                            d.child(heading().child(if self.models.is_empty() {
                                "No models found"
                            } else {
                                "No matching models"
                            }))
                            .when(!self.models.is_empty(), |d| {
                                d.child(
                                    button("reset-empty", "Reset filters", "")
                                        .on_click(cx.listener(|s, _, _, cx| s.reset(cx))),
                                )
                            })
                        }),
                )
            })
    }

    fn filters(&self, accessories: bool, cx: &mut Context<Self>) -> Div {
        let (id, labels, selected) = if accessories {
            ("accessory", ACCESSORIES.as_slice(), self.accessory)
        } else {
            ("availability", AVAILABILITY.as_slice(), self.availability)
        };
        row()
            .gap_1()
            .flex_wrap()
            .children(labels.iter().enumerate().map(|(i, &label)| {
                row()
                    .id((id, i))
                    .h(px(28.))
                    .px(px(6.))
                    .rounded_md()
                    .text_size(px(13.))
                    .cursor_pointer()
                    .child(label)
                    .when(selected == i, |d| {
                        d.bg(rgb(if accessories { PALE } else { INK }))
                            .text_color(rgb(if accessories { ACCENT } else { WHITE }))
                    })
                    .when(selected != i, |d| {
                        d.text_color(rgb(MUTED)).hover(|s| s.bg(rgb(TINT)))
                    })
                    .on_click(cx.listener(move |s, _, _, cx| {
                        if accessories {
                            s.accessory = i;
                        } else {
                            s.availability = i;
                        }
                        s.filter(cx);
                    }))
            }))
    }

    fn enlarged_preview(&self, viewport: Size<Pixels>, cx: &mut Context<Self>) -> impl IntoElement {
        let header_height = px(64.);
        col()
            .absolute()
            .top_0()
            .left_0()
            .size_full()
            .bg(rgb(0xe9eef8))
            .id("large-preview")
            .occlude()
            .track_focus(&self.preview_focus)
            .on_key_down(cx.listener(|s, event: &KeyDownEvent, _, cx| {
                if event.keystroke.key == "escape" {
                    s.enlarged = false;
                    cx.notify();
                }
            }))
            .child(
                row()
                    .flex_none()
                    .bg(rgb(WHITE))
                    .h(header_height)
                    .px_5()
                    .gap_3()
                    .when_some(self.active, |d, i| {
                        d.child(heading().truncate().child(self.models[i].label()))
                            .child(small().truncate().child(self.models[i].code.clone()))
                    })
                    .child(div().flex_1())
                    .child(small().child(self.preview_mode.clone()))
                    .child(
                        button("close-preview", "Close", "clear").on_click(cx.listener(
                            |s, _, _, cx| {
                                s.enlarged = false;
                                cx.notify();
                            },
                        )),
                    ),
            )
            .child(
                row()
                    .id("full-image")
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .cursor_pointer()
                    .when_some(self.preview.clone(), |d, image| {
                        d.child(
                            img(image)
                                .w(viewport.width)
                                .h(viewport.height - header_height)
                                .object_fit(ObjectFit::Contain),
                        )
                    })
                    .on_click(cx.listener(|s, _, _, cx| {
                        s.enlarged = false;
                        cx.notify();
                    })),
            )
    }

    fn detail(&self, cx: &mut Context<Self>) -> Div {
        let panel = col()
            .w(px(343.))
            .flex_none()
            .border_l_1()
            .border_color(rgb(LINE))
            .bg(rgb(TINT))
            .p_4()
            .gap_3();
        let Some(i) = self.active else {
            return panel
                .items_center()
                .justify_center()
                .child(icon("cube", 38., MUTED))
                .child(small().child("Select a model to see its parts"));
        };
        let model = &self.models[i];
        let ready = model.ready();
        let all = self.checked.iter().filter(|v| **v).count() == ready;
        panel
            .child(
                col()
                    .flex_none()
                    .gap_1()
                    .child(
                        row()
                            .gap_2()
                            .child(heading().flex_1().min_w_0().truncate().child(model.label()))
                            .child(small().flex_none().child(self.preview_mode.clone())),
                    )
                    .child(small().truncate().child(model.code.clone())),
            )
            .child(
                row()
                    .id("preview")
                    .relative()
                    .flex_none()
                    .w_full()
                    .h(px(174.))
                    .rounded_lg()
                    .justify_center()
                    .bg(rgb(0xe9eef8))
                    .p_2()
                    .when_some(self.preview.clone(), |d, image| {
                        d.cursor_pointer()
                            .child(img(image).size_full())
                            .child(
                                row()
                                    .absolute()
                                    .right_2()
                                    .top_2()
                                    .p_1()
                                    .rounded_md()
                                    .bg(rgb(WHITE))
                                    .child(icon("enlarge", 16., ACCENT)),
                            )
                            .on_click(cx.listener(|s, _, window, cx| {
                                s.enlarged = true;
                                window.focus(&s.preview_focus, cx);
                                cx.notify();
                            }))
                    })
                    .when(self.preview.is_none(), |d| {
                        d.child(small().child(if self.preview_pending {
                            "Loading preview…"
                        } else if ready == 0 {
                            "No local mesh available"
                        } else {
                            "Preview unavailable"
                        }))
                    }),
            )
            .child(
                row()
                    .justify_between()
                    .flex_none()
                    .child(heading().child(format!("Mesh parts ({})", model.parts.len())))
                    .when(ready > 0, |d| {
                        d.child(
                            small()
                                .id("all-parts")
                                .cursor_pointer()
                                .text_color(rgb(ACCENT))
                                .child(if all { "Clear all" } else { "Select all" })
                                .hover(|s| s.underline())
                                .on_click(cx.listener(move |s, _, _, cx| {
                                    s.checked = s.models[i]
                                        .parts
                                        .iter()
                                        .map(|p| !all && !p.digest.is_empty())
                                        .collect();
                                    cx.notify();
                                })),
                        )
                    }),
            )
            .child(
                col()
                    .id(("parts", i))
                    .overflow_y_scroll()
                    .min_h_0()
                    .gap_1()
                    .children(model.parts.iter().enumerate().map(|(index, part)| {
                        let enabled = !part.digest.is_empty();
                        let checked = self.checked[index];
                        row()
                            .id(("part", index))
                            .flex_none()
                            .px_2()
                            .gap_2()
                            .h(px(37.))
                            .rounded_md()
                            .bg(rgb(WHITE))
                            .border_1()
                            .border_color(rgb(LINE))
                            .when(enabled, |d| {
                                d.cursor_pointer()
                                    .hover(|s| s.border_color(rgb(ACCENT)))
                                    .on_click(cx.listener(move |s, _, _, cx| {
                                        s.checked[index] = !s.checked[index];
                                        cx.notify();
                                    }))
                            })
                            .child(
                                row()
                                    .flex_none()
                                    .size(px(17.))
                                    .rounded(px(4.))
                                    .justify_center()
                                    .border_1()
                                    .border_color(rgb(if checked { ACCENT } else { 0xbac3d5 }))
                                    .when(checked, |d| {
                                        d.bg(rgb(ACCENT)).child(icon("check", 14., WHITE))
                                    })
                                    .when(!enabled, |d| d.bg(rgb(LINE))),
                            )
                            .child(div().flex_1().min_w_0().truncate().child(part.name.clone()))
                            .child(small().flex_none().child(if enabled {
                                format!("{} verts", number(part.vertices))
                            } else if part.path.is_empty() {
                                "Unavailable".into()
                            } else {
                                "External data".into()
                            }))
                    })),
            )
    }

    fn footer(&self, cx: &mut Context<Self>) -> Div {
        let selected = self.checked.iter().filter(|s| **s).count();
        let ready = self.busy.is_none() && selected > 0;
        let output = self.destination();
        let exists = output.is_dir();
        row()
            .h(px(76.))
            .px_5()
            .gap_3()
            .border_t_1()
            .border_color(rgb(LINE))
            .flex_none()
            .child(icon("folder", 22., MUTED))
            .child(
                col()
                    .gap_1()
                    .flex_1()
                    .min_w_0()
                    .child(small().child("Output folder"))
                    .child(
                        div()
                            .truncate()
                            .text_ellipsis_middle()
                            .child(output.display().to_string()),
                    ),
            )
            .child(
                button("change", "Change", "").when(self.busy.is_none(), |d| {
                    d.on_click(cx.listener(|s, _, _, cx| s.pick_directory(false, cx)))
                }),
            )
            .child(
                button("open", "Open folder", "folder")
                    .when(exists, |d| {
                        d.on_click(move |_, _, cx| cx.open_with_system(&output))
                    })
                    .when(!exists, |d| d.opacity(0.5).cursor_default()),
            )
            .child(
                row()
                    .id("extract")
                    .ml_2()
                    .gap_2()
                    .h(px(41.))
                    .w(px(190.))
                    .justify_center()
                    .rounded_lg()
                    .text_color(rgb(WHITE))
                    .font_weight(FontWeight::SEMIBOLD)
                    .when(ready, |d| {
                        d.bg(rgb(ACCENT))
                            .cursor_pointer()
                            .hover(|s| s.bg(rgb(0x3545b2)))
                            .on_click(cx.listener(|s, _, _, cx| s.extract(cx)))
                    })
                    .when(!ready, |d| d.bg(rgb(0x9ba6c5)))
                    .child(icon("extract", 18., WHITE))
                    .child(format!("Extract selected ({selected})")),
            )
    }
}

impl Render for Picker {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let source = self
            .job
            .as_ref()
            .map(|p| p.display().to_string())
            .unwrap_or_else(|| "Game files + local cache".to_owned());
        col()
            .size_full()
            .bg(rgb(WHITE))
            .text_color(rgb(INK))
            .font_family("Segoe UI")
            .text_size(px(14.))
            .line_height(px(19.))
            .child(self.toolbar(cx))
            .child(
                div()
                    .flex()
                    .flex_1()
                    .min_h_0()
                    .child(self.sidebar(cx))
                    .child(self.results(cx))
                    .child(self.detail(cx)),
            )
            .child(
                row()
                    .px_5()
                    .gap_2()
                    .min_h(px(32.))
                    .py_1()
                    .flex_none()
                    .bg(rgb(TINT))
                    .border_t_1()
                    .border_color(rgb(LINE))
                    .text_size(px(13.))
                    .text_color(rgb(MUTED))
                    .when_some(self.message.clone(), |d, (message, error)| {
                        d.text_color(rgb(if error { RED } else { GOOD }))
                            .child(div().flex_1().child(message))
                            .child(
                                row()
                                    .id("dismiss")
                                    .cursor_pointer()
                                    .child(icon("clear", 16., MUTED))
                                    .on_click(cx.listener(|s, _, _, cx| {
                                        s.message = None;
                                        cx.notify();
                                    })),
                            )
                    })
                    .when(self.message.is_none(), |d| {
                        d.child(div().flex_1().min_w_0().truncate().child(source))
                            .child(self.busy.clone().unwrap_or_else(|| self.info.clone()))
                    }),
            )
            .child(self.footer(cx))
            .when(self.enlarged, |d| {
                d.child(self.enlarged_preview(window.viewport_size(), cx))
            })
    }
}
