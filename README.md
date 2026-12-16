# gpufancontrol

A desktop GUI and CLI for controlling NVIDIA GPU fan speeds on Linux + Wayland,
built for [Omarchy](https://omarchy.org/). One window per host; a slider per
GPU; or drive a remote machine over SSH.

![gpufancontrol icon](share/gpufancontrol.svg)

## Why

The NVIDIA proprietary driver gates fan control behind X11 NV-CONTROL. On a
Wayland desktop that means there's no way to set a fan speed from a normal
session: no sysfs `hwmon pwm`, no public NVML API. `gpufancontrol` runs a
headless Xorg on `:1` under a root systemd service, binds every GPU, and
exposes control through a tiny `set-fan` CLI. The GUI is an unprivileged
client of that CLI, local or over SSH.

## Install (on a host with NVIDIA GPUs)

```sh
# 1. The system-level backend: headless Xorg, Coolbits, set-fan CLI.
sudo system/install.sh

# 2. The desktop GUI.
cmake -S . -B build && cmake --build build -j
cmake --install build --prefix ~/.local
```

`~/.local/bin` must be on your `$PATH`. The GUI appears in the Omarchy app
launcher (`Super + Space`) as "GPU Fan Control".

## Install (on a host without NVIDIA GPUs, as a remote control panel)

Only step 2 above. Then edit `~/.config/gpufancontrol/hosts.json` to add the
host whose fans you want to drive:

```json
{
  "hosts": [
    {"name": "this machine", "kind": "local"},
    {"name": "b550", "kind": "ssh", "target": "user@omarchy-b550.example.net"}
  ],
  "activeIndex": 1
}
```

Authentication goes through your SSH agent — no password prompts, so configure
a key-based login first.

## Shortcuts

| Key   | Action                           |
|-------|----------------------------------|
| Space | Refresh readings                 |
| ?     | Show or hide the shortcuts       |
| Q     | Quit                             |

## Reversal

```sh
sudo systemctl disable --now gpufancontrol-xorg.service
sudo rm /etc/systemd/system/gpufancontrol-xorg.service \
        /etc/X11/xorg.conf.d/20-nvidia-coolbits.conf \
        /etc/X11/gpufancontrol.conf \
        /usr/local/bin/set-fan
sudo systemctl daemon-reload
xargs rm < build/install_manifest.txt   # the GUI, from ~/.local
```

## License

MIT. See [LICENSE](LICENSE).
