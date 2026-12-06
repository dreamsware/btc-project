---
name: btc-ssh-access
description: "How alpha reaches btc over SSH — key path, username, and the sudo limitation"
metadata: 
  node_type: memory
  type: reference
  originSessionId: af4cb36a-564f-4a8a-9fb1-982f997fa66c
  modified: 2026-08-30T14:01:50.545Z
---

Set up 2026-08-30 so alpha can work on btc directly instead of dictating commands.

```
ssh -i "$env:USERPROFILE\.ssh\btc_key" dreamsware@192.168.1.156
```

- User on btc is **`dreamsware`**, hostname `dreamsware-btc8A`.
- Key is `~/.ssh/btc_key` on alpha (ed25519, no passphrase), public half authorized in
  `~dreamsware/.ssh/authorized_keys` on btc.
- **`sudo` still asks for a password** — there is no NOPASSWD rule. Anything needing root
  has to go through a script Willy runs at the console, so write it to
  `\\192.168.1.156\Condivisa\` (btc sees it as `/srv/condivisa/`) and have him run
  `bash /srv/condivisa/<name>.sh`.

**Two gotchas that cost time:**

Scripts written from Windows must be converted to LF or bash fails with
`$'\r': comando non trovato`, and a UTF-8 BOM makes the first line fail with
`﻿echo: comando non trovato`. Write with
`[System.IO.File]::WriteAllText($path, ($txt -replace "\r\n","\n"), (New-Object System.Text.UTF8Encoding $false))`.

Passing a heredoc straight to `ssh` lets the local shell mangle parentheses; pipe the
script into `ssh ... "bash -s"` instead.

`/boot/grub/grub.cfg` is not world-readable, so any check that greps it needs root.

See [[btc-boot-failure-and-v11-12-backup]] and [[three-claude-instances-map]].
