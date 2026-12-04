# Lobby black screen: read-only source analysis

References below use `D` = `ps3recomp/libs/video/rsx_d3d12_backend.c`,
`G` = `ps3recomp/libs/video/cellGcmSys.c`; numbers are current source lines.
No game, build, or diagnostic was executed for this analysis.

The reported 59.94 FPS / 377 draws does not prove 377 visible GPU draws or 60 successful presents.
It does imply continuing nonempty `render_frame` batches if the title is updating live
(D:12652, D:13160–13176). A permanently unsubmitted offscreen batch alone cannot explain that.
The most useful next check is the final display-producing operation and actual submission path.

1. Present paths and execution gates

| Entry / caller | Batch execution and display decision |
| --- | --- |
| `d3d12_present` (backend callback installed D:16142) | Empty batch or any non-clear `rt_off==0` record calls `render_frame` when initialized; otherwise `flip_without_display`. Ignores `buffer_id`; does not test composite/guest-FB overrides (D:13289–13316). |
| `d3d12_fifo_flip` | Enabled by `RSX_PRESENT_AT_FLIP` (default 1), initialized backend; requires non-clear `rt_off==0`. Otherwise accumulates/overflow-flushes. Successful render increments `s_clear_presents`, disabling ticker fallback (D:13404–13438). |
| `d3d12_clear` → `d3d12_clear_display` | Offscreen clears become ordered records, not boundaries. Display clear updates clear colour, then may submit the previous batch (D:13356–13389, D:13441–13443). |
| Display-clear submission gates | While FIFO flips are active, fewer than three outside-stream requests suppress clear submission. Requires an existing non-clear display draw; flip-count/small-batch/stale-max heuristics and `RSX_ACCUM_FRAME` can defer it. On submission calls `render_frame`, increments `s_clear_presents` (D:13450–13559). |
| `flip_without_display` | Keeps offscreen-only work until draw table / VP vertices / fixed VB is full; then calls `render_frame` with `s_present_this_frame=0`, restoring 1 afterward (D:13271–13286). |
| `rsx_d3d12_backend_present` (ticker fallback) | Returns immediately once `s_clear_presents>0`. Otherwise `has_display` means non-clear `rt_off==0`, or empty batch before first content; presence of `GCM_GUEST_FB` or nonzero `s_composite_src` forces it. Executes any nonempty batch regardless of `has_display`, but sets `s_present_this_frame=has_display` (D:16555–16642). |

These are all five direct `render_frame` call sites (D:13285, D:13313, D:13431,
D:13552, D:16640). FIFO words invoke the hook after updating flip state
(G:1972–1982); backend initialization installs `d3d12_fifo_flip` (D:16090).

There are only two calls to actual `swap_present`: render-frame presentation
(D:13148–13149), and overlay idle/repaint of a held image (D:16404–16478).
The latter copies existing content and invokes the overlay; it executes no guest batch.
`swap_present` calls swap-chain `Present`; `RSX_VSYNC`, tearing support, and
`game_frame` select its interval, not the guest flip mode (D:2347–2363).
Render-frame presentation also requires `s_present_this_frame`, `knob_present()`,
and an unlocked session; drawing can execute without Present (D:13148).
There is no separate `rc` presentation API in these two files: `rc` at D:9085
is a scissor rectangle. If “rc present” means the registered renderer callback,
that is `d3d12_present` above (D:16142).

Executing a batch still does not guarantee content: every render starts by clearing
the host target (D:11931); legacy and VP passes require their respective ready flags
(D:11944, D:12055), and the VP loop skips non-VP records (D:12150).
Offscreen records bind pooled targets, not the host display (D:12235–12262).
After draws, `guest_fb_present` then `composite_present` may overwrite the display
(D:12863–12864). Guest-FB uploads configured guest RAM; GPU-rendered surfaces need
GPU copying because guest RAM can still contain zeros (D:9685–9701, D:9765–9795).
Composite consumes its pending source, finds the pooled RT (or last drawn RT for
source 2), and only supports RGBA8, bounded by source/host dimensions (D:9708–9762).
These helpers supply pixels; their names do not represent additional swap-chain presents.

2. Display identity, final copies, and flip mode

`SetDisplayBuffer` stores registered offsets and forwards them to live/draw engines
(G:2663–2689); `cellGcmOffsetIsDisplay` checks exact raw offset equality across all
registered buffers (G:2696–2703), not just the currently flipped buffer.
`current_rt_off` selects B only for `color_target==2`, otherwise A; MRT B/C/D
are recorded separately. Registered primary offset maps to sentinel zero
(D:8199–8214, D:8230). No “first RT becomes display” rule exists here.
Missing state returns zero, and literal raw surface offset zero also returns zero;
`RT_DISPLAY_BY_SIZE` optionally maps a single target of display dimensions to zero
(D:8206, D:8243–8256). `RTT_PASS` can diagnostically retarget records (D:11495–11508).
The normal VP recording paths snapshot this mapping (D:15466, D:15592, D:15811).

An offscreen scene followed by a fullscreen fragment-program draw into exactly
0x320100 or 0x6A4100 should produce a non-clear `rt_off==0` record and pass the gates.
All-offscreen records are plausible if that final draw is missing, dropped, targets
an unregistered offset, or uses a display attachment outside the selected primary.
A transfer/blit into display memory creates no such draw record: NV3089 has guest
CPU-copy handling and separate live/draw-engine coherence paths (G:1018–1184).
Despite D:9701's comment, current `cellGcmSys.c` has no `GCM_COMPOSITE_RT` hook or
call to `rsx_d3d12_composite_from_offscreen`; setting that variable alone cannot wire it up.
Do not classify every 1280x720 RT as display: the known scene RT has that size too.

`SetFlipMode(2)` only assigns `s_flip_mode` (G:698–702); this file never reads it
to choose rendering, vsync, or FIFO handling. There is no special mode-2 present.
Vblank/flip ticks mark pending notifications; pumping completes flip status and
dispatches handlers, without rendering (G:790–810, G:824–847, G:859–875).
Immediate `cellGcmSetFlip` delegates to immediate `SetFlipCommand`, setting current
buffer/pending/request count; queued markers defer those changes until FIFO consumption
(G:2771–2798, G:2800–2807, G:2883–2886, G:1973–1982).

3. Counters and the absent capture

`s_dbg_last_draws` snapshots batch record count, including clears, before resetting
`draw_count`; it is neither successful GPU draw count nor current queued count (D:12652–12657).
Title FPS uses independent `s_tframes` incremented for every `render_frame`, even
offscreen-only or suppressed presents; both title counters reset per title update
(D:13160–13176, D:13214). `s_d3d.frame_count` instead increments per render and is
reset by `d3d12_present`'s one-second FPS block (D:13318–13324).
Thus high RSX_CAP thresholds can fail on that path; FIFO/clear paths do not perform
that reset. Default/zero RSX_CAP start becomes 200 (D:13098–13107).
The file trigger caches its environment pointer once, tests only every 32nd call,
requires a nonempty snapshot, and silently ignores `fopen` failure (D:13115–13128).
An empty batch makes the snapshot zero. Unsubmitted batches never reach this block.
But a continuously updating 377-draw title and this trigger share the same function,
with the trigger earlier: persistent unreachability/zero alone is inconsistent with
that observation. Check matching executable, launch-time variable, path visibility,
and whether the every-32nd sample coincides with empty batches before blaming gating.
PRESENTGATE silence is expected after framed presents, or after its capped quota;
its “SKIPPED” text is stale for offscreen batches (D:16568, D:16596, D:16627–16640).
The 300-flip warning only counts calls with initialized, nonempty batches; display
submissions reset it, and ticker-only activity never increments it (D:13273–13312).

4. Minimal proposed diagnostic and likely repair (not implemented)

Use a monotonic one-second reporter at present-entry gates, before early returns:
count callback/FIFO/clear/ticker/overflow/repaint entries, actual render calls and
swap presents; report queued records, clear/VP/non-VP counts, `s_clear_presents`,
`s_present_this_frame`, composite source and guest-FB configuration.
Accumulate raw selected colour offsets plus normalized `rt_off` histograms when
recording draws; count bindings/draws to both registered display offsets including MRT.
Log final blit source/destination/geometry and display match at G:1018, not every command.
This covers suppressed gates and distinguishes missing final draws from shader failure.
Use a lifetime serial such as `s_rf_serial` (D:11319) for captures, independent of FPS resets.
Leading hypothesis: missing/broken final scene-to-display composition, not mode 2.
If confirmed as a 2D transfer, preserve ordering, execute offscreen work, then copy/resolve
the actual GPU source into the selected display and allow that completion through every
relevant present gate; guest-RAM upload alone cannot recover GPU-only pixels.
If a valid display draw exists, inspect its shader, sampled RT, masks and viewport first.
Logs corroborate buffers and 0xA30000 tile (both runs:293–303); mode 2 already appears
at boot (both:300–301), so it is not unique to lobby. Later resyncs exist
(025327:1482137–1482142; 013643:1460545–1460554); they do not prove lobby composition loss.
