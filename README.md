# i3-workspace-warp

A small X11 helper for i3 that moves the **current workspace** to the neighboring monitor and makes the **focus and mouse pointer follow it immediately**.

It is designed for multi-monitor i3 setups where the built-in `mouse_warping output` behavior becomes unreliable after display power management (DPMS), monitor sleep, or geometry changes.

## Features

- Moves the current workspace left or right between XRandR outputs.
- Moves i3 focus to the same destination output.
- Warps the mouse pointer to the center of the destination output.
- Works on **empty workspaces**; it does not depend on `_NET_ACTIVE_WINDOW`.
- Does not depend on i3's `focused` output flag to determine the source monitor.
- Uses a fast RandR path during normal operation and only performs a full refresh when the geometry appears stale after DPMS/hotplug events.
- Supports **wrap-around navigation** with 3+ monitors.
- Does not require `xdotool`.

Example with three horizontally arranged monitors:

```text
right: LEFT -> CENTER -> RIGHT -> LEFT -> ...
left:  LEFT <- CENTER <- RIGHT <- LEFT <- ...
```

## Why this exists

A common i3 configuration is:

```i3
bindsym $mod+Ctrl+period move workspace to output right
bindsym $mod+Ctrl+comma  move workspace to output left
```

Adding `focus output right`/`left` can produce an unwanted second directional jump on three-monitor layouts. Relying on i3's `mouse_warping output` may also be problematic on systems where display sleep or DPMS leaves pointer/focus state temporarily out of sync.

`i3-workspace-warp` instead:

1. reads the current pointer position from the X11 root window;
2. maps that position to the active XRandR geometry;
3. chooses the neighboring output itself;
4. sends i3 the **exact output names** rather than asking i3 to resolve the direction a second time;
5. warps the pointer directly to the destination output using XTEST.

## Requirements

- Linux with **X11** (Wayland is not supported)
- i3 window manager
- `i3-msg`
- Xlib
- XRandR
- XTEST

### Debian / Ubuntu build dependencies

```bash
sudo apt install build-essential libx11-dev libxrandr-dev libxtst-dev
```

## Build

```bash
git clone https://github.com/YOUR_USERNAME/i3-workspace-warp.git
cd i3-workspace-warp
make
```

The resulting binary is:

```text
./i3-workspace-warp
```

Quick sanity check:

```bash
make check
```

## Install

### Per-user installation

Recommended for a personal i3 setup:

```bash
make install PREFIX="$HOME/.local"
```

This installs:

```text
~/.local/bin/i3-workspace-warp
```

Make sure `~/.local/bin` is in your `PATH`, or use the full path in the i3 configuration.

### System-wide installation

```bash
sudo make install
```

This installs to `/usr/local/bin/i3-workspace-warp` by default.

## i3 configuration

Disable i3's own mouse warping so there is only one component controlling the pointer:

```i3
mouse_warping none
```

Then add bindings such as:

```i3
bindsym $mod+Ctrl+period exec --no-startup-id ~/.local/bin/i3-workspace-warp right
bindsym $mod+Ctrl+comma  exec --no-startup-id ~/.local/bin/i3-workspace-warp left
```

Reload i3 after changing the configuration:

```bash
i3-msg reload
```

After the bindings are installed, rebuilding or replacing the executable does **not** require another i3 reload.

## Usage

```text
i3-workspace-warp left
i3-workspace-warp right
i3-workspace-warp --help
i3-workspace-warp --version
```

## DPMS behavior

The normal hot path uses `XRRGetScreenResourcesCurrent()`, which avoids the expensive full RandR hardware refresh on every key press.

If the pointer no longer falls inside any output rectangle returned by that fast snapshot, the program treats the geometry as potentially stale and falls back to a full `XRRGetScreenResources()` refresh before continuing.

This keeps normal navigation responsive while retaining a recovery path for display sleep, DPMS, and layout transitions.

## Limitations

- X11 only.
- Horizontal `left`/`right` navigation only.
- The destination pointer position is currently the center of the destination output.
- The helper invokes `i3-msg` for the i3 command. A future version may talk to the i3 IPC socket directly.

## Uninstall

For a per-user installation:

```bash
make uninstall PREFIX="$HOME/.local"
```

For the default system-wide installation:

```bash
sudo make uninstall
```

## Security

See [SECURITY.md](SECURITY.md) for vulnerability-reporting guidance.

## License

GNU GPL v3 only (`GPL-3.0-only`). See [LICENSE](LICENSE).
