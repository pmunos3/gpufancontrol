# Changelog

All notable changes to gpufancontrol are listed here. Each change
ships as its own tagged release.

## Versioning

- **Patch** (`0.1.1` → `0.1.2`): bug fix or wording tweak, no behaviour change.
- **Minor** (`0.1.x` → `0.2.0`): a new user-visible feature, or a look change
  that shows up in the window.
- **Major** (`0.x.y` → `1.0.0`): reserved for the first stable release.

## 0.3.1 — 2026-12-27

Release workflow + AppImage builder parity with gpuwatch: tagging a
`v*` on this repo now cuts a self-contained AppImage that runs on
any modern glibc Linux and attaches it to the GitHub Release. Also
added a bare `--version` handler so the AppImage smoke-test runs
headless, and consolidated the version string behind a single
`kVersion` constant in main.cpp.

## 0.3.0 — 2026-12-27

AMD cards drive from the same GUI as NVIDIA now.

`set-fan` gained two subcommands:

- `set-fan amd <idx> <pct|auto|read>` — writes to
  `/sys/class/drm/card*/device/hwmon/hwmon*/pwm1` and `pwm1_enable`
  via the existing NOPASSWD sudoers drop-in. `auto` sets
  `pwm1_enable=2` (firmware curve), a manual percentage sets
  `pwm1_enable=1` and scales the request into the `0..pwm1_max`
  byte that the kernel expects. `read` is a no-root inspection.
- `set-fan list-amd` — one JSON blob per invocation, enumerating
  every amdgpu card the kernel sees with its temp / power / fan
  RPM / PWM percent / enable mode / `hasFan` / `hasPwm` flags.

The Qt backend polls both `nvidia-smi` and `set-fan list-amd` in
parallel each cycle and merges the rows. `setFan`/`setAuto`
dispatch to the right subcommand by the row's vendor tag. The
sudoers drop-in is unchanged — scope was already
`/usr/local/bin/set-fan`, which covers the new subcommands.

Passive AMD cards (no fan header, no writable `pwm1` node — the
low-profile RX 550 LP is the canonical case) get a read-only row:
the slider and the Auto toggle both disable. `set-fan amd` itself
also refuses writes to passive cards unless the operator sets
`GPUFANCONTROL_FORCE=1`, which covers the rare aftermarket-fan
mod case.

Tests: three new cases exercise the `set-fan list-amd` parser —
the b550 passive-card fixture, a Vega-style manual-PWM frame, and
malformed-input handling.

## 0.2 — 2026-12-?

Hosts dialog + H hotkey, last-active host persisted.

## 0.1.1 — 2026-12-?

Icon background from light blue to gray.

## 0.1.0 — 2026-12-?

Initial release — Qt6/QML GUI + headless-Xorg CLI backend.
