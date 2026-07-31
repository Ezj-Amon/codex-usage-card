# Design QA — Codex Usage Card V3

## Evidence

- Source visual truth: `reference\codex-usage-card-reference.png`
- Implementation screenshot: `captures\rendered-card-v3-final.png`
- Combined comparison: `captures\comparison-v3.png`
- State: current Plus account, freshly loaded CLI data, 80% uniform opacity, expanded card.
- Source image: 714 × 850 px; source card crop: 620 × 850 px.
- Implementation image: 644 × 883 px; inner card crop: 632 × 869 px.
- Normalization: both card regions resized to 620 × 850 px at equivalent expanded state.

## Findings

- Fonts and typography: Segoe UI reproduces the reference hierarchy. Headings, values and muted labels remain readable at 80% opacity; no wrapping or clipping was observed.
- Spacing and layout rhythm: header, two quota rows, divider, reset section, metrics, chart and footer align closely with the reference. The card keeps a fixed 420 × 576 DIP information frame.
- Colors and tokens: warm off-white surface, cyan progress/chart color, dark primary text and warm gray secondary text match the source direction. Opacity is identical across idle, hover, drag and menu states.
- Image and icon fidelity: the source contains no raster product assets. The tray icon uses the Windows Segoe Fluent Icons `Code` glyph (`E943`) on the application accent color; the clock uses the system icon font.
- Copy and content: Spark and estimated-cost sections are retained. Current-account values intentionally differ from the frozen reference. Missing Spark/reset data is labelled unavailable rather than invented.

## Comparison history

- Iteration 1 — P1: V2 collapsed into a short card and removed Spark/cost sections. Fixed by restoring the complete reference hierarchy and fixed-height frame.
- Iteration 1 — P1: hover changed background opacity. Fixed by using one persisted alpha value in every interaction state.
- Iteration 1 — P1: scaling repeatedly recreated the full GDI+ scene and visibly stalled. Fixed with cached-frame scaling and removal of per-render working-set trimming.
- Iteration 2 — P2: automated capture displayed the dock handle. Fixed by forcing the expanded, undocked capture state.
- Post-fix evidence: `captures\comparison-v3.png`; no actionable P0/P1/P2 mismatch remains.

Focused-region comparison was not required after normalization because all text, bars, dividers, chart marks and footer copy are legible in the full-height combined image.

## Interaction evidence

- Right-edge expand/collapse produced multiple distinct intermediate positions rather than a single jump.
- Scale transition uses six cached intermediate frames and completed in approximately 0.07–0.36 seconds across repeated runs.
- Window moves no longer reassert z-order on every frame, and dragging no longer triggers opacity redraws.

## Follow-up polish

- P3: when the account begins returning a Spark quota, verify its server label maps to `Codex Spark Weekly` without truncation.

final result: passed
