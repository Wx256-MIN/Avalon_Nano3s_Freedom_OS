# Avalon Nano 3S Freedom OS — OLED Bento UI Redesign Specification

**Date:** 2026-12-30  
**Target Firmware:** `Avalon Nano 3S · Freedom OS v0.5` (`cg_miner` embedded Mongoose HTTP server)  
**Design Intelligence Source:** `ui-ux-pro-max` (`dark-mode-oled` + `bento-box-grid` + accessible UX/chart guidelines)

---

## 1. Intent & Why

Unify and completely replace the Avalon Nano 3S Web UI under one cohesive **OLED Bento Command Deck** design system. Today the web interface is fragmented between a 6-tab dark-amber sidebar console (`dashboard.html` + `docs/preview.html`) and untouched stock white Canaan pages (`login.html`, `cgpools.html`). Rebuilding all four surfaces together delivers:

1. **Cohesive first-to-last impression:** QR login (`login.html`), standalone CGI pool config (`cgpools.html`), live miner console (`dashboard.html`), and interactive demo (`docs/preview.html`) share identical tokens, typography, card geometry, and controls.
2. **Faster operator workflow:** Collapsing 6 sidebar tabs into a clean top command header with **3 purpose-built workspaces** (`Command Deck`, `Silicon & Tuning`, `Hardware & Pools`) keeps related telemetry and controls together without excess tab hopping.
3. **OLED clarity + strict a11y:** True deep black (`#000000` / `#080B12`) canvas paired with `#111622` modular bento surfaces, electric cyan (`#06B6D4`), Bitcoin gold (`#F59E0B`), and emerald (`#10B981`) status accents while preserving high readability in both dark and optional daylight modes.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- Completely redesign all four HTML entrypoints:
  - `cg_miner/web/html/dashboard.html`
  - `cg_miner/web/html/login.html`
  - `cg_miner/web/html/cgpools.html`
  - `docs/preview.html`
- Maintain 100% compatibility with all existing REST (`/api/status`, `/api/telemetry`, `/metrics`, `/api/profile`, `/api/dualpool`, `/api/led`, `/api/display`, `/api/fan`, `/api/vf`, `/api/pools`, `/api/sound`) and legacy CGI (`get_auth.cgi`, `is_login.cgi`, `get_dashboard.cgi`, `cgpools.cgi`, `dashboard.cgi`, `logout.cgi`, `reboot.cgi`) endpoints in `cg_miner/web/http/http.c` and `cg_miner/web/cgi/cgi.c`.
- Meet UI/UX Pro Max quality standards:
  - Vector SVG icons only (no emoji structural icons; `aria-hidden="true"` when decorative beside text).
  - Visible `2px` `:focus-visible` keyboard focus indicators on every control and modal button.
  - Native `<button aria-pressed>` / `<button aria-current="page">` semantics.
  - `>= 4.5:1` text contrast in both OLED Dark and Daylight Slate modes.
  - Full `@media (prefers-reduced-motion: reduce)` support and `>= 44px` mobile touch targets below `768px`.

### Non-Goals
- Modifying C backend mining, V/F, fan, LED, LCD, watchdog, or HTTP routing code in `freedom_ext.c`, `http.c`, or `cgi.c`.
- Introducing external runtime build pipelines (React/Vite/Tailwind) or external CDN runtime scripts/fonts.

### Anti-Goals
- Exceeding Mongoose's fixed `MAX_BUF_LEN` (`320 * 1024 = 327,680` bytes) response buffer in `http.c` (each HTML file must remain comfortably under `100 KB`).
- Relying on external internet access (`fonts.googleapis.com` links must be removed from `login.html` and `cgpools.html` so air-gapped LAN miners render instantaneously).
- Generic AI purple/pink gradients or muted low-contrast text below WCAG AA contrast ratios.

---

## 3. Architectural Approach Considered & Chosen

Three approaches derived from `ui-ux-pro-max` were evaluated:
1. **OLED Bento Command Deck *(Selected)*:** Deep OLED black base, elevated modular bento tiles (`16px` radius, `1px` crisp slate border), cyan + Bitcoin gold telemetry accents, top command bar + 3 workspaces. Chosen for highest usability, strongest visual contrast against the prior amber sidebar UI, and clean responsive stacking.
2. **Precision Swiss Engineering Deck:** Light-first architectural grid with `0–4px` corners and monochrome contrast. Rejected as too sterile/austere for dedicated mining hardware monitoring.
3. **Cyber HUD / Sci-Fi FUI:** Chamfered sci-fi frames, wireframe brackets, and scanline overlays. Rejected due to higher visual noise and contrast risk on dense controls.

---

## 4. Visual Design Tokens (Shared Across All 4 Pages)

### Color Palette (`:root` = OLED Dark Default, `:root[data-theme="light"]` = Daylight Slate)
All text/numeric tokens guarantee `>= 4.5:1` WCAG AA contrast against every background/card/well surface; graphic-only tokens (`--cyan`, `--gold`, `--green`, `--red`) stay vivid (`>= 3:1` non-text contrast) for chart strokes, LED indicators, and gauge arcs while text readouts use semantic `-text` variables.

- **Dark (OLED Default):**
  - `--bg`: `#000000` (outer canvas)
  - `--bg-elev`: `#080B12` (subtle radial wash behind shell)
  - `--card`: `#10141E` (primary bento tile)
  - `--card-2`: `#161B28` (interactive / raised card)
  - `--well`: `#07090F` (recessed chart/table/slider track well)
  - `--line`: `#1E2638` | `--line-2`: `#2D3850`
  - `--fg`: `#F8FAFC` | `--muted`: `#94A3B8` | `--dim`: `#8B9BB4` (`>= 6.1:1` on all dark surfaces)
  - `--cyan`: `#06B6D4` (`--cyan-text`: `#22D3EE`, `--cyan-soft`: `rgba(6, 182, 212, 0.14)`) — primary brand, active workspace, streaming chart trace
  - `--gold`: `#F59E0B` (`--gold-text`: `#F59E0B`, `--gold-soft`: `rgba(245, 158, 11, 0.14)`) — Bitcoin/Diff metrics, primary submit CTAs
  - `--green`: `#10B981` (`--green-text`: `#34D399`) | `--warn`: `#EAB308` (`--warn-text`: `#EAB308`) | `--red`: `#EF4444` (`--red-text`: `#F87171`)
- **Light (`[data-theme="light"]`, persisted via `localStorage`):**
  - `--bg`: `#F1F5F9` | `--card`: `#FFFFFF` | `--card-2`: `#F8FAFC` | `--well`: `#E2E8F0`
  - `--line`: `#CBD5E1` | `--line-2`: `#94A3B8`
  - `--fg`: `#0F172A` | `--muted`: `#475569` | `--dim`: `#475569` (`>= 6.15:1` across `--well`/`--card`)
  - `--cyan`: `#0284C7` (`--cyan-text`: `#0369A1`, `>= 4.81:1` on `--well`)
  - `--gold`: `#D97706` (`--gold-text`: `#92400E`, `>= 5.75:1` on `--well`)
  - `--green`: `#059669` (`--green-text`: `#065F46`, `>= 6.23:1` on `--well`)
  - `--warn`: `#CA8A04` (`--warn-text`: `#854D0E`, `>= 5.56:1` on `--well`)
  - `--red`: `#DC2626` (`--red-text`: `#991B1B`, `>= 6.74:1` on `--well`)

### Typography & Geometry (Zero Network Dependencies)
- `--sans`: `"Inter", -apple-system, BlinkMacSystemFont, "Segoe UI", system-ui, sans-serif`
- `--mono`: `"JetBrains Mono", "Cascadia Code", "SF Mono", Consolas, ui-monospace, monospace` (all numeric values use `font-variant-numeric: tabular-nums`)
- Radius scale: `16px` bento cards, `10px` inner wells/buttons, `999px` status pills & segmented switcher.
- Responsive breakpoints: `> 1080px` (12-column bento grid), `768px–1080px` (6-column balanced bento), `< 768px` (single column, wrapping header dock, `44px` minimum touch targets, table card-reflow).

---

## 5. Page-by-Page Functional & Layout Design

### A. `cg_miner/web/html/dashboard.html`

#### Sticky Top Command Header
- **Left:** Custom SVG chip emblem + title `Avalon Nano 3S` + firmware pill (`Freedom OS v0.5`).
- **Center (Segmented Workspace Switcher, `role="tablist"` / keyboard `1–3`):**
  1. `Command Deck` (`1`) — default view
  2. `Silicon & Tuning` (`2`)
  3. `Hardware & Pools` (`3`)
- **Right Telemetry & Actions:**
  - Live Stratum pill (`mining` green dot / `offline` red dot + shortened host)
  - Best Diff chip (`Best: <best_diff_fmt>` in Bitcoin gold)
  - Watchdog health & Uptime chip (`WDT: HEALTHY · 4h 12m`)
  - Icon/compact buttons: `Theme` toggle (`localStorage`), `Reboot` (opens `<dialog>` confirmation modal submitting `rebootform` -> `reboot.cgi`), `Logout` (submits `logoutform` -> `logout.cgi`).

#### Workspace 1: Command Deck (12-col Asymmetric Bento)
1. **Live Hashrate & Performance Bento (`span 7`):**
   - Header: Large tabular `TH/s` hero readout, live `J/TH` & `Pareto Best` comparison badge, plus **Pause/Resume Stream** button (UI Pro Max chart a11y requirement for `>= 1 Hz` streaming charts).
   - Canvas Area Chart (`hashChart`, 60-sample window, hover crosshair + touch inspection displaying exact `T-xx · X.XX TH/s`, cyan stroke + 18% gradient fill, high-contrast axes).
   - 5-Tile Bento Stat Footer inside the card:
     - `Accepted Shares` (green)
     - `Rejected / HW Err`
     - `Best Diff (Round)` (Bitcoin gold highlight + tooltip `"Resets automatically when miner finds a block"`)
     - `Stratum Ping` (`ms`)
     - `Blocks Found` (count + `last_block_diff_fmt` badge when `> 0`)
2. **Power & Thermal Telemetry Bento (`span 5`):**
   - Dual SVG semicircle gauges side-by-side:
     - `Wall Power` (`W` / `mV · PD 141W` limit indicator; color shifts emerald -> gold -> red)
     - `Max Die Temp` (`°C` + animated/reduced-motion-aware fan blade icon + `Fan % · RPM`)
   - Active Profile & Autotune status strip (`profile.toUpperCase()`, `frequency_mhz`, `autotune.reason`).
   - Interactive `12-ASIC Thermal Mini-Strip` (`Inlet / Outlet °C` + 12 color-coded temp pills; clicking switches straight to `Silicon & Tuning`).
3. **Active Stratum Pools Summary Bento (`span 12`):**
   - Clean accessible table (`scope="col"`, `scope="row"`, mobile `data-lbl` stacked cards) displaying Slots `P1–P3`, status dot + uppercase state, endpoint URL, worker, accepted/rejected counts, active multiplexer mode badge (`SPLIT xx/yy` or `FAILOVER`), and `"Manage Pools"` button switching to `Hardware & Pools`.

#### Workspace 2: Silicon & Tuning (12-col Bento)
1. **Operating Profiles Bento (`span 12`):**
   - 8 interactive `<button aria-pressed>` tiles in 4×2 desktop / 2×4 mobile grid:
     `Low (68W)`, `Medium (100W)`, `High (140W)`, `Pareto Auto`, `Quiet Cap (65W)`, `Efficient (95W)`, `Balanced (112W)`, `MaxHash (140W)`.
   - Shows `POST /api/profile?name=...` active selection ring + `ACTIVE`/`THROTTLED` status badge and autotune reason.
2. **Direct Silicon V/F Bench Bento (`span 6`):**
   - Core Voltage slider (`3200–4000 mV`, step `10`) + `-10`/`+10` buttons.
   - PLL Frequency slider (`300–1195 MHz`, step `5`) + `-10`/`+10` buttons.
   - Live Pareto best hint + `Apply Custom V/F` (`POST /api/vf?mv=...&mhz=...`) + `Return to Pareto` (`POST /api/profile?name=pareto`).
3. **Cooling Fan Override Bento (`span 6`):**
   - Badge (`AUTO PID` vs `FIXED xx%`), thermal safety notice (`>= 83°C die / >= 86°C out -> 100%`), PWM slider (`15–100%`), `Lock Fixed Duty` (`POST /api/fan?pct=...`) & `Enable Auto PID` (`POST /api/fan?pct=-1`).
4. **A3197S 12-ASIC Hashboard PCB Map (`span 12`):**
   - Dual-bank dark silicon board visualizer (`Bank A: Die 01–06`, `Bank B: Die 07–12`) with per-chip die temperature badge, status indicator, frequency (`MHz`), thermal progress bar, and overall `Inlet / Outlet °C` badge.

#### Workspace 3: Hardware & Pools (12-col Bento)
1. **Pool Multiplexer & 3-Slot Live Editor Bento (`span 6`):**
   - Enable Split checkbox (`dp-en`), `Split Hashrate` vs `Failover Backup` segmented control (`aria-pressed`), `5–95%` Pool 1/Pool 2 share slider, `Apply Strategy` (`POST /api/dualpool`).
   - Quick Pool Preset dropdown (`IxTech`, `Public Pool Solo`, `CKPool Solo`, `OCEAN`, `Braiins`, `F2Pool`).
   - 3-Slot Live Pool Form (`u0/w0/p0`..`u2/w2/p2`) with password show/hide toggle and inline validation message + `Save & Switch Pools Live` (`POST /api/pools`, hot reload without reboot).
2. **WS2812 9-Pixel LED & Piezo Buzzer Bento (`span 6`):**
   - LED Enabled toggle + live 9-pixel animated chassis strip preview.
   - 9 mode `<button aria-pressed>` chips (`breathe`, `share_pulse`, `cylon`, `static`, `rainbow`, `status_sync`, `christmas`, `halloween`, `off`).
   - Color swatches (`#06B6D4`, `#F59E0B`, `#10B981`, `#EF4444`, `#F8FAFC`), native `<input type="color">`, hex input, brightness slider (`0–100%`), `Apply LED Settings` (`POST /api/led`).
   - Piezo Buzzer sub-panel: `Mute`, `Share chime`, `Block fanfare` switches (`POST /api/sound?muted=...&on_share=...&on_block=...`) + tune test buttons (`Chime`, `High Diff`, `Block Fanfare`, `Stop`).
3. **ST7789 240×240 LCD Digital Twin Bento (`span 6`):**
   - Display Enabled toggle, 4 screen selector buttons (`Telemetry`, `BTC Clock`, `Pools`, `Access QR`), Backlight slider (`0–100%`), Auto-Rotate checkbox, realistic machined dark bezel around `240×240` `<canvas>` live preview reflecting OLED Bento / live telemetry, `Apply Display Settings` (`POST /api/display`).
4. **REST & Prometheus API Inspector Bento (`span 6`):**
   - Clean 2-column endpoint reference table (`GET /api/status`, `GET /metrics`, and all `POST /api/*`).
   - Live `/api/status` JSON preformatted code well with `Copy JSON` button (`navigator.clipboard` + fallback).

---

### B. `cg_miner/web/html/login.html`
- Matches the OLED Bento visual system cleanly (`#000000` background, centered `440px` bento card `#10141E` with `1px solid #1E2638`, custom Avalon SVG emblem, `"Avalon Nano 3S · Freedom OS v0.5"` badge, theme toggle button, recessed `#07090F` QR container with crisp white inner frame so phone cameras scan reliably + live `"Waiting for Avalon Family App scan..."` status line).
- Preserves **100% of existing CGI logic**: `<script src="./qrcode.min.js"></script>`, `get_auth.cgi`, `is_login.cgi`, `getAuthCallback`, `getCookieCallback`, `setCookie("auth", ...)`, `clearCookie("auth")`, and `dashform` POST to `dashboard.cgi`. Removes the external Google Fonts stylesheet.

---

### C. `cg_miner/web/html/cgpools.html`
- Matches the OLED Bento visual system cleanly (top command bar showing Device name + Online/Idle badge + Last Reload timestamp + `Dashboard` & `Log Out` buttons, 12-col bento layout with 3 crisp Pool Bento Cards `#1–#3` on the left and a sticky Actions / Validation summary card on the right).
- Replaces raw `window.alert()` validation with an accessible **inline error summary banner (`role="alert"`) + field highlights** while preserving **100% of existing CGI contracts**: `get_dashboard.cgi`, `dashboardCallback`, `cgpoolform` (`pool1..3`, `worker1..3`, `passwd1..3`) POST to `cgpools.cgi`, `dashboardform` (`dashboard.cgi`), `logoutform` (`logout.cgi`), and all validation rules (all fields required, `stratum+tcp://` prefix, no `,`). Removes the external Google Fonts stylesheet.

---

### D. `docs/preview.html`
- Exact visual & interactive twin of the new `dashboard.html` so anyone opening `docs/preview.html` locally or on GitHub Pages sees the real redesigned UI.
- Includes a subtle `"SIMULATED PREVIEW"` pill in the top bar plus interactive demo controls (e.g. a `"Simulate Block Found"` test action that increments `found_blocks` and resets round `Best Diff` back to `0`, live 2s telemetry oscillation, working profile/V-F/fan/LED/LCD/dual-pool controls that update local preview state cleanly).

---

## 6. Builder / Swarm Decisions Left to Execution
- Exact SVG path coordinates for the custom geometric icons (must maintain consistent `1.8` stroke weight across all icons).
- LED animation timer interval & `prefers-reduced-motion` static fallback frame.
- Playwright/browser verification across `1440×900` desktop + `375×812` mobile, both Dark OLED and Light modes, verifying `dashboard.html`, `login.html`, `cgpools.html`, and `docs/preview.html` render cleanly with zero console errors.
