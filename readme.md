# Avalon Nano 3S — Freedom OS v0.5 (Mujina Edition)

Custom firmware and OLED Bento WebUI (`dashboard.html`, `login.html`, `cgpools.html`, and interactive `docs/preview.html`) for the **Canaan Avalon Nano 3S** (`K230` + 12× 4nm `A3197S` ASICs), compiled directly against Canaan's official `Avalon_Nano3s` and `canaan_sdk_for_linux` sources (`FW_VERSION=50`).

> **[Download Latest Release (`v0.5`)](https://github.com/Wx256-MIN/Avalon_Nano3s_Freedom_OS/releases/tag/v0.5)** · Artifact: `Avalon_Nano3s_Freedom_Official_v0.5.kdimg` (`35,885,056` bytes)  
> SHA-256: `7680170615645248B7AB9BFA89956141F37E67E8CD17B7E27081112860BCC14D`

---

## Interface Previews (OLED Bento Command Deck)

### Command Deck — Live Telemetry, Twin Dials, Round Best Diff & Active Pools
![Freedom OS v0.5 Command Deck](docs/screenshots/01-overview.png)

### Silicon & Tuning — Pareto Profiles, Direct V/F Bench & Fan Override
![Tuning and V/F Bench](docs/screenshots/02-tuning-vf.png)

### Silicon Array — Dual-Bank 12-ASIC A3197S Hashboard PCB Map
![12-ASIC Silicon Array](docs/screenshots/03-silicon-array.png)

### Hardware & Pools — Stratum Split, WS2812 9-LED Engine & Piezo Buzzer
![LED, Pool Split and Buzzer Controls](docs/screenshots/04-peripherals.png)

### ST7789 240x240 SPI Display Twin & REST / Prometheus Inspector
![ST7789 Display and API Inspector](docs/screenshots/05-lcd-api.png)

### Unified QR Login & Offline CGI Pool Editor
![OLED Bento QR Login](docs/screenshots/06-login.png)
![OLED Bento CGI Pool Editor](docs/screenshots/07-cgpools.png)

---

## Key Features

### 1. Dual-Axis Pareto Auto-Tuner & Direct V/F Control
- **8 Operating Profiles (`POST /api/profile`)**: Stock tiers (`low`, `medium`, `high`, `autotune`) plus thermal/efficiency targets (`quiet` 65W, `efficient` 95W, `balanced` 112W, `maxhash` 140W, `pareto`).
- **Direct Silicon Override (`POST /api/vf`)**: Adjust Core Voltage (`3200–4000 mV`, clamped against runtime `power_info[0][7..8]`) via `AVA_P_SET_PERIPH_VOLT` and ASIC PLL clock (`300–1195 MHz`) via `AVA_P_SET_ASIC_PLL` with calibrated stepper controls.
- **15s PLL Slew-Rate Dwell & Pareto Memory**: Prevents rapid V/F thrashing and persists the highest efficiency point (`best_j_th`, `best_ths`, `best_mv`, `best_mhz`) to `/data/userconfig/freedom_cfg.json`.
- **Hard Thermal & USB-PD Envelope**: Automatically steps down clock/level if die temperature reaches `>= 89°C`, outlet reaches `>= 90°C`, or wall draw hits the `141W` USB-PD ceiling.

### 2. Fan PWM Override & Thermal Interlock
- **Auto PID or Fixed Duty (`POST /api/fan`)**: Lock fixed fan duty (`15–100%`) or restore `-1` (Auto PID) via `AVA_P_SET_PERIPH_FAN`.
- **Emergency Thermal Override**: Automatically forces **100% fan duty** if ASIC die hits `>= 83°C` or exhaust outlet hits `>= 86°C`, even while locked to a quiet manual duty cycle.

### 3. Round Best Diff + Automatic Block Reset
- Tracks the highest difficulty share submitted by the miner (`best_diff` and human-formatted `best_diff_fmt`) on the persistent header strip and Overview KPI card.
- When `update_work_stats()` detects a solved block (`work->share_diff >= current_diff`), it preserves the winning difficulty in `last_block_diff` / `last_block_diff_fmt` and atomically resets round `best_diff` to `0` for the next round.

### 4. Stratum-Reactive WS2812 LEDs & ST7789 240x240 Display
- **GPIO 34 LED Engine (`POST /api/led`)**: `share_pulse` (holds calm resting glow and flashes bright accent on live accepted share deltas), `cylon`, `status_sync` (green online / amber warm / red hot or offline), `christmas`, `halloween`, `rainbow`, `breathe`, `static`, and `off`.
- **SPI Display Control (`POST /api/display`)**: Switch screens (`Telemetry`, `Bitcoin Clock`, `Multi-Pool`, `Access QR`), control backlight brightness (`0–100%`), and toggle 10-second auto-rotation.

### 5. Non-Blocking Piezo Buzzer & Self-Healing Stall Watchdog
- **Piezo Audio Engine (`POST /api/sound`)**: Dedicated background worker driving `/dev/input/event1` (`EV_SND` / `SND_TONE`) with `boot`, `chime`, `high_diff`, `block_found`, `alert`, and `stop` plus mute/per-event toggles.
- **Autonomous Stall Watchdog**: Monitors chip work progress while connected to an active pool; after `>= 300s` at 0 hashrate, forces fan to `100%`, chirps an alert, records `/data/userconfig/last_wdt_reboot` (with a `1h` anti-boot-loop cooldown), and issues a clean reboot.

### 6. Live 3-Pool Manager (No Reboot) & Multiplexer
- **Hot-Reload Stratum (`POST /api/pools`)**: Updates up to 3 pools in `/data/userconfig/cgminer.conf` and rebinds active `cgminer` sockets live without rebooting, complete with one-click presets (`IxTech Pool`, `Public Pool Solo`, `CKPool Solo`, `OCEAN`, `Braiins`, `F2Pool`).
- **Dual-Pool Multiplexer (`POST /api/dualpool`)**: Run concurrent **Split Hashrate** (`5–95%` slice allocation) or **Hot Failover**.

### 7. Open Local REST API & Prometheus Telemetry
| Method | Endpoint | Purpose |
| :--- | :--- | :--- |
| `GET` | `/api/status` | Full JSON telemetry (hashrate, Pareto, V/F, fan, 12 ASICs, Best Diff, pools, LED, LCD, sound, watchdog) |
| `GET` | `/metrics` | Prometheus text exposition (`miner_hashrate_ths`, `miner_power_watts`, `miner_efficiency_j_th`, `miner_best_diff`, ...) |
| `POST` | `/api/profile` | `?name=low\|medium\|high\|autotune\|quiet\|efficient\|balanced\|maxhash\|pareto` |
| `POST` | `/api/vf` | `?mv=3200..4000&mhz=300..1195` |
| `POST` | `/api/fan` | `?pct=-1\|15..100` |
| `POST` | `/api/pools` | Form-encoded `u0,w0,p0..u2,w2,p2` (live Stratum rebind) |
| `POST` | `/api/dualpool` | `?enabled=1&mode=split\|failover&ratio=70` |
| `POST` | `/api/led` | `?enabled=1&mode=...&color=hex&brightness=0..100` |
| `POST` | `/api/display` | `?enabled=1&screen=0..3&brightness=0..100&auto_rotate=0\|1` |
| `POST` | `/api/sound` | `?tune=chime\|high_diff\|block_found\|stop&muted=0\|1` |

---

## Safety & Flashing Notes

> **Beta Firmware Notice:** Freedom OS v0.5 is compiled cleanly with RISC-V Xuantie-900 GCC and verified (`10/10 [OK]` partitions via `mk_kdimg.py verify`), but has not yet completed long-duration soak tests on physical hardware.
> - **Stock Boot & Power Safety Preserved:** Bootloaders (`u-boot-spl`, `u-boot`), `rtt`, Linux kernel, `rootfs_ubi`, and `mm_miner` are **100% unmodified stock Canaan binaries** — only `cg_miner`, `dashboard.html`, `login.html`, and `cgpools.html` inside `app_ubi` are customized.
> - **Recovery:** Always keep Canaan's official factory `.kdimg` and **K230BurningTool** ready before flashing via USB-C Boot mode.
> - **Network Exposure:** `/api/*` REST endpoints have no authentication cookie check; run only on a trusted LAN.

---

## Building From Source (Cross-Compile)

```bash
bash scripts/compile_cgminer.sh
bash scripts/package_freedom_official.sh
```

Or follow Canaan's standard `K230BurningTool` instructions in [docs/](docs/) to flash the `.kdimg` over USB-C SPI NAND.

<details>
<summary>Upstream Canaan Build & Burning Reference</summary>

1. Download `K230BurningTool` (`K230BurningTool-Windows-v2.1.0-0-gd24909e.zip`).
2. Select `Avalon_Nano3s_Freedom_Official_v0.5.kdimg`, **Image part name: all**, **Medium: SPI NAND**.
3. Unplug Wi-Fi module, connect USB-A-to-USB-A cable, hold the pinhole boot button while powering on until detected in burn mode, and click **Start**.

</details>
