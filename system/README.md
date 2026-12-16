# gpufancontrol

Manual NVIDIA fan control on an Omarchy / Wayland host that is NOT
running Xorg as its login session.

Primary target: `omarchy-b550` (3 × NVIDIA cards, Hyprland on Wayland
`:0`). Works on any Linux host with the proprietary nvidia driver.

## Why this is non-trivial

The nvidia proprietary driver only exposes fan speed over the X11
**NV-CONTROL** protocol. That requires:

1. A running Xorg server bound to each GPU.
2. `Option "Coolbits" "28"` set in that Xorg's config.
3. `nvidia-settings` to speak NV-CONTROL.

A Wayland Hyprland session gives us zero of the three. `gpufancontrol`
sidesteps that by starting a **separate, headless** Xorg on `:1` whose
only purpose is to expose NV-CONTROL for all three GPUs. Hyprland on
`:0` is unaffected.

## Install

    sudo ~/Work/gpufancontrol/system/install.sh

The installer pulls `nvidia-settings`, drops configs into `/etc/X11/`,
installs `/etc/systemd/system/gpufancontrol-xorg.service`, enables it,
and installs `/usr/local/bin/set-fan`. It ends with an automated smoke
test on GPU 2.

## Use

    set-fan 2 95        # GPU 2 to 95%
    set-fan 2 auto      # return GPU 2 to firmware curve
    set-fan --all 60    # every GPU to 60%
    set-fan 0 auto      # GPU 0 (display GPU) back to auto

Read-only check (works even without this installed):

    nvidia-smi --query-gpu=index,fan.speed,temperature.gpu --format=csv

## What it does NOT do

- No GUI. `gpuwatch` shows fan speeds read-only and could add a
  per-card "fan" slider later if we integrate (see `docs/analysis.md`).
- No auto-curve. v0 is manual-only. A watchdog script
  (`scripts/auto-fan.sh`, not yet written) could poll `nvidia-smi`
  temps and set fan via `set-fan` on a curve — but then `nvfancontrol`
  is probably the better choice.

## Files

| Path | Role |
|---|---|
| `etc/20-nvidia-coolbits.conf` | Goes to `/etc/X11/xorg.conf.d/` — enables Coolbits globally for nvidia-drm OutputClass |
| `etc/xorg.gpufancontrol.conf` | Goes to `/etc/X11/gpufancontrol.conf` — per-BusID Device + dummy Monitor+Screen for the headless instance |
| `systemd/gpufancontrol-xorg.service` | Headless Xorg `:1`, `vt9`, no listen, no reset |
| `scripts/set-fan` | CLI → `DISPLAY=:1 nvidia-settings` |
| `install.sh` | Idempotent installer, needs sudo |
| `docs/analysis.md` | Should fan control live in gpuwatch or stay standalone? |

## Risks and reversal

- Coolbits bit 4 (PowerMizer overclocking) is included in the default
  `28`. Not used by `set-fan`; set to `4` in the configs if that
  concerns you. Pure fan control only needs bit 2 = `4`.
- Reversal: `sudo systemctl disable --now gpufancontrol-xorg.service`,
  then `sudo rm /etc/X11/xorg.conf.d/20-nvidia-coolbits.conf
  /etc/X11/gpufancontrol.conf /etc/systemd/system/gpufancontrol-xorg.service
  /usr/local/bin/set-fan` and `systemctl daemon-reload`.
