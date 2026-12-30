#!/bin/sh
# Runs inside the systemd container as root. /repo is the checkout with a
# finished Linux build (build/native, build/release).
set -eu
fail() { echo "FAIL: $*"; exit 1; }
# Only what the install needs, readable by every test user.
rm -rf /work && mkdir -p /work/build/native /work/build/release
cp -a /repo/script /work/
cp /repo/build/native/td_pilot /repo/build/native/td_lifecycle /work/build/native/
cp /repo/build/release/tgk-mcp /repo/build/release/tgk /repo/build/release/tgk-owner /work/build/release/
chmod -R a+rX /work && cd /work
id owner >/dev/null 2>&1 || useradd -m owner
id agent >/dev/null 2>&1 || useradd -m agent
# Owner key from OpenSSH's software security key (touch flag set).
runuser -u owner -- env SSH_SK_PROVIDER=/usr/local/lib/sk-dummy.so sh -c \
  'rm -rf ~/.tgk-owner; mkdir -m 700 ~/.tgk-owner && /work/build/release/tgk-owner enroll ~/.tgk-owner/owner' > /tmp/pin
grep -q '^[0-9a-f]' /tmp/pin || fail "enroll did not print a security-key pin: $(cat /tmp/pin)"

sh script/linux/install.sh owner /home/owner/.tgk-owner/owner agent > /tmp/install.out
grep -q 'net.core.wmem_max' /etc/sysctl.d/90-tgk.conf || fail "no sysctl file"
[ "$(stat -c '%U %G %a' /var/lib/tgk)" = "tgk tgk 710" ] || fail "state folder: $(stat -c '%U %G %a' /var/lib/tgk)"
[ "$(stat -c '%U %a' /usr/local/libexec/tgk/td_pilot)" = "root 755" ] || fail "binaries not root-owned"
id -nG owner | grep -qw tgk || fail "owner not in group"
id -nG agent | grep -qw tgk || fail "agent not in group"
env=/home/owner/.config/tgk/owner.env
[ "$(stat -c '%U %a' $env)" = "owner 600" ] || fail "owner.env: $(stat -c '%U %a' $env)"
grep -q "TGK_WORKER_UID=$(id -u tgk)" $env || fail "owner.env worker uid"
grep -q -- "--client-uid $(id -u agent) --owner-uid $(id -u owner) --owner-key $(cat /tmp/pin)" /etc/systemd/system/tgk.service || fail "unit arguments"
systemd-analyze verify /etc/systemd/system/tgk.service || fail "unit does not verify"
[ "$(systemctl show -p Nice --value tgk)" = "-5" ] || fail "worker priority: $(systemctl show -p Nice --value tgk)"
echo "security score: $(systemd-analyze security tgk.service --no-pager 2>/dev/null | tail -1)"

# Never logged in to Telegram: the worker must start under the hardening,
# say it needs the terminal login, and stay stopped (no restart loop).
systemctl start tgk || true
sleep 35
state=$(systemctl show -p ActiveState,ExecMainStatus,NRestarts tgk | tr '\n' ' ')
echo "service before first login: $state"
journalctl -u tgk --no-pager | tail -3
journalctl -u tgk --no-pager | grep -q 'requires a foreground terminal' || fail "no first-login message"
echo "$state" | grep -q 'ActiveState=failed' || fail "service should be stopped"
echo "$state" | grep -q 'ExecMainStatus=2' || fail "unexpected exit status"
echo "$state" | grep -q 'NRestarts=0' || fail "service restarted in a loop"

# TDLib itself under the unit's exact hardening (MemoryDenyWriteExecute,
# system call filter, namespaces).
sed -e 's|^ExecStart=.*|ExecStart=/work/build/native/td_lifecycle|' -e 's/^Type=.*/Type=oneshot/' \
    -e '/^Restart/d' -e 's/^StateDirectory=.*/StateDirectory=tgk-probe/' \
    -e 's/^ProtectHome=.*/ProtectHome=no/' \
    /etc/systemd/system/tgk.service > /etc/systemd/system/tgk-probe.service
systemctl daemon-reload
systemctl start tgk-probe || true
journalctl -u tgk-probe --no-pager | tail -3
[ "$(systemctl show -p Result --value tgk-probe)" = success ] || fail "TDLib failed under the hardening"
# The priority applies to the process under the hardening, not just the unit.
sed -e 's|^ExecStart=.*|ExecStart=/usr/bin/nice|' -e 's/^Type=.*/Type=oneshot/' -e '/^Restart/d' \
    -e 's/^StateDirectory=.*/StateDirectory=tgk-nice/' /etc/systemd/system/tgk.service > /etc/systemd/system/tgk-nice.service
systemctl daemon-reload
systemctl start tgk-nice || true
[ "$(journalctl -u tgk-nice --no-pager -o cat | grep -x -- '-5' | head -1)" = "-5" ] || fail "worker priority not applied: $(journalctl -u tgk-nice --no-pager -o cat | tail -2)"
echo "PASS: install, unit, stopped before first login, TDLib under hardening, priority -5"
