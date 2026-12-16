# Analysis — fan control in gpuwatch, or standalone?

Prepared 2026-12-15 while scaffolding the `gpufancontrol` proof of
concept. For: the decision of whether to fold manual NVIDIA fan
control into `gpuwatch` or keep it as a sibling utility.

## Context

`gpuwatch` is a Qt6/QML monitoring app:
- **Read-only** data model (`nvidia-smi` / `intel_gpu_top` / `rocm-smi`).
- Multi-vendor by design (NVIDIA / Intel iGPU / AMD).
- Works unprivileged — users run it in their own session.
- Distributed as a single binary via GitHub releases.

`gpufancontrol` (this workspace) needs:
- A **privileged** daemon (root-owned Xorg on `:1`).
- System-wide config files in `/etc/X11/`.
- `nvidia-settings` as a separate install.
- NVIDIA-only. Intel iGPUs have no user-controllable fan. AMD has
  `hwmon` `pwm1_enable`/`pwm1` without any of this.

## Scorecard

| Dimension | Integrate into `gpuwatch` | Keep separate |
|---|---|---|
| Install footprint | Drags `nvidia-settings`, root config files, a systemd system unit into gpuwatch's install story. Package no longer "drop the binary in `~/.local/bin`". | gpuwatch stays a user-space binary. gpufancontrol has its own install story for users who want writes. |
| Privilege model | gpuwatch currently runs unprivileged in the user session. Writing fan speeds needs root (or a polkit action). Split UI/daemon via DBus or SUID helper → significant complexity. | Clear boundary: gpuwatch reads, gpufancontrol writes. |
| Vendor fit | Fan control path differs wildly per vendor (X+Coolbits for NVIDIA, sysfs hwmon for AMD, nothing for Intel iGPU). Leaking vendor-specific plumbing into gpuwatch's unified model hurts its clarity. | Separate per-vendor tools already exist (nvfancontrol, amdgpu-fan, coolercontrol). gpufancontrol just picks the right one for the host. |
| Multi-host (SSH sources) | `gpuwatch`'s remote-source feature lets you watch another host's GPUs. Writing fan speed over SSH to a remote `gpufancontrol` is a nice composition if they stay separate. | Natural. gpuwatch tray can call `ssh host set-fan 2 95` via a button. |
| Build/test | gpuwatch tests run offscreen in CI (48/48). Adding root-privileged DBus/polkit paths needs root-in-CI and makes test matrix ugly. | gpufancontrol's test is a shell test that doesn't need root. |
| Omarchy distribution | Omarchy's "make-app" workflow expects a Qt6 binary + PKGBUILD. Pulling a system-level service in breaks that mold. | gpufancontrol's PKGBUILD is a system package (`etc/*`, systemd unit) — different `install=` scope from gpuwatch's. |
| UX | A slider inside the gpuwatch card is the *best* UX if you want a GUI. | A CLI with a `gpuwatch` link ("open Fan Control…") is adequate — nvidia-settings itself and `coolercontrol` already handle GUI. |
| User risk | A bug in gpuwatch now has the ability to stop a fan at 0% under load → fried card. Risk propagates to every gpuwatch user even if they only wanted monitoring. | Fan-killing bugs stay in the explicit opt-in tool. Monitoring users never installed the writer. |

## Recommendation

**Keep them separate.** Specifically:

1. **`gpufancontrol` is a system utility**, installed with sudo,
   running a root systemd service, shipped as its own PKGBUILD (later)
   or as the plain tarball + installer this repo gives.

2. **`gpuwatch` stays read-only in v0.x.** No fan writing from the
   tray. If the user wants fan control they install `gpufancontrol`
   and drive it from a terminal.

3. **Optional gpuwatch integration later** (v0.20+): one new button in
   the card's threshold dialog — *"Open fan control for this GPU…"* —
   that `QDesktopServices::openUrl` → `xdg-open` to either a locally
   installed `coolercontrol` GUI, or a terminal running
   `set-fan <index> <N>`. gpuwatch stays privilege-free; the launcher
   just delegates. Gated on `which set-fan || which coolercontrol`.

4. **Multi-vendor plan** (if we go beyond NVIDIA): gpufancontrol gets
   a `set-fan` that detects the GPU vendor and picks the right path —
   NV-CONTROL for NVIDIA, sysfs `pwm` for AMD, no-op for Intel. All
   behind the same CLI, so the gpuwatch delegate above still works.

## Open follow-ups for v0.1 of gpufancontrol

- Confirm the headless Xorg works on this host (install + smoke test).
- Decide whether to ship an `auto-fan.sh` curve watchdog or point the
  user at `nvfancontrol`.
- Decide Coolbits value: `28` (fan + powermizer + OC) vs `4` (fan
  only). Default to minimum privilege when we lock down for release.
- Package as an AUR PKGBUILD (`gpufancontrol-git`) OR as part of
  omarchy-pkgs.
