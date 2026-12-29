#!/bin/sh
# Runs inside the systemd container as root. /repo is the checkout with a
# finished Linux build (build/native, build/release).
set -eu
fail() { echo "FAIL: $*"; exit 1; }
# Only what the install needs, readable by every test user.
rm -rf /work && mkdir -p /work/build/native /work/build/release
cp -a /repo/script /work/
cp /repo/build/native/td_pilot /repo/build/native/td_lifecycle /work/build/native/
cp /repo/build/release/tgairlock /repo/build/release/tg /repo/build/release/tgairlock-owner /work/build/release/
chmod -R a+rX /work && cd /work
id owner >/dev/null 2>&1 || useradd -m owner
id agent >/dev/null 2>&1 || useradd -m agent
# Owner key from OpenSSH's software security key (touch flag set).
runuser -u owner -- env SSH_SK_PROVIDER=/usr/local/lib/sk-dummy.so sh -c \
  'rm -rf ~/.tgairlock-owner; mkdir -m 700 ~/.tgairlock-owner && /work/build/release/tgairlock-owner enroll ~/.tgairlock-owner/owner' > /tmp/pin
grep -q '^[0-9a-f]' /tmp/pin || fail "enroll did not print a security-key pin: $(cat /tmp/pin)"

sh script/linux/install.sh owner /home/owner/.tgairlock-owner/owner agent > /tmp/install.out
grep -q 'net.core.wmem_max' /etc/sysctl.d/90-tgairlock.conf || fail "no sysctl file"
[ "$(stat -c '%U %G %a' /var/lib/tgairlock)" = "tgairlock tgairlock 710" ] || fail "state folder: $(stat -c '%U %G %a' /var/lib/tgairlock)"
[ "$(stat -c '%U %a' /usr/local/libexec/tgairlock/td_pilot)" = "root 755" ] || fail "binaries not root-owned"
id -nG owner | grep -qw tgairlock || fail "owner not in group"
id -nG agent | grep -qw tgairlock || fail "agent not in group"
env=/home/owner/.config/tgairlock/owner.env
[ "$(stat -c '%U %a' $env)" = "owner 600" ] || fail "owner.env: $(stat -c '%U %a' $env)"
grep -q "TGAIRLOCK_WORKER_UID=$(id -u tgairlock)" $env || fail "owner.env worker uid"
grep -q -- "--client-uid $(id -u agent) --owner-uid $(id -u owner) --owner-key $(cat /tmp/pin)" /etc/systemd/system/tgairlock.service || fail "unit arguments"
systemd-analyze verify /etc/systemd/system/tgairlock.service || fail "unit does not verify"
echo "security score: $(systemd-analyze security tgairlock.service --no-pager 2>/dev/null | tail -1)"

# Never logged in to Telegram: the worker must start under the hardening,
# say it needs the terminal login, and stay stopped (no restart loop).
systemctl start tgairlock || true
sleep 35
state=$(systemctl show -p ActiveState,ExecMainStatus,NRestarts tgairlock | tr '\n' ' ')
echo "service before first login: $state"
journalctl -u tgairlock --no-pager | tail -3
journalctl -u tgairlock --no-pager | grep -q 'requires a foreground terminal' || fail "no first-login message"
echo "$state" | grep -q 'ActiveState=failed' || fail "service should be stopped"
echo "$state" | grep -q 'ExecMainStatus=2' || fail "unexpected exit status"
echo "$state" | grep -q 'NRestarts=0' || fail "service restarted in a loop"

# TDLib itself under the unit's exact hardening (MemoryDenyWriteExecute,
# system call filter, namespaces).
sed -e 's|^ExecStart=.*|ExecStart=/work/build/native/td_lifecycle|' -e 's/^Type=.*/Type=oneshot/' \
    -e '/^Restart/d' -e 's/^StateDirectory=.*/StateDirectory=tgairlock-probe/' \
    -e 's/^ProtectHome=.*/ProtectHome=no/' \
    /etc/systemd/system/tgairlock.service > /etc/systemd/system/tgairlock-probe.service
systemctl daemon-reload
systemctl start tgairlock-probe || true
journalctl -u tgairlock-probe --no-pager | tail -3
[ "$(systemctl show -p Result --value tgairlock-probe)" = success ] || fail "TDLib failed under the hardening"
echo "PASS: install, unit, stopped before first login, TDLib under hardening"
