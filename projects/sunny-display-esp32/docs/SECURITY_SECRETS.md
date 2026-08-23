# Sunny Display — Secrets Handling

> **This is Sunny's implementation of a broader, cross-project rule.**
> The global policy lives in `~/.claude/CLAUDE.md` under
> **NETWORKED CODE SECURITY RULE** and applies to every project involving Wi-Fi,
> LAN, internet, APIs, cloud, OTA, SSH, webhooks, databases, servers, remote
> devices, CI/CD or third-party services. This document is the Sunny-specific
> layer, not a Sunny-specific invention.

## The principle

> Credentials are never ordinary configuration. Real passwords, tokens, keys and
> authentication secrets stay in local/private secret storage and out of source
> control, logs, documentation, prompts, screenshots, reports, releases and
> public artifacts. Before publishing network-connected code, explicitly audit
> for accidental credential exposure. If a secret leaks, treat it as compromised
> and rotate/revoke it.

## Sunny's convention

| file | status | contents |
|---|---|---|
| `include/secrets.h` | **gitignored, never committed** | real local Wi-Fi/OTA values |
| `include/secrets.h.example` | **committed** | placeholders only |

Setup, once per development machine:

```bash
cd projects/sunny-display-esp32
cp include/secrets.h.example include/secrets.h
# edit include/secrets.h with local values
```

Enforcement is proven with Git, not by reading `.gitignore`:

```bash
git check-ignore -v include/secrets.h        # must report a match
git check-ignore    include/secrets.h.example # must NOT match
```

## Sunny-specific rules

- **No fallback credentials anywhere in source.** An OTA-enabled build with no
  `secrets.h` must fail with a clear compile-time error pointing at the example
  file — it must never silently join a default network.
- **Never print credentials** through `Serial.print*`, `ESP_LOG*`, LVGL logs,
  debug dumps, Wi-Fi diagnostics or OTA diagnostics. Logging `connected`,
  `IP: 192.168.x.x` and `RSSI` is fine; logging the password never is. Treat the
  SSID as low-sensitivity but do not repeat it needlessly in reports or docs.
- **OTA authentication**, if added, uses the same local-only convention
  (`SUNNY_OTA_PASSWORD` in `secrets.h`), never a hardcoded literal.
- **Runtime user-entered Wi-Fi**, if a setup UI is ever added, goes to ESP32
  **NVS/Preferences** — never into generated source. Model:
  developer bootstrap -> gitignored `secrets.h`; user-entered network -> NVS.
- **USB recovery flashing is preserved permanently**, independent of OTA.

## Incident/evidence bundles

Our debugging workflow preserves ELF, BIN, source snapshots, serial logs,
screenshots and notes (see `ANIMATION_RENDERING_LESSONS.md` §13). Before
archiving or sharing any bundle, check text artifacts for credentials. Redact
secrets while preserving forensic value, and record that a redaction occurred
**without** reproducing the value.

## Audit before commit/tag/push

For any credentials-related or network work, inspect `git status`, `git diff`,
`git diff --cached`, scan staged/new files for credential markers, and state
explicitly:

```text
real secrets detected in staged/public files: NONE
```

## Status at the time of writing

- Historical exposure scan of the full DBCODE Git history: **none detected**.
- `include/secrets.h` does not yet exist; the user supplies it locally when OTA
  connectivity testing begins.
- No Wi-Fi or OTA code exists in either the Display or Body project yet.

See also: [`OTA_WORKFLOW.md`](OTA_WORKFLOW.md).
