# Avalon Nano 3S OLED Bento UI Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or Swarm worker coordination task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Rebuild all four Avalon Nano 3S web surfaces (`dashboard.html`, `login.html`, `cgpools.html`, `docs/preview.html`) using the approved OLED Bento Command Deck design, package them into `Avalon_Nano3s_Freedom_Official_v0.5.kdimg`, update README previews, and publish to GitHub.

**Architecture:** Zero-dependency vanilla HTML/CSS/JS pages sharing one WCAG AA–verified OLED Bento CSS token system (`--bg: #000000`, `--card: #10141E`, `--cyan: #06B6D4`, `--gold: #F59E0B`, `--green: #10B981`, plus `[data-theme="light"]` persisted in `localStorage`). All C backend endpoints in `http.c` and `cgi.c` stay unchanged; `scripts/package_freedom_official.sh` is extended to bundle `login.html` and `cgpools.html` alongside `dashboard.html` inside `app.ubi`.

**Tech Stack:** Vanilla HTML5, CSS Grid + Custom Properties, Canvas 2D (`hashChart`, `lcdCanvas`), Mongoose HTTP REST (`/api/*`) + legacy CGI (`.cgi`), WSL Xuantie-900 / `mk_kdimg.py`, GitHub CLI (`gh`).

**Spec:** [2026-12-30-oled-bento-ui-design.md](../specs/2026-12-30-oled-bento-ui-design.md)

## Global Constraints
- Every served HTML file must fit well under Mongoose `MAX_BUF_LEN` (`327,680` bytes in `cg_miner/web/http/http.c`), target `< 100 KB`.
- Zero external CDN links (`fonts.googleapis.com` removed from `login.html` and `cgpools.html`) so offline LAN setups render immediately.
- Strict WCAG AA (`>= 4.5:1`) contrast across dark (`#000000`/`#10141E`/`#161B28`/`#07090F`) and light (`#F1F5F9`/`#FFFFFF`/`#E2E8F0`) surfaces using semantic `--*-text` variables.
- Custom geometric inline SVGs only (`stroke-width="1.8"`), `aria-hidden="true"` when beside visible text, `:focus-visible` `2px` outlines, `>= 44px` tap targets at `< 768px`, non-sticky mobile header (`@media (max-width:768px)`), and `@media (prefers-reduced-motion: reduce)`.
- Preserve LF line endings (`*.html`, `*.sh`) per `.gitattributes`.

## Review Focus
1. Legacy CGI compatibility: `login.html` must still use `AJAX()`, `get_auth.cgi`, `is_login.cgi`, `getAuthCallback`, `getCookieCallback`, `setCookie`/`clearCookie`, `./qrcode.min.js`, `dashform`, and `loginform`.
2. Legacy `cgpools.html` form contract: must still post `pool1..3`, `worker1..3`, `passwd1..3` to `cgpools.cgi`, poll `get_dashboard.cgi` (`dashboardCallback`), and validate non-empty, `stratum+tcp://`, and no `,`.
3. `dashboard.html` live polling hydration: slider/input values must hydrate once on initial `/api/status` response without overwriting active user edits or pool inputs on every 2s poll.
4. Chart & LCD resize/theme redraw: switching tabs or toggling Light/Dark theme must cleanly redraw Canvas `hashChart` and `lcdCanvas` (`clientWidth > 0`) without clipping or console errors.
5. Firmware packaging: `scripts/package_freedom_official.sh` must copy all three updated HTML files (`dashboard.html`, `login.html`, `cgpools.html`) into `app.ubifs` with mode `0644` and pass `10/10 [OK]` on `mk_kdimg.py verify`.

---

### Task 1: Build Production `dashboard.html` & `docs/preview.html`

**Files:**
- Modify: `cg_miner/web/html/dashboard.html`
- Modify: `docs/preview.html`
- Reference: Approved throwaway prototype tokens & layout + 3 preview fixes (clean 4-blade fan SVG path, active `.btn[aria-pressed="true"]` LED mode styling, non-sticky mobile header at `<= 768px`).

**Interfaces:**
- `dashboard.html` consumes: `GET /api/status`, `POST /api/profile`, `POST /api/vf`, `POST /api/fan`, `POST /api/dualpool`, `POST /api/pools`, `POST /api/led`, `POST /api/display`, `POST /api/sound`, `POST reboot.cgi`, `POST logout.cgi`.
- `docs/preview.html` mirrors the exact markup/CSS with simulated 2s state loop and `Sim Block` test trigger.

- [ ] **Step 1: Replace `cg_miner/web/html/dashboard.html` with full OLED Bento Command Deck wired to live miner endpoints**
  Include theme persistence (`localStorage.getItem('freedom-theme')`), initial one-time `hydrated` form binding, `AbortController`/safe fetch error fallback, stream Pause/Resume button, 3 workspaces (`deck`, `silicon`, `hardware`), clean 4-blade fan SVG, `.btn[aria-pressed="true"]` LED button active highlight, non-sticky mobile `< 768px` header, and inline Pool 1 validation banner.
- [ ] **Step 2: Sync `docs/preview.html` to match `dashboard.html` visually with simulated offline telemetry**
- [ ] **Step 3: Verify file sizes (< 100 KB), LF line endings, and endpoint presence**
  Run Python static check confirming `< 100000` bytes and all 10 `/api/*` + `.cgi` hooks present.

---

### Task 2: Rebuild `login.html`, `cgpools.html`, and Packaging Script

**Files:**
- Modify: `cg_miner/web/html/login.html`
- Modify: `cg_miner/web/html/cgpools.html`
- Modify: `scripts/package_freedom_official.sh`

**Interfaces:**
- `login.html` preserves `qrcode.min.js`, `get_auth.cgi`, `is_login.cgi`, `getAuthCallback`, `getCookieCallback`, `dashform` (`action="dashboard.cgi"`), `loginform`.
- `cgpools.html` preserves `get_dashboard.cgi`, `dashboardCallback`, `cgpoolform` (`pool1..3`, `worker1..3`, `passwd1..3`, `action="cgpools.cgi"`), `dashboardform`, `logoutform`, and enforces validation via an accessible `role="alert"` inline banner.
- `scripts/package_freedom_official.sh` copies `dashboard.html`, `login.html`, and `cgpools.html` into `$WORK/app/release/linux/resource/www/html/`.

- [ ] **Step 1: Rebuild `cg_miner/web/html/login.html` with shared OLED Bento tokens, theme toggle, centered QR card with white camera scan frame, zero CDN links, and intact CGI auth JS**
- [ ] **Step 2: Rebuild `cg_miner/web/html/cgpools.html` with shared OLED Bento header + 3 Pool Bento cards + sticky summary/actions card, inline `role="alert"` validation banner, zero CDN links, and intact CGI hooks**
- [ ] **Step 3: Update `scripts/package_freedom_official.sh` to install `login.html` and `cgpools.html` alongside `dashboard.html`**
- [ ] **Step 4: Run static check verifying zero `fonts.googleapis.com` links, sizes < 100 KB, and all required CGI form/callback names**

---

### Task 3: Browser Verification, Screenshot Capture, Firmware Rebuild, & GitHub Release Update

**Files:**
- Update: `docs/screenshots/01-overview.png`, `02-tuning-vf.png`, `03-silicon-array.png`, `04-peripherals.png`
- Update: `readme.md`
- Output: `output/Avalon_Nano3s_Freedom_Official_v0.5.kdimg` & `C:\Users\NIVYAPRINT\Downloads\Avalon_Nano3s_Freedom_Official_v0.5.kdimg`

- [ ] **Step 1: Verify all 4 rendered pages (`docs/preview.html`, `dashboard.html`, `login.html`, `cgpools.html`) in browser across desktop (`1440×900`, Dark & Light) and mobile (`375×812`) with zero console errors and zero horizontal overflow**
- [ ] **Step 2: Capture updated README screenshots showcasing the OLED Bento UI into `docs/screenshots/`**
- [ ] **Step 3: Run WSL `bash scripts/package_freedom_official.sh` and confirm `10/10 [OK]` via `mk_kdimg.py verify` + capture exact byte count and SHA-256**
- [ ] **Step 4: Update `readme.md` with new SHA-256 & byte count, verify `git status` & LF endings, commit cleanly, push `origin/master`, and update GitHub Release `v0.5` asset via `gh release upload`**
