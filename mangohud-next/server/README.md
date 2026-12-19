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

The config file is YAML. `options` is optional. Define the layout with a top-level `windows` list.

```yaml
options:
  font_size: 24
  fps_limit: 0.0
  output: app

windows:
  - position: [10, 10]
    background: true
    table:
      padding: 8
      col_gap: 8
      rows:
        - [ {text: GPU}, {value: [GPU, 0, LOAD]} ]
```

Each window requires `table.rows`. Existing configs using `hud.windows` or `hud_table` still work. Use either `windows` or `hud.windows` in a file.

The config file is watched while MangoHud Next is running. Changes are reloaded automatically when the file timestamp or size changes.

## Options

| Option | Type | Default | Description |
| --- | --- | --- | --- |
| `cpu_sensor` | string | `""` | Read CPU temperature from this hwmon sensor instead of auto-detecting one, as `<hwmon name>,<input file>`, e.g. `cpuss0_2,temp3_input`. Falls back to auto-detection if it isn't found. |
| `font` | string | `default` | Font-file path, or `default` for the bundled font. |
| `font_size` | integer | `24` | HUD font size. Currently parsed by the config system for renderer use. |
| `fps_limit` | number | `0` | FPS limit sent to connected clients. `0` disables the limiter. |
| `no_display` | boolean | `false` | Hide all HUD windows on the server. Recreate the buffer pool, publish transparent frames, then pause HUD rendering while metrics continue. |
| `output` | string | `app` | `layer`: Wayland layer-shell; `app`: application Wayland subsurface; `inject`: graphics API injection. Plain X11 falls back to `inject`. Gamescope always uses `layer`. |

## Runtime options

```sh
mangohud-next set_option fps_limit 60
mangohud-next set_option no_display true
mangohud-next set_option blacklist '[game.exe, another-game]'
```

Values follow the config option's type. Changes last until the config reloads
or the server restarts. `blacklist` and `output` changes do not apply to active
clients.

## HUD Visibility over D-Bus

Hide or show the HUD while the server is running:

```sh
busctl --user call io.mangohud.socket /io/mangohud/socket io.mangohud.socket1 hide_hud b true
busctl --user call io.mangohud.socket /io/mangohud/socket io.mangohud.socket1 hide_hud b false
```

Toggle visibility (returns whether the HUD is now hidden):

```sh
busctl --user call io.mangohud.socket /io/mangohud/socket io.mangohud.socket1 toggle_hud
```

## Hud Windows

Each entry in `windows` defines one hud window.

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
| Text | `text` | `color`, `font_size`, `font_scale`, `truncate` | Static text. |
| Value | `value` | `unit`, `color`, `precision`, `font_size`, `font_scale`, `truncate` | Metric value. If `unit` is omitted, the metric's default unit is used. Float values use one decimal by default. |
| Format | `format`, `values` | `color`, `font_size`, `font_scale`, `truncate`, `align`, `colspan` | Multiple metrics composed into a single cell using a printf-style template. |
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

`truncate` limits displayed text to a maximum character count. Truncated text ends with `...` when there is room.

`precision` controls decimal places for floating-point values. It defaults to `1`; set `precision: 0` to round to a whole number.

## Formatted Cells

Use `format` with an ordered list of metric references in `values` to combine
values and literal text into one cell:

```yaml
windows:
  - table:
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
| `[BATTERY, KEY]` | `PERCENT`, `ICON`, `STATUS`, `AC_ICON`, `POWER`, `TIME_REMAINING` |
| `KEY` | `ENGINE_NAME`, `VULKAN_DRIVER`, `HDR`, `ANTI_LAG`, `RESOLUTION`, `FPS`, `FRAMETIME`, `FRAMETIME_MIN`, `FRAMETIME_MAX`, `FRAMETIMES`, `REFRESH_FPS`, `REFRESH_FRAMETIME`, `REFRESH_FRAMETIME_MIN`, `REFRESH_FRAMETIME_MAX`, `REFRESH_FRAMETIMES`, `APP_FPS`, `APP_FRAMETIME`, `APP_FRAMETIME_MIN`, `APP_FRAMETIME_MAX`, `APP_FRAMETIMES`, `HUD_FPS`, `HUD_FRAMETIME`, `HUD_FRAMETIME_MIN`, `HUD_FRAMETIME_MAX`, `HUD_FRAMETIMES` |

`ANTI_LAG` reports `ON` or `OFF` from AMD Anti-Lag or NVIDIA Reflex low-latency
mode updates. It defaults to `OFF` unless an enabled mode is observed.

`NAME` uses `amdgpu.ids` for AMD and NVML for NVIDIA, falling back to `pci.ids`
or the device IDs.

`UNCORE_POWER` reports power from the RAPL domain named `uncore`. Its scope
depends on the hardware; it should not be assumed to represent GPU-only power.

`[RAM, TEMP]` is the hottest DDR5 module reported by the `spd5118` hwmon
driver. It is left empty when no module has a readable sensor.

`BATTERY` covers the system batteries; peripheral batteries, such as a
gamepad's, are left out. Without a battery the metrics are unavailable. With
several batteries, `PERCENT` is their combined charge; it is unavailable while
none of their charge, energy or capacity files can be read. `STATUS` is the
battery status, such as `Charging`, `Discharging`, `Full` or `Not charging`.
`POWER` is the discharge rate in watts (on the Steam Frame, the system rail
plus backlight power from its power monitor) and `TIME_REMAINING` the
estimated time left as `HH:MM`, from the current averaged over about 12
seconds. Both are only available while discharging, so their cells stay empty
on AC power.

`ICON` is a battery icon for `PERCENT`, in the legacy `battery_icon` steps:
a quarter up to 33 %, half up to 66 %, three quarters up to 97 %, then full.
`AC_ICON` is a plug icon, available while no battery is discharging, like the
legacy HUD's plug on AC power.

`FRAMETIME_MIN` and `FRAMETIME_MAX` report the minimum and maximum frametime in
milliseconds over the same roughly 500 ms sample window as `FPS` and `FRAMETIME`.
All numeric frame statistics refresh together every 500 ms of sample time. They
return `0` until two samples establish an interval. The `APP_`, `HUD_`, and
`REFRESH_` variants use their respective sample windows. Graphs retain a separate
200-interval history, including initial zero padding. `FRAME_COUNT` reports the
cumulative number of rendered frames received by the server.

`HDR` reports the application's color space as `HDR`, `SDR`, or `UNKNOWN`.

```yaml
windows:
  - table:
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

windows:
  - table:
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
