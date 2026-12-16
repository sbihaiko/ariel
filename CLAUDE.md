# CLAUDE.md

Guidance for agents in this repository. Rules and pointers only.

## Purpose

ariel: a PS5 payload shell, forked from shsrv, that lets an AI agent inspect the console, install and run payloads, and recover from crashes safely (see README.md). Everything written is in one language; see the ADRs.

## Layout

```
CLAUDE.md   this file: rules and pointers (AGENTS.md links here)
GLOSSARY.md  domain terms
docs/adr/   decisions; index in docs/adr/README.md
docs/agents/ issue tracker, triage labels, domain-doc rules
```

## Rules

- **ADRs are guides, not locks** ([ADR-0000](docs/adr/0000-adrs-are-guides.md)). Guard: None yet. This rule is a draft until a named guard test exists.
- **A failing gate is a defect; a gate is a stop condition** ([ADR-0001](docs/adr/0001-a-failing-gate-is-a-defect.md)). Guard: None yet. This rule is a draft until a named guard test exists.
- **A red test is fixed, whoever broke it** ([ADR-0002](docs/adr/0002-a-red-test-is-fixed.md)). Guard: None yet. This rule is a draft until a named guard test exists.
- **Commits and pushes are automatic** ([ADR-0003](docs/adr/0003-commits-and-pushes-are-automatic.md)). Guard: None yet. This rule is a draft until a named guard test exists.
- **Everything written is English** ([ADR-0004](docs/adr/0004-language-of-the-record.md)). Guard: None yet. This rule is a draft until a named guard test exists.
- **Where decisions go** ([ADR-0005](docs/adr/0005-where-decisions-go.md)). Guard: None yet. This rule is a draft until a named guard test exists.
- **The gate is one command: `sh tools/gate.sh`** ([ADR-0015](docs/adr/0015-the-gate-is-one-command.md)). It names `payload:` and `hostbuild:` on their own lines; never write `make clean all && …` as an acceptance command. Guard: `tools/test-gate.sh`.

## Storage map

The console mounts removable drives as `/mnt/usb0`..`/mnt/usb7` in an order that changes between boots. It cannot hold symlinks: `symlinkat` answers `EOPNOTSUPP` and `readlinkat` answers `ENOSYS`. `/data/storages.map` on the console's internal storage names each drive by size. The boot payload `bundles/storage_map/storage_map.c` (`storage_map.elf`) reads the map on boot.

- **Recover the map at the start of a session.** Read `/data/storages.map` from the console before talking about drives or hubs. Use anonymous FTP on port 2121 (`RETR /data/storages.map`), or send `cat /data/storages.map` on raw shell port 2323. The file header carries the hub names and the lines carry the drive nicknames. Use those nicknames in the conversation.
- **Never commit the map to git.** `/data/storages.map`, its nicknames, sizes, mounts and hub names stay on the console only. Do not copy them into docs, comments, tests or commit messages; repo examples use placeholders such as `DRV-A`.
- **Format.** Each entry line is `<nickname> <size_gb> <last_dev>`. `size_gb` is the decimal volume size from `statfs`; the payload matches a line to the volume within 2%. `last_dev` is the mount the drive had on the last run; the payload updates that column in place. Lines whose first character is `#` are comments.
- **On a mount change,** the payload rewrites `/mnt/usb<n>` tokens in the RetroArch/ES-DE files (`config/retroarch.cfg`, `es_settings.xml`, `es_systems.xml`, `playlists/*.lpl`), `/data/prosperoeden/config/prosperoeden.json` and `/data/eglantineps5/config/eglantineps5.json`. It logs each run to `/data/storage-map.log`. Manual re-run: `storage_map.elf` via shell 2323.
- The host acceptance test is `hostbuild/tests/storage_map_test.py`.

## Atari pad mapping

`octet` binds each Atari virtual DualSense pad to a local PS5 user by name. It rewrites the RetroArch Stella remap file when the signed-in user order changes. The console's internal storage holds the authoritative document: `/data/octet/mapping.md`. It names the slots, controllers, PS5 users, USB port paths and Stella core ports.

- **Recover the document at the start of a session.** Read `/data/octet/mapping.md` from the console before talking about Atari pads, PS5 users or Stella players. Use anonymous FTP on port 2121 (`RETR /data/octet/mapping.md`), or send `cat /data/octet/mapping.md` on raw shell port 2323. The file also lists commands to read the log and the remap file.
- **Use it in the terminal.** Set `<console-ip>` to the console address. Read the document with:
  ```
  python3 -I -c 'import ftplib,sys; f=ftplib.FTP(); f.connect("<console-ip>",2121); f.login(); f.retrbinary("RETR /data/octet/mapping.md", sys.stdout.buffer.write); f.quit()'
  ```
  Or on the raw shell: `printf 'cat /data/octet/mapping.md\n' | nc <console-ip> 2323`. Use the document's slot, controller, user and player terms in the conversation.
- **Live state.** Read `/data/octet/octet.log` for lines `slot N: device ... bound to user ...`, `user "..." not found`, and `remap: Stella users ...`. Read `/data/octet/config` for the Atari layout setting. The settings page is `http://<console-ip>:8090/`. The remap file is `/data/homebrew/PPSA99169-4.0.0-beta-4.zip-app/config/remaps/Stella/Stella.rmp`.
- **Never commit the console mapping to git.** `/data/octet/mapping.md`, its user names, USB port paths and current bindings stay on the console only. Do not copy them into docs, comments, tests or commit messages.

## Where decisions go

- A durable engineering decision: an ADR in `docs/adr/`.
- A decision for one ticket: a comment on that ticket.
- A one-off fact or grant: a memory file. `MEMORY.md` is the index.
- Anything else: the commit message.

## Agent skills

### Issue tracker

Issues live in GitHub Issues for sbihaiko/ariel, via the `gh` CLI. See `docs/agents/issue-tracker.md`.

### Triage labels

The five default labels: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: one `GLOSSARY.md` and `docs/adr/` at the repo root. See `docs/agents/domain.md`.
