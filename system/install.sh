#!/usr/bin/env bash
# gpufancontrol/install.sh — one-shot installer, needs sudo.
#
# What it does:
#   1. Installs nvidia-settings (xorg-server is already present).
#   2. Drops the Coolbits OutputClass into /etc/X11/xorg.conf.d/.
#   3. Drops the headless Xorg config at /etc/X11/gpufancontrol.conf.
#   4. Installs & starts the gpufancontrol-xorg.service unit (DISPLAY=:1).
#   5. Installs the `set-fan` CLI into /usr/local/bin.
#   6. Tests GPU 2 → 50% → auto to prove it works.

set -euo pipefail
cd "$(dirname "$0")"

RED=$'\033[1;31m'; GRN=$'\033[1;32m'; YEL=$'\033[1;33m'; RST=$'\033[0m'
step() { echo "${YEL}==>${RST} $*"; }
ok()   { echo "${GRN}OK${RST}  $*"; }
err()  { echo "${RED}ERR${RST} $*" >&2; }

(( EUID == 0 )) || { err "Run with sudo. (sudo ./install.sh)"; exit 1; }

step "1. Install nvidia-settings"
# Detect the host's package manager so this installer works on Arch,
# Debian/Ubuntu, Fedora, openSUSE and anything close to them. If
# nvidia-settings is already on PATH we skip install entirely — some
# distros ship it as part of the driver package, not a separate one.
if command -v nvidia-settings &>/dev/null; then
    :  # already there
elif command -v pacman &>/dev/null; then
    pacman -Q nvidia-settings &>/dev/null || pacman -S --noconfirm nvidia-settings
elif command -v apt-get &>/dev/null; then
    DEBIAN_FRONTEND=noninteractive apt-get update
    DEBIAN_FRONTEND=noninteractive apt-get install -y nvidia-settings
elif command -v dnf &>/dev/null; then
    # Fedora/RHEL: nvidia-settings ships under RPM Fusion's nvidia bundle
    # (`xorg-x11-drv-nvidia`); try the bare name first, fall back to the
    # cuda-friendly name that some setups use.
    dnf install -y nvidia-settings || dnf install -y xorg-x11-drv-nvidia-cuda-libs
elif command -v zypper &>/dev/null; then
    zypper --non-interactive install nvidia-settings || zypper --non-interactive install x11-video-nvidiaG06
else
    err "No known package manager (pacman/apt-get/dnf/zypper) found and nvidia-settings is not on PATH."
    err "Install nvidia-settings for your distro and re-run."
    exit 1
fi
ok "nvidia-settings present"

step "2. Install Coolbits OutputClass drop-in"
install -m 0644 etc/20-nvidia-coolbits.conf /etc/X11/xorg.conf.d/20-nvidia-coolbits.conf
ok "/etc/X11/xorg.conf.d/20-nvidia-coolbits.conf"

step "3. Install stand-alone headless Xorg config"
install -m 0644 etc/xorg.gpufancontrol.conf /etc/X11/gpufancontrol.conf
mkdir -p /etc/X11/gpufancontrol.conf.d
ok "/etc/X11/gpufancontrol.conf"

step "4. Install & start headless Xorg service"
install -m 0644 systemd/gpufancontrol-xorg.service /etc/systemd/system/gpufancontrol-xorg.service
systemctl daemon-reload
systemctl enable --now gpufancontrol-xorg.service
sleep 2
if systemctl is-active --quiet gpufancontrol-xorg.service; then
    ok "gpufancontrol-xorg.service is active"
else
    err "gpufancontrol-xorg.service failed to start:"
    systemctl status --no-pager gpufancontrol-xorg.service | sed 's/^/    /'
    journalctl -u gpufancontrol-xorg.service -n 30 --no-pager | sed 's/^/    /'
    exit 2
fi

step "5. Install set-fan CLI"
install -m 0755 scripts/set-fan /usr/local/bin/set-fan
ok "/usr/local/bin/set-fan"

step "5b. Install sudoers drop-in so the GUI can call set-fan without a password"
install -m 0440 etc/sudoers.d/gpufancontrol /etc/sudoers.d/gpufancontrol
if ! visudo -cf /etc/sudoers.d/gpufancontrol >/dev/null; then
    rm /etc/sudoers.d/gpufancontrol
    die "sudoers drop-in failed visudo validation"
fi
ok "/etc/sudoers.d/gpufancontrol (members of wheel can run set-fan)"

step "6. Verify NV-CONTROL is reachable on :1"
if DISPLAY=:1 XAUTHORITY=/root/.Xauthority nvidia-settings -t -q gpus &>/dev/null; then
    ok "nvidia-settings can talk to the headless Xorg"
else
    err "nvidia-settings can't reach DISPLAY=:1 — check journalctl -u gpufancontrol-xorg"
    exit 3
fi

step "7. Smoke test on GPU 2 (3060b): 50% for 8 s, then auto"
/usr/local/bin/set-fan 2 50
sleep 8
nvidia-smi --query-gpu=index,fan.speed,temperature.gpu --format=csv -i 2
/usr/local/bin/set-fan 2 auto
ok "Smoke test passed. Use: set-fan 2 95  |  set-fan --all 60  |  set-fan 2 auto"
