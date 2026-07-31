# Verification — V3

## Build and data

- `pwsh -NoProfile -File .\build.ps1 -SkipBootstrap` passes all native core tests and builds the x64 release.
- Tests cover JSON failures, percentage clipping, ISO-8601 timestamps, K/M/B and money formatting, chart normalization, account/rate-limit/session parsing and GPT-5.6 cost estimation.
- Live capture loaded the current account's Plus plan, weekly quota and Credits through `codex app-server`.
- Recent session aggregation produced current 30-day token totals, daily chart values, estimated cost and dominant model without reading authentication files.
- Spark and reset sections remain visible when unavailable and never receive fabricated percentages/counts.

## Visual and interaction

- Full reference comparison: `captures\comparison-v3.png`.
- Uniform 80% opacity was verified in code for idle, hover, dragging and menu states.
- Automated left, right and top dock tests observed 13–16 intermediate positions for collapse, expand and mid-animation reversal; the maximum observed frame gap was 35.3 ms.
- The dock handle is composited onto the cached card frame, so expanding and collapsing do not trigger a full GDI+ redraw.
- Card-menu Escape dismissal and tray-menu outside-click dismissal both complete without executing a command.
- Cached scale transition completed in approximately 0.07–0.36 seconds in repeated native message tests, compared with about 5.6 seconds before caching.
- Tray icon now uses the Windows Fluent `Code` glyph rather than the generic information icon.

## Performance

- EXE size: approximately 0.44 MB.
- 10-sample release run after five-second warm-up: working-set median 22.91 MB, private-bytes median 5.41 MB, average CPU 0.152%.
- Results remain under the 25 MB memory and 0.2% idle CPU targets.
- CLI helper remains short-lived with an eight-second timeout. Session discovery is bounded to 256 recent files and reads at most the last 8 MB of each file during the five-minute account refresh.
