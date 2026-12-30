# Set up tgk on Linux

This guide installs tgk on a Linux machine with systemd: a desktop, a laptop or a server. The tools agents get (MCP and `tgk`), the per-chat permissions and the approval rules are the same as on macOS ([setup guide](setup.md)). What differs is how you, the owner, prove that a change comes from you:

| | macOS | Linux |
|---|---|---|
| Owner key | Secure Enclave key, Touch ID per signature | OpenSSH security key (FIDO2, for example a YubiKey), a touch per signature |
| Owner interface | Control Panel app | `tgk-owner` in a terminal |
| Worker identity | its user and its exact build (code signature) | its user only |
| Service | launchd | systemd, hardened |

Commands below are for bash or zsh. Read the [limits in the README](../README.md#limits-read-before-using) first: an agent running as your user can still read whatever your user can.

## Why a security key

Every approval and settings change is signed by your owner key, and the worker accepts nothing else. An agent running as your Linux user can read your files and drive your terminal, but it cannot touch a security key: the key signs only after a physical touch, and the worker refuses any security-key signature without that touch. That is the same guarantee Touch ID gives on a Mac.

Linux has no other common way to prove a person is present. A TPM key only checks a PIN, which an agent on your account could capture. If you have no security key, you can install an ordinary SSH key as a *weak* owner key, but only by asking for it explicitly (`--weak`, `TGK_WEAK=1`). A weak key needs no touch: any program running as you on the machine that holds it can sign approvals, and so can anything that reaches it through SSH agent forwarding. Use one only on a machine where no agents run, and never forward it.

One gap remains: a security key has no screen. An agent running as your user could alter what `tgk-owner` shows you, so you would approve something other than what you saw. The strongest setup is to run your agents as a [separate user](#3-install) (recommended) or to sign on another machine.

## What you need

- Linux with systemd (Ubuntu 24.04, Debian 12, Fedora 40 or newer, or similar), on x86-64 or ARM64.
- A FIDO2 security key, and OpenSSH 8.2 or newer (`ssh -V`).
- Your Telegram account's numeric user ID, an API ID and API hash from [my.telegram.org](https://my.telegram.org), the ID of a first chat (it can never be removed) and a new database key (`openssl rand -hex 32`, keep it in your password manager). See [What you need](setup.md#what-you-need) in the macOS guide for how to find each.

## 1. Build

Ubuntu or Debian:

```sh
sudo apt install build-essential cmake ninja-build gperf zlib1g-dev libssl-dev \
  libsqlite3-dev libsimdjson-dev acl openssh-client python3 git
git clone https://github.com/gradigit/tgk ~/tgk
cd ~/tgk
sh check.sh && sh native/build.sh
```

Fedora: `sudo dnf install gcc-c++ cmake ninja-build gperf zlib-devel openssl-devel sqlite-devel simdjson-devel acl openssh-clients python3 git`.

`check.sh` and `native/build.sh` build and run the tests; each prints a folder under `build/runs` with the full log. The first `native/build.sh` downloads and compiles TDLib, which takes a while. If you would rather not install build tools, build in the container in [linux/Dockerfile](../linux/Dockerfile).

## 2. Create your owner key

```sh
mkdir -m 700 ~/.tgk-owner
~/tgk/build/release/tgk-owner enroll ~/.tgk-owner/owner
```

Touch the key when it blinks. This creates `owner` (a handle that only works with your security key) and `owner.pub`. Add `--uv` to also require the key's PIN or fingerprint on every signature, or `--software` for a weak owner key without a security key (see the warning above; installing it then needs `TGK_WEAK=1`).

## 3. Install

With a separate user for your agents (recommended, a hard boundary between agents and your files):

```sh
sudo useradd --create-home agent
cd ~/tgk
sudo script/linux/install.sh "$USER" ~/.tgk-owner/owner agent
```

Or, with agents running as you: `sudo script/linux/install.sh "$USER" ~/.tgk-owner/owner`.

The script:
- creates the system user `tgk`, which holds your Telegram session;
- adds you (and `agent`) to its group, so you can reach its socket; the worker still checks which user each caller is;
- installs root-owned binaries in `/usr/local/libexec/tgk`;
- writes the systemd service `tgk` with your owner key pinned;
- raises `net.core.wmem_max`, so a whole reply always fits in a socket buffer;
- saves your settings in `~/.config/tgk/owner.env`.

Log out and back in, so the new group applies.

## 4. First start: log in to Telegram

The install script prints the exact command. It runs the worker once in your terminal as `tgk`:

```sh
sudo -u tgk /usr/local/libexec/tgk/td_pilot --prod-send-list /var/lib/tgk/worker.sock --client-uid AGENT_UID --owner-uid YOUR_UID --owner-key PIN
```

It asks the same questions as on macOS ([step 4](setup.md#4-first-start-log-in-to-telegram)): your user ID, the first chat, the API ID, `LIVE SEND`, the API hash and database key, `yes` to saving them for unattended restarts, then your phone number, the login code and your two-step password. When it prints `Visible test scopes: 1`, press Control-C.

Then start the service:

```sh
sudo systemctl enable --now tgk
```

It starts at boot and restarts after a crash. The service is hardened: no access to home folders, no new privileges, a read-only system, a system call filter, and network only.

## 5. Choose chats and permissions

`tgk-owner` is the Linux Control Panel. Load your settings once per shell:

```sh
set -a; . ~/.config/tgk/owner.env; set +a
alias tgk-owner=/usr/local/libexec/tgk/tgk-owner
```

Each command opens a signed session (one touch) and every change is signed again (one touch each).

| Control Panel | Terminal |
|---|---|
| Chat list, pending actions, agent requests | `tgk-owner status` |
| Approvals: approve or reject one by one | `tgk-owner review` (a group request lists every member it would add; an approval applies only to the request as shown) |
| See a sticker before approving it | `tgk-owner sticker ID ~/sticker` (it prints the image type), then open the file: the emoji label is set by the pack's author and can hide any picture |
| Add chats | `tgk-owner telegram-chats` to find IDs, then `tgk-owner do roster addas readonly team -1001234567890 0 30` (alias, chat ID, topic, days; `directed` for send after approval, `auto-10` for autonomous) |
| What agents can do in a chat | `tgk-owner mode team readonly`, `tgk-owner mode team approval`, `tgk-owner mode team autonomous 10` |
| History window | `tgk-owner do roster days team 90` (0 for all) |
| Remove a chat | `tgk-owner do roster remove team` |
| What agents can change | `tgk-owner do roster perm KEY LEVEL`, KEY one of `chats history sending autonomous edit delete forward schedule join groups`, LEVEL `0` off, `1` ask me, `2` allowed |
| Autonomous ceiling | `tgk-owner do roster ceiling 10` |
| Stop sending / resume | `tgk-owner do pilot stop`, `tgk-owner do pilot resume` |
| Replace the owner key | `tgk-owner enroll ~/.tgk-owner/owner2`, then `tgk-owner rotate ~/.tgk-owner/owner2` (add `--uv` if enrolled with `--uv`) |

Text from Telegram and from agents is shown with hidden, control and direction-changing characters escaped as `\u{...}`, so a message cannot look different from what will be sent, and cannot send escape sequences to your terminal.

## 6. Connect your agents

As the agent user (or as yourself without one):

```sh
claude mcp add --scope user tgk -- /usr/local/libexec/tgk/tgk-mcp /var/lib/tgk/worker.sock --service-uid $(id -u tgk)
mkdir -p ~/.claude/skills && cp -R ~/tgk/.agents/skills/tgk ~/.claude/skills/
```

Codex: `codex mcp add tgk -- /usr/local/libexec/tgk/tgk-mcp /var/lib/tgk/worker.sock --service-uid $(id -u tgk)`. Every tool is also on the command line:

```sh
/usr/local/libexec/tgk/tgk --socket /var/lib/tgk/worker.sock --service-uid $(id -u tgk) chats
```

The `--worker-cdhash` option is refused on Linux: Linux cannot pin a build of another process, so clients check only that the socket belongs to the `tgk` user.

## Remote owner

The worker only checks signatures, so you can sign anywhere. On a headless server, keep the security key on your laptop and forward your SSH agent:

```sh
ssh-add ~/.tgk-owner/owner   # on your laptop: load the key into your agent
ssh -A you@server
```

Then point `TGK_OWNER_KEY` on the server at the public key file (`owner.pub`); `ssh-keygen` signs through the forwarded agent and the touch happens on your laptop. Only do this with a security key: a forwarded agent can be used by any program running as you on the server, and with a security key it still cannot sign without your touch. Never forward a weak key.

## Update

```sh
cd ~/tgk
git pull && sh native/build.sh && script/linux/deploy.sh
```

Read what changed (`git log -p`) before deploying: the worker holds your Telegram session.

## Troubleshooting

- **Log:** `journalctl -u tgk -f`. **Running?** `systemctl status tgk`. **`tgk-owner`'s connections and commands:** `journalctl -t tgk-owner` (verbs and outcomes, no content; may need `sudo` or the `systemd-journal` group).
- **Diagnostic events:** `sudo tail /var/log/tgk/events.jsonl` (one JSON object per line; no message text) and TDLib's warnings in `/var/log/tgk/tdlib.log`. See [Diagnostics](operator-guide.md#diagnostics).
- **"Test login requires a foreground terminal" and the service failed:** it was started before the first login. Do step 4, then `sudo systemctl restart tgk`. It does not retry on its own, since a restart cannot log in.
- **"Telegram needs an interactive login":** `sudo systemctl stop tgk`, run the step 4 command again (it keeps your chats and saved secrets), Control-C, `sudo systemctl start tgk`.
- **"Socket send buffer is ... bytes" in the log:** `net.core.wmem_max` is too low; `sudo sysctl -p /etc/sysctl.d/90-tgk.conf`.
- **`tgk-owner` cannot reach the worker:** log out and in after install (group membership), and check the service is running.
- **Emergency stop:** `sudo systemctl stop tgk`.

## Uninstall

```sh
sudo systemctl disable --now tgk
sudo rm /etc/systemd/system/tgk.service /etc/sysctl.d/90-tgk.conf
sudo rm -r /usr/local/libexec/tgk /var/lib/tgk
sudo userdel tgk
rm -r ~/.tgk-owner ~/.config/tgk
claude mcp remove --scope user tgk
```

Then terminate the session in Telegram (Settings > Devices).
