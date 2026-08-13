# Changelog

All notable changes to this project will be documented in this file.

The project follows [Semantic Versioning](https://semver.org/) for releases.

## [1.0.0] - 2026-08-12

### Added

- Move the current i3 workspace between horizontal XRandR outputs.
- Keep i3 focus and the mouse pointer on the destination output.
- Support empty workspaces without relying on `_NET_ACTIVE_WINDOW`.
- Recover from stale display geometry after DPMS/layout transitions.
- Use a fast RandR path during normal operation.
- Wrap navigation from the leftmost output to the rightmost output and vice versa.
- Add `--help` and `--version` commands.
