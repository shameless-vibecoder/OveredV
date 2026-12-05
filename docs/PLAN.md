# OveredV — Vanilla+ Roadmap & Engineering Plan

This document tracks the planned **Vanilla+** features, 60 FPS work, and self-hostable online/community infrastructure for **OveredV** (*Armored Core V* `BLUS30516` v01.03 static recompilation).

### Design Principles
- **Clean-room & zero game assets:** Every feature lives in `port/`, `scripts/`, `patches/`, or `server/` — zero copyrighted game/firmware bytes are redistributed.
- **Vanilla+ faithful:** Preserve ACV's core visual identity, balance, and feel; make PC enhancements optional and live-toggleable where possible.
- **No mandatory external dependencies:** Discord integration is strictly optional (gracefully no-ops without Discord, zero OAuth/proprietary SDKs).
- **Self-hostable & IP-private online:** Anyone can host their own OveredV server; the official community server is pre-configured as the default. Public matchmaking relays gameplay traffic through the server so player IPs are never exposed to peers.

---

## Wave 1 — Boot Flow, Welcome UX, Update Alerts & Visual Clarity (`v0.1.9-alpha`) — SHIPPED

1. **Skip Initial PSN / Offline Boot Pop-Ups (Straight to FromSoftware Logo):** **DONE** (`port/acv_welcome.{h,cpp}`, `skip_boot_nags=1` default, fresh-save & existing-save verified; automatically bypassed in Online mode).
2. **Upgraded Welcome Screen (Mouse Navigable + Version/Notes + Clickable GitHub Link):** **DONE** (`port/acv_welcome.{h,cpp}`, `port/acv_ui_mouse.{h,cpp}`, `port/acv_menu.cpp`; bottom interactive bar placed below the copyright line).
3. **Update Checker & Self-Updater:**
   - **Phase 1 (Update Alert):** **DONE** (`port/acv_updater.{h,cpp}`, async GitHub `releases/latest` check with clickable `UPDATE: vX.Y.Z` footer pill; WinHTTP on Windows, `curl` with AppImage library-path safety on Linux).
   - **Phase 2 (1-Click Updater):** Deferred follow-up — optional SHA-256 verified host binary swap preserving local `overedv_game.so/.dll`, saves, and shader cache.
4. **Visual Clarity Toggles (Live in `ESC` / `L3+R3` Overlay):** **DONE** (`port/acv_visual_clarity.{h,cpp}`, `patches/0054-rsx-draw-constant-override-hook.patch`, verified live with 6/6 AC Test Arena GPU screenshots).
   - **Scan Mode Blue Tint:** `Vanilla` / `Subtle (35%)` / `Clean (Neutral)` (`0x732df126817cf0f3`).
   - **Boost Screen Distortion:** `Vanilla` / `Reduced (35%)` / `Off` (`0x4c83462429063a85`, `0xb4a532c9274041f4`).
5. **Follow-Up Quality-of-Life Additions (Next):**
   - **Mute Audio on Window Unfocus** (`mute_unfocused=0|1`).
   - **One-Click "Copy Bug Report Summary"** button in Pre-Boot / `ESC` menu.

---

## Wave 2 — True 60 FPS Gameplay (`v0.2.0-alpha`)

`port/acv_fps.cpp` already achieves locked `59.9 FPS` flips and `59.0 Hz` `CLockSightManager` updates at ~`1.0×` real-time camera turn speed. Completing full 60 FPS support requires fixing the remaining hardcoded `1/30` (`0.03333333f` / `30.0f`) and frame-counted gameplay sites:

1. **Static + Runtime Audit of `EBOOT.elf` / `work/recomp/`:**
   - Static audit confirmed ACV uses an in-house `CollisionSystem.cpp` (no Havok) and is already 60-based (`272` `60.0f` conversions vs only 2 gameplay `1/30` sites: `func_00A984E4` @ `0x00A986F8` and static defaults table `0x01FEB4F8` in `func_00A944E8`).
   - Trace the runtime per-frame `dt` source entering `CLockSightManager::Update` and verify whether `func_00A984E4`/`func_00A944E8` fields or integer frame counters drive weapon fire-rate/reload, booster EN drain/regen, jump/gravity, recoil, projectile lifetimes, or AI timers.
2. **Automated 30 FPS vs 60 FPS A/B Telemetry Harness:**
   - Run identical scripted `PAD_FILE` inputs in AC Test Arena at 30 vs 60 FPS and measure wall-clock parity across EN drain/regen, magazine empty + reload times, jump height/hang time, FCS lock-on speed, turn speed, and mission clock.
3. **Dynamic Runtime Hooks (`port/acv_fps.cpp`):**
   - Patch verified frame-tied functions via `ppu_register_function()` so toggling 30/60 stays live and clean-room (paving the way for `90` / `120 FPS` caps on high-refresh monitors).

---

## Wave 3 — Self-Hostable Relay-First Online, Live Tactical Map & Optional Discord (`v0.1.10-alpha`) — LIVE VERIFIED

1. **Self-Hostable Server Stack (`server/`):** **DONE** — pure-Go stdlib `overedv-server` (`psnr` wire-compatible TCP + UDP + TCP stream relay, atomic JSON leaderboards, per-IP rate limiter, embedded Natural Earth 110m Halo 3-style Live Tactical Map web UI, optional Python stdlib Discord publisher, Docker Compose + Caddy + systemd ops; 18 Go race tests + fuzz seeds passing). Deployed live at `v.overed.link:36100` / `https://overed.link/` as the pre-configured community default while keeping full custom/self-hosted support.
2. **Forced-Relay Privacy Mode (`psnr` + `np_psnr.c` + `sysNet.c`):** **DONE** (`patches/0055-psnr-forced-relay-route-flag.patch`, `-relay-only=true` default, RFC 2544 `198.18.x.x` synthetic peer endpoints + `ROUTE` flags `0x03` before `ROOM_JOINED`/`MEMBER_JOINED` + relay routing ahead of `sys_net` LAN checks; zero peer IP exposure).
3. **Halo 3-Style Live Pilot Tactical Map:** **DONE** (`server/internal/psnr/http.go`, `server/web/index.html`, `server/scripts/build_geoip_csv.py`, `port/acv_tactical_map.{h,cpp}`, Natural Earth 110m vector world radar in both web UI and Pre-Boot `Online` tab; 2° coarse ~220 km RAM-only GeoIP lookup with zero IP logs and live ACV `0xD0000000` in-match detection).
4. **100% Optional Discord Integration:** **CORE IPC + BOT DONE** (`port/acv_discord.{h,cpp}`, `server/discord-bot/bot.py`, zero SDKs/OAuth, silent no-op when Discord is absent or disabled). Rich per-scene telemetry hooks & `ACTIVITY_JOIN` deep-links ready to expand once an optional Discord Application ID is registered.
5. **2-Device Multiplayer Live Verification (PC + Steam Deck):** **VERIFIED** — live room creation, search, join, forced-relay UDP gameplay sync, sortie launch/completion, and clean room teardown verified across PC + Steam Deck through `v.overed.link:36100`. Multi-player stress testing and optional reserved-handle/account sign-in remain next.

---

## Wave 4 — Extended PC & Community Vanilla+ QoL

- **Native 16:10 (Steam Deck `1280×800`) & Ultrawide (`21:9` / `32:9`) Hor+ Support** (no stretched HUD) + **Custom FOV Slider**.
- **Full Keybind Remapping UI** in Pre-Boot Launcher + modern AC6-style preset + separate Combat vs Sniper/Zoom sensitivity sliders.
- **Native Gyro Aim** on Steam Deck & DualSense (via SDL2 IMU sensors).
- **Shadow Map Resolution Multiplier & LOD / Draw-Distance Bias** + subtle first-run shader-compile toast.
- **In-Launcher Save Profile Tools:** One-click **"Create PvP-Ready Profile"** (`acv_save_edit.py --mp-ready`) directly in the Save Profiles tab + **AC Schematic & 128-Layer Emblem Share Codes** (import/export directly from `GPROG.DAT`).
