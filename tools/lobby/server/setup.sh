#!/usr/bin/env bash
# One-time setup of a fresh Ubuntu 24.04 VPS for the lobby, with the basics for running a small
# public server safely. Run as root, from a folder holding this script, nbalobby.c and
# nbalobby.service:
#
#   bash setup.sh prepare USER   # updates, firewall, fail2ban, auto-updates, swap, the lobby,
#                                # and a sudo user USER with root's SSH keys
#   (check that `ssh USER@server` works from your own machine)
#   bash setup.sh lockdown       # then: SSH by key only, no root login
#
# Kept in two steps so a mistake can't lock you out: lockdown refuses to run until USER has keys.
# If you ever do get locked out, the provider's web console (Console/VNC) still works.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }

prepare() {
  local user=$1
  export DEBIAN_FRONTEND=noninteractive
  echo "== updates"
  apt-get update -qq
  apt-get upgrade -y -qq
  apt-get install -y -qq ufw fail2ban unattended-upgrades gcc libc6-dev >/dev/null

  echo "== automatic security updates"
  cat > /etc/apt/apt.conf.d/20auto-upgrades <<'EOF'
APT::Periodic::Update-Package-Lists "1";
APT::Periodic::Unattended-Upgrade "1";
EOF
  # reboot for kernel updates when needed, at a quiet hour (UTC)
  cat > /etc/apt/apt.conf.d/52unattended-reboot <<'EOF'
Unattended-Upgrade::Automatic-Reboot "true";
Unattended-Upgrade::Automatic-Reboot-Time "09:00";
EOF

  echo "== user $user (sudo, root's SSH keys)"
  id "$user" >/dev/null 2>&1 || adduser --disabled-password --gecos "" "$user"
  usermod -aG sudo "$user"
  echo "$user ALL=(ALL) NOPASSWD:ALL" > "/etc/sudoers.d/90-$user"
  chmod 440 "/etc/sudoers.d/90-$user"
  install -d -m 700 -o "$user" -g "$user" "/home/$user/.ssh"
  install -m 600 -o "$user" -g "$user" /root/.ssh/authorized_keys "/home/$user/.ssh/authorized_keys"

  echo "== firewall: SSH and the lobby only"
  ufw default deny incoming >/dev/null
  ufw default allow outgoing >/dev/null
  ufw allow OpenSSH >/dev/null
  ufw allow 7660/udp comment 'nbalobby' >/dev/null
  ufw --force enable >/dev/null
  ufw status verbose

  echo "== fail2ban: ban addresses that keep failing SSH logins"
  cat > /etc/fail2ban/jail.local <<'EOF'
[sshd]
enabled = true
backend = systemd
maxretry = 5
bantime = 1h
EOF
  systemctl enable --now fail2ban >/dev/null
  systemctl restart fail2ban

  echo "== 1 GB swap file"
  if [ ! -f /swapfile ]; then
    fallocate -l 1G /swapfile && chmod 600 /swapfile && mkswap /swapfile >/dev/null && swapon /swapfile
    echo '/swapfile none swap sw 0 0' >> /etc/fstab
  fi

  echo "== the lobby"
  gcc -O2 -Wall -o /usr/local/bin/nbalobby "$here/nbalobby.c"
  install -m 644 "$here/nbalobby.service" /etc/systemd/system/nbalobby.service
  systemctl daemon-reload
  systemctl enable --now nbalobby >/dev/null
  systemctl restart nbalobby
  sleep 1
  systemctl --no-pager --lines=3 status nbalobby
  echo
  echo "Done. Now check from your own machine that this works without a password:"
  echo "  ssh $user@$(hostname -I | awk '{print $1}')"
  echo "and then run: bash setup.sh lockdown"
}

lockdown() {
  local users
  users=$(getent group sudo | cut -d: -f4)
  local ok=0
  for u in ${users//,/ }; do [ -s "/home/$u/.ssh/authorized_keys" ] && ok=1; done
  [ "$ok" = 1 ] || { echo "no sudo user with SSH keys yet: run prepare first"; exit 1; }
  echo "== SSH: keys only, no root login"
  cat > /etc/ssh/sshd_config.d/00-hardening.conf <<'EOF'
PasswordAuthentication no
KbdInteractiveAuthentication no
PermitRootLogin no
MaxAuthTries 3
EOF
  sshd -t
  systemctl reload ssh
  echo "Done: sign in as your sudo user with your key from now on (root can't sign in over SSH)."
}

case "${1:-}" in
  prepare) [ -n "${2:-}" ] || { echo "usage: setup.sh prepare USER"; exit 1; }; prepare "$2" ;;
  lockdown) lockdown ;;
  *) echo "usage: setup.sh prepare USER | setup.sh lockdown"; exit 1 ;;
esac
