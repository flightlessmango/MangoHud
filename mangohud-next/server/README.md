# MangoHud Next Configuration

MangoHud Next reads its configuration from:

```text
$XDG_CONFIG_HOME/MangoHud/MangoHud.yml
```

If `XDG_CONFIG_HOME` is not set, the fallback path is:

```text
~/.config/MangoHud/MangoHud.yml
```

If the file does not exist, or if the HUD table is invalid, MangoHud Next falls back to the built-in default table in `server/config.h`.

## Server Lifetime

The server stays running by default when started manually. Pass `--stop-on-idle`
to exit after five seconds without clients or server requests. The systemd
service and D-Bus activation entry pass `--stop-on-idle`.

## Configuration Format

The config file is YAML. `options` is optional. A layout can be defined as `hud.windows`, or as `hud_table` for a single default window.

```yaml
options:
  font_size: 24
  fps_limit: 0.0
  output: app

hud:
  windows:
    - position: [10, 10]
      background: true
      table:
        padding: 8
        col_gap: 8
        rows:
          - [ {text: GPU}, {value: [GPU, 0, LOAD]} ]
```

`hud_table.rows` is required when using the single-window form. `hud.windows[].table.rows` is required when using the window form.

The config file is watched while MangoHud Next is running. Changes are reloaded automatically when the file timestamp or size changes.

## Options

| Option | Type | Default | Description |
| --- | --- | --- | --- |
| `font` | string | `default` | Font-file path, or `default` for the bundled font. |
| `font_size` | integer | `24` | HUD font size. Currently parsed by the config system for renderer use. |
| `fps_limit` | number | `0` | FPS limit sent to connected clients. `0` disables the limiter. |
| `no_display` | boolean | `false` | Hide all HUD windows on the server. Recreate the buffer pool, publish transparent frames, then pause HUD rendering while metrics continue. |
| `output` | string | `app` | `layer`: Wayland layer-shell; `app`: application Wayland subsurface; `inject`: graphics API injection. Plain X11 falls back to `inject`. Gamescope always uses `layer`. |
| `desktop_blacklist` | boolean | `true` | Automatically skip built-in desktop apps, browsers, package managers, launchers, and KDE/GTK/QtPas desktop toolkit processes unless allowlisted. |
| `blacklist` | list of strings | `[]` | Additional process names, `.exe` names, or full paths (wildcards `*` supported) to exclude. |
| `allowlist` | list of strings | `[]` | Process names, `.exe` names, or full paths (wildcards `*` supported) that bypass `desktop_blacklist` and engine heuristics (`MANGOHUD_NEXT_ALLOW=1` or `MANGOHUD_NEXT_FORCE=1` can override per process). |
| `allowlist_only` | boolean | `false` | Only attach MangoHud Next to processes matched by `allowlist` (or `MANGOHUD_NEXT_ALLOW=1`/`MANGOHUD_NEXT_FORCE=1`). |
| `include_unverified_sensors` | boolean | `false` | Opt-in to expose unverified/unlabeled hardware sensor channels (such as `it8628 temp1..6` and `in0..6`) as `UNVERIFIED` in the sensor catalog, HUD, JSON, and D-Bus outputs. Never enabled as confirmed readings by default. |
| `include_unverified_in_stats` | boolean | `false` | Opt-in to include opted-in `UNVERIFIED` sensor samples in min/max/avg statistics accumulators. |
| `hud_position` (`position`) | string | `""` (`auto`) | Preset HUD anchor (`top-left`, `top-center`, `top-right`, `middle-left`, `middle-right`, `bottom-left`, `bottom-center`, `bottom-right`, or `auto`). Applies across `app`, `layer`, Vulkan `inject`, and OpenGL `inject`. |
| `benchmark` | boolean | `false` | Enable FPS/frametime benchmark accumulators (`BENCHMARK_*`). |
| `benchmark_paused` | boolean | `false` | Pause FPS/benchmark accumulators and frame CSV logging while live metrics continue updating. |
| `sensor_stats_paused` | boolean | `false` | Pause hardware sensor min/max/avg accumulators and hardware CSV logging while live metrics continue updating. |
| `log_directory` (`output_folder`) | string | `""` (`~/.local/share/MangoHud/logs`) | Target directory for CSV logs (`~` expanded, created automatically if missing). |
| `log_hardware_csv` | boolean | `false` | Write hardware sensor CSV (`hardware-<timestamp>.csv` + `*_summary.csv`). |
| `log_frame_csv` | boolean | `false` | Write per-client frame CSV (`frames-<exe>-pid<pid>-<timestamp>.csv` + `*_summary.csv`). Works independently of `benchmark`. |
| `log_hardware_interval_ms` | integer | `1000` | Sampling interval for hardware CSV rows (minimum 100 ms). |
| `log_duration_s` | integer | `0` | Optional automatic CSV logging stop duration in active seconds (`0` = unlimited). |
| `hotkey_toggle_hud` (`toggle_hud`) | string | `Shift_R+F12` | Toggle HUD visibility while a game window is focused. |
| `hotkey_toggle_hud_position` (`toggle_hud_position`) | string | `Shift_R+F11` | Cycle HUD position preset (`top-left` .. `bottom-right`). |
| `hotkey_toggle_logging` (`toggle_logging`) | string | `Ctrl+Shift+F12` | Start/stop hardware + frame CSV logging. |
| `hotkey_reset_stats` (`reset_stats`) | string | `Ctrl+Shift+F11` | Reset both hardware and FPS/benchmark statistics. |
| `hotkey_reset_sensor_metrics` (`reset_sensor_metrics`) | string | `""` | Reset hardware sensor statistics only. |
| `hotkey_reset_fps_metrics` (`reset_fps_metrics`) | string | `""` | Reset FPS/benchmark statistics only. |
| `hotkey_pause_stats` (`pause_stats`) | string | `Ctrl+Shift+F10` | Pause/resume both hardware and FPS/benchmark statistics. |
| `hotkey_reload_cfg` (`reload_cfg`) | string | `""` | Force reload `MangoHud.yml` and push updated config to clients. |
| `aliases` | map of strings | `{}` | Optional display aliases keyed by full sensor/label string or metric name (e.g. `CPU_NAME: "i5-6500"`). |

## Runtime options

```sh
mangohud-next set_option fps_limit 60
mangohud-next set_option no_display true
mangohud-next set_option hud_position bottom-right
mangohud-next set_option blacklist '[game.exe, another-game]'
```

Values follow the config option's type. Changes last until the config reloads
or the server restarts. `blacklist` and `output` changes do not apply to active
clients.

## Statistics Reset, Pause, Logging & Control (CLI and D-Bus)

Control commands via `mangohud-next` (forwarded to D-Bus `io.mangohud.socket` / `/io/mangohud/socket` interface `io.mangohud.socket1`):

```sh
mangohud-next toggle_hud
mangohud-next toggle_hud_position
mangohud-next reset_stats
mangohud-next reset_sensor_metrics
mangohud-next reset_fps_metrics
mangohud-next pause_stats          # toggles pause state
mangohud-next pause_stats true     # pauses both HW & FPS stats
mangohud-next resume_stats         # resumes both HW & FPS stats
mangohud-next pause_sensor_stats true
mangohud-next pause_benchmark true
mangohud-next get_stats_state      # returns JSON with pause state, active duration_s, FPS stats, and CSV paths
mangohud-next start_logging
mangohud-next stop_logging
mangohud-next toggle_logging
mangohud-next reload_cfg
```

Direct D-Bus methods on `io.mangohud.socket1`:
- `reset_stats()`, `reset_sensor_metrics()`, `reset_fps_metrics()`
- `pause_stats(b)`, `resume_stats()`, `toggle_pause_stats() -> b`
- `pause_sensor_stats(b)`, `pause_benchmark(b)`
- `get_stats_state() -> s`
- `start_logging() -> b`, `stop_logging() -> b`, `toggle_logging() -> b`
- `toggle_hud() -> b`, `hide_hud(b)`, `toggle_hud_position() -> s`, `reload_cfg() -> b`

While paused, live HUD values continue updating, statistics accumulators and active durations freeze without emitting `0`/`NaN`/`Inf` or resume-time spikes, and CSV writers omit paused intervals.

### CSV Schemas
- **Hardware CSV** (`hardware-<timestamp>.csv`): `timestamp_utc,unix_ms,elapsed_ms,paused,sensor_id,status,value,unit`
- **Hardware Summary CSV** (`hardware-<timestamp>_summary.csv`): `metric_id,label,unit,status,sample_count,active_duration_s,min,max,avg`
- **Frame CSV** (`frames-<exe>-pid<pid>-<timestamp>.csv`): `timestamp_utc,monotonic_ns,elapsed_ms,sequence,frametime_ms,fps`
- **Frame Summary CSV** (`frames-<exe>-pid<pid>-<timestamp>_summary.csv`): `pid,app_name,frames,duration_s,fps_avg,fps_min,fps_max,fps_1_low,fps_01_low,ft_avg_ms,ft_min_ms,ft_max_ms`

## Hud Windows

Each entry in `hud.windows` defines one hud window.

| Option | Type | Default | Description |
| --- | --- | --- | --- |
| `position` | `[x, y]` | `[10, 10]` | Window position in pixels. |
| `background` | boolean | `true` | Enable the default table background. |
| `table` | map | required | Table layout for this window. |

## Hud Table

`hud_table` and each window `table` support these table options:

| Option | Type | Default | Description |
| --- | --- | --- | --- |
| `font` | string | inherited | Override the global or parent table font. Icons remain available. |
| `padding` | number | `0` | Default padding inside each cell, on all four sides. |
| `col_gap` | number | `8` | Horizontal spacing between columns. |
| `row_gap` | number | `-2` | Vertical spacing between rows. Negative values tighten rows. |
| `trim_background` | boolean | `false` | Stop the background at the last cell with content in each row. Leading and internal blanks are still filled. By default, the background extends to the full table width. |
| `debug_cell_boxes` | boolean | `false` | Draw debug outlines for table cells. |

`rows` is a list of rows. Each row is a YAML list of cells. A cell can be `null` or one of these maps:

| Cell | Required field | Optional fields | Description |
| --- | --- | --- | --- |
| Text | `text` | `color`, `font_size`, `font_scale`, `truncate`, `wrap` | Static text. |
| Value | `value` | `unit`, `color`, `precision`, `font_size`, `font_scale`, `truncate`, `wrap` | Metric value. If `unit` is omitted, the metric's default unit is used. Float values use one decimal by default. Numeric values and units are never truncated; unavailable metrics emit empty text (`null` in JSON) instead of `0`. |
| Format | `format`, `values` | `color`, `font_size`, `font_scale`, `truncate`, `wrap`, `align`, `colspan` | Multiple metrics composed into a single cell using a printf-style template. |
| Graph | `graph` | none currently used | Graph data. Supports `FRAMETIMES`, `REFRESH_FRAMETIMES`, `APP_FRAMETIMES`, and `HUD_FRAMETIMES`. |
| Exec | `exec` | `unit`, `color`, `font_size`, `font_scale`, `truncate` | Output of a shell command. |
| Icon | `icon` | `color`, `font_size`, `font_scale`, `truncate` | Displays icon, see [ICONS.md](ICONS.md) for a list of icons |

Color values are `RRGGBB` or `RRGGBBAA` hex strings, with an optional leading `#`. When `color` is omitted, the default is white.

`background_color` sets a cell's background using the same hex color format.
When set, it replaces the default row background in that cell, including
`colspan`. The alpha channel controls transparency, including fully transparent
`00000000`.
Cell backgrounds include cell padding. The default background fills gaps.
For progress cells, it continues to set the unfilled bar background.

`padding` on a cell overrides the table default. Set `padding: 0` and
`col_gap: 0` for adjacent cells to meet at their shared boundary. Padding adds
space inside cell backgrounds; gaps add space between cells.

`value_reserve` sets the minimum character space for a value or format cell,
excluding its unit, to reduce resizing as values change. Set `0` to reserve
only the content’s actual width. Explicit reservations override automatic
reservations in the same column; all cells still fit their content.

`separator: true` draws a line at the cell's right edge. A string such as
`separator: "/"` is centered between cells, with space reserved to fit it.
Use `separator_color` (default white) and `separator_thickness` (lines only,
default `1`) to customize it.

`font_size` sets an exact size for a cell. `font_scale` scales the HUD default font size for that cell. If both are set, `font_size` is used.

`truncate` limits displayed text to a maximum UTF-8 character count. Truncated text ends with `...` when there is room. It only applies to string/label values; numeric measurements and units are never cut off.

`wrap` wraps long label strings onto multiple lines at word boundaries (falling back to hard UTF-8 breaks) at the configured maximum column width.

`precision` controls decimal places for floating-point values. It defaults to `1`; set `precision: 0` to round to a whole number.

## Formatted Cells

Use `format` with an ordered list of metric references in `values` to combine
values and literal text into one cell:

```yaml
hud_table:
  rows:
    - - text: RAM
      - format: "%.1f / %.1f"
        unit: GiB
        values: [[RAM, USED], [RAM, TOTAL]]
        align: right
```

This displays `7.2 / 31.0 GiB` in one cell. The template uses printf syntax.
`values` uses the same references as `value` cells. The optional `unit` appends
one unit after the complete formatted text, using the same sizing and placement
as value cells. Metric units are not appended automatically. Units written
inside the template remain ordinary text.
An unavailable metric leaves the cell empty. Invalid templates or incompatible
argument types display `[format error]`.

## Metric References

Metric references can be written in three forms:

```yaml
value: FPS
value: [CPU, LOAD]
value: [GPU, 0, LOAD]
```

Single-name references, such as FPS, use metrics from the current application. Two-item references use a metric group and key, such as `[RAM, USED]`. GPU metrics are indexed, so use the three-item form, such as `[GPU, 0, LOAD]`. CPU metrics support both aggregate and per-core references. Per-core references use a three-item form like GPU metrics `[CPU, 0, FREQ]`, while aggregate metrics use the two-item references such as `[CPU, LOAD]`.

Available metrics currently include:

| Reference | Keys |
| --- | --- |
| `[GPU, index, KEY]` | `NAME`, `LOAD`, `VRAM_USED`, `GTT_USED`, `VRAM_TOTAL`, `VRAM_CLOCK`, `VRAM_TEMP`, `TEMP`, `JUNCTION_TEMP`, `CORE_CLOCK`, `VOLTAGE`, `POWER`, `POWER_LIMIT`, `FAN_SPEED`, `PROCESS_LOAD`, `PROCESS_VRAM_USED`, `PROCESS_GTT_USED` |
| `[CPU, index, KEY]` | `LOAD`, `FREQ` |
| `[CPU, KEY]` | `LOAD`, `MAX_LOAD`, `FREQ`, `TEMP`, `POWER`, `UNCORE_POWER` |
| `[RAM, KEY]` | `USED`, `TOTAL`, `SWAP_USED`, `TEMP` |
| `KEY` | `ENGINE_NAME`, `VULKAN_DRIVER`, `HDR`, `RESOLUTION`, `FPS`, `FRAMETIME`, `FRAMETIME_MIN`, `FRAMETIME_MAX`, `FRAMETIMES`, `REFRESH_FPS`, `REFRESH_FRAMETIME`, `REFRESH_FRAMETIME_MIN`, `REFRESH_FRAMETIME_MAX`, `REFRESH_FRAMETIMES`, `APP_FPS`, `APP_FRAMETIME`, `APP_FRAMETIME_MIN`, `APP_FRAMETIME_MAX`, `APP_FRAMETIMES`, `HUD_FPS`, `HUD_FRAMETIME`, `HUD_FRAMETIME_MIN`, `HUD_FRAMETIME_MAX`, `HUD_FRAMETIMES` |

`NAME` uses `amdgpu.ids` for AMD and NVML for NVIDIA, falling back to `pci.ids`
or the device IDs.

`UNCORE_POWER` reports power from the RAPL domain named `uncore`. Its scope
depends on the hardware; it should not be assumed to represent GPU-only power.

`FRAMETIME_MIN` and `FRAMETIME_MAX` report the minimum and maximum frametime in
milliseconds over the same roughly 500 ms sample window as `FPS` and `FRAMETIME`.
All numeric frame statistics refresh together every 500 ms of sample time. They
return `0` until two samples establish an interval. The `APP_`, `HUD_`, and
`REFRESH_` variants use their respective sample windows. Graphs retain a separate
200-interval history, including initial zero padding. `FRAME_COUNT` reports the
cumulative number of rendered frames received by the server.

`HDR` reports the application's color space as `HDR`, `SDR`, or `UNKNOWN`.

```yaml
hud_table:
  rows:
    - [ {text: "Min frametime"}, {value: FRAMETIME_MIN, precision: 2} ]
    - [ {text: "Max frametime"}, {value: FRAMETIME_MAX, precision: 2} ]
    - [ {text: HDR}, {value: HDR} ]
```

Some single-name references are backed by small shell commands:

| Reference | Description |
| --- | --- |
| `ARCH` | Client executable architecture, using the Wine/Proton game executable when possible. |
| `CLIENT_EXE` | Client executable name. |
| `CPU_GOVERNOR` | Current CPU frequency governor. |
| `CPU_NAME` | CPU model name. |
| `DESKTOP_SESSION` | Current desktop session from `XDG_CURRENT_DESKTOP`. |
| `GAMEMODE` | `ON` when GameMode appears in the client process maps, otherwise `OFF`. |
| `POWER_PROFILE` | Current power profile. |
| `KERNEL` | Kernel release. |
| `MEDIA_ALBUM` | Current MPRIS media album from `playerctl`. |
| `MEDIA_ARTIST` | Current MPRIS media artist from `playerctl`. |
| `MEDIA_TITLE` | Current MPRIS media title from `playerctl`. |
| `OS_NAME` | Pretty OS name from `/etc/os-release`. |
| `VKBASALT` | `ON` when vkBasalt appears in the client process maps, otherwise `OFF`. |
| `WINESYNC` | Wine sync method, such as `NTsync`, `Fsync`, `Esync`, `Wserver`, or `NONE`. |
| `WINE_VERSION` | Wine or Proton version for Wine/Proton clients. |

## Example

```yaml
options:
  font_size: 24
  fps_limit: 0.0
  output: app

hud_table:
  rows:
    - [ {text: GPU, color: "2e9762FF", font_scale: 0.75},
        {value: [GPU, 0, LOAD], unit: "%"},
        {value: [GPU, 0, TEMP]}
      ]

    - [ null,
        {value: [GPU, 0, CORE_CLOCK]},
        {value: [GPU, 0, POWER]}
      ]

    - [ {text: CPU, color: "2e97cbFF"},
        {value: [CPU, LOAD], unit: "%"},
        {value: [CPU, TEMP]}
      ]

    - [ {text: VULKAN, color: "eb5b5bFF"},
        {value: FPS},
        {value: FRAMETIME, precision: 2}
      ]

    - [ {graph: FRAMETIMES} ]

    - [ {text: Kernel},
        {exec: "uname -r"}
      ]
```
