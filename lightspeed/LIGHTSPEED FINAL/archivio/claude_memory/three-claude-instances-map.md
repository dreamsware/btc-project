---
name: three-claude-instances-map
description: "The machine landscape — alpha reasons, btc builds the puzzles, dualserver does trading; don't attribute one machine's setup or findings to another"
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T20:59:24.429Z
---

Willy runs several machines, three of them with a connected Claude Code instance, each on a
different job. Confusing them has already produced one wrong document.

| Name | Address | Role |
|---|---|---|
| **alpha** | `DESKTOP-FRFEE2V`, 192.168.1.222 | Willy's main PC. **This instance.** Analysis and reasoning on Lightspeed. **Cannot build**: no CUDA toolkit, no g++, no WSL distro. No plugins, no local MCP, no custom skills — the leanest of the three. |
| **btc** | 192.168.1.156 (inferred) | The puzzle box: builds and runs Lightspeed, RTX 3080. **Hosts the `Condivisa` share**, which it sees locally as `/srv/condivisa`. Seen once as hostname `dreamsware-btc8A`; the name does not resolve over the network (Linux Samba registers only WORKGROUP). |
| **dualserver** | `dreamsware-dualserver`, 192.168.1.14 | **Trading project, not Lightspeed.** 17 plugins, 3 user skills (`crypto-review`, `bug-hunter`, `security-audit`), local MCP `trading-system` and `cashcarry-system`, `model: "opus[1m]"`. Mounts the share at `/mnt/share`. |

Others exist but are not connected.

**This resolves the `/srv/condivisa` vs `/mnt/share` argument:** both are right. It is the same
folder seen from two machines — local path on btc, CIFS mount on dualserver. Neither is a mistake.

**`update_risposta_box.txt` on the share was written by dualserver (trading), not by btc** — the two
trading MCPs give it away. Its *technical* findings about Lightspeed hold, because they came from
the real `run48.log` on the share (see [[dp-export-buffer-starves-wilds]]). Its *inventory* describes
the trading machine and must not be assumed true of btc, whose plugin/skill set has never been
censused.

Practical consequences:

- Before claiming a machine lacks something, census it there: `/plugin`,
  `ls ~/.claude/skills/`, `cat ~/.claude/settings.json`.
- `model: "opus[1m]"` — the `[1m]` suffix selects the 1M-token context window. It is the alias
  *plus* the big window, so strictly better than plain `"opus"`. Never overwrite it with `"opus"`.
- Claude Code indexes memory by the project **path**, so each machine keeps its own local memory
  directory for Lightspeed. The mirror on the share is not an optimisation, it is the **only** link
  between them. Keep mount points stable or a further memory directory appears. See
  [[memory-master-is-the-share]].
