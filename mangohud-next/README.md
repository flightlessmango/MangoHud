# MangoHud Next

MangoHud Next is a server/client rewrite of MangoHud.

## Usage

Run an application through the launcher for OpenGL or mixed Vulkan/OpenGL use:

```sh
mangohud-next glxgears
```

For Steam launch options, use:

```text
mangohud-next %command%
```

Runtime metric snapshots can be requested from the server as JSON:

- `mangohud-next get_system` returns the current server-side system metrics, including GPU polling state when GPU metrics are present.
- `mangohud-next get_clients` returns the current connected client metrics and process ids.

Control HUD visibility:

- `mangohud-next hide_hud` hides the HUD.
- `mangohud-next show_hud` shows the HUD.
- `mangohud-next toggle_hud` toggles visibility and returns `b true` when hidden or `b false` when visible.

Override the FPS limit of all clients:

- `mangohud-next set_fps_limit 60` limits clients to 60 FPS. `0` disables the limiter.
- `mangohud-next reset_fps_limit` goes back to `fps_limit` from the config file.

The override lasts until it is reset or the server exits. The server started on demand exits five seconds after its last client disconnects, so set the limit while an application is running.

## Configuration

Configuration is documented in [server/README.md](server/README.md).

The config file is loaded from `$XDG_CONFIG_HOME/MangoHud/MangoHud.yml`, or `~/.config/MangoHud/MangoHud.yml` when `XDG_CONFIG_HOME` is not set.

### Blacklist

To exclude an application from the HUD, add its executable name to `options.blacklist`:

```yaml
options:
  blacklist:
    - example-game
```

These names extend the built-in blacklist, which includes `gamescope`.
Excluded applications forward graphics calls without starting a HUD client.

## Current Status

MangoHud Next is under active development. While already usable, you may encounter bugs or unsupported configurations as development continues.
