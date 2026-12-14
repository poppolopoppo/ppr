# PPR on OpenCode V2

The tracked `opencode.json` and `.opencode/commands/` define the shared workflow.
[AGENTS.md](../AGENTS.md) defines engineering requirements. OpenCode discovers
both `.agents/skills/` and `.opencode/skills/` automatically. Check the effective
catalog in a fresh session; a checkout, package cache or permission alone does
not prove a tool is available.

## Choosing a session

| Start with | Use for | Explicit command model |
|---|---|---|
| `/work <task>` | Bounded changes, tests, reproduction, summarizing logs | `opencode-go/deepseek-v4.1-flash#low` |
| `/expert <task>` | Ambiguous design, numerics, GPU synchronization, lifetime, hard regressions | `openai/gpt-6.3-astra#medium` |

These are foreground commands. They select a model for the command, not a
quota guard. Check the selected model before continuing: changing agents alone
does not reset it. Normal prompts retain the user's model choice. Exploration
explicitly delegated to `explore` uses Go; other unbound children may inherit
the parent model. `implement-team` is an explicit multi-model workflow.

For subscription use, connect OpenAI with **Sign in with ChatGPT**, and OpenCode
with the intended Go workspace. Check **Use balance** is off in the Go console
and check the account's extra usage settings. Stop when the intended route is
unavailable. The harness neither verifies entitlement nor changes billing.
Go's paid models share rolling, weekly and monthly limits.

Keep one task owner. For a long history, start a fresh session with the checkout
and revision, goal, constraints, changed paths, decisive observations, failed
hypotheses, remaining question and pending gates. Pass log paths, not transcripts.
Use `/plan` for verification planning, `/validate` for execution and `/review`
for a scoped review. These commands do not select a premium model.

## Recommended tools

- Native V2 file tools, Git and direct CodeGraph (`codemode: false` on the
  host's `codegraph` server). RTK is the only optional shell filter. Verify
  raw diagnostics and exit status; retain logs outside the source tree.
- Use the project skills for build, modules, HAL, allocators, concurrency,
  Slang, test updates, validation and review when applicable. Use Git planning,
  diagrams, debugging, profiling and asset skills only for their own tasks.
- Microsoft Learn is portable. Nsight Systems, Blender, Browse, CLion and
  platform tools are host integrations. Prefer native search for ordinary
  lookups. No extra repository packer, second indexer or lossy compressor.
- Warming is off; automatic compaction remains enabled. The project excludes
  Superpowers bootstrap and its bundled skills, and the Google-only Antigravity
  auth plugin. Their global installs are untouched. For an explicit local
  opt-in, enable the installed plugin by ID in the host overlay and verify the
  effective registry. Session archaeology is denied while Reflect is unavailable.

## Host integrations

Use the ignored `.opencode/opencode.jsonc` in **each checkout** for local setup,
or the user config for tools appropriate in all projects. Copy only working
entries. A project server definition replaces the full inherited entry.
Check the IDE's actual endpoint and paths before use. Grant external-directory
access only for the specific host paths needed.

```jsonc
{
  "$schema": "https://opencode.ai/config.json",
  "mcp": {
    "servers": {
      "clion": { "type": "remote", "url": "http://127.0.0.1:64362/stream" },
      "WinDbg": {
        "type": "local",
        "command": ["{env:LOCALAPPDATA}/Microsoft/WindowsApps/Microsoft.WinDbg_8wekyb3d8bbwe/DbgX.Mcp.Proxy.exe"],
        "timeout": { "catalog": 60000, "execution": 60000 }
      },
      "pix-mcp": {
        "type": "local", "command": ["local-services/pix/pix-mcp.exe"],
        "timeout": { "catalog": 60000, "execution": 60000 }
      },
      "searxng": {
        "type": "local", "command": ["node", ".opencode/node_modules/mcp-searxng/dist/cli.js"],
        "environment": { "SEARXNG_URL": "http://127.0.0.1:8080" }
      }
    }
  }
}
```

See [local services](../local-services/README.md) for Windows installation,
PIX capture deadlines and the optional SearXNG backend. Verify with
`opencode mcp list` from the intended checkout. Connectivity is not proof of
debugger attachment or successful capture.

## Comparing changes

Use matched scoped edits, cross-module investigations and performance diagnoses.
Hold revision, workload, hardware, cache state, model and effort constant when
comparing harnesses, then vary effort separately. Record accepted behavior,
gates, corrections, elapsed time, retries, tool output and provider usage.
Separate cached input, uncached input and output. Use actual allowance deltas
when available; do not infer savings from the context window or request counts.
