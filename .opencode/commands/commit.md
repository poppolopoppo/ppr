---
description: Plan atomic commits, fast-path by default, commit after single yes.
---

Use the `git-commit-planner` skill. Fast-path is the
default: inline split, PPR messages, single `yes`, direct `git commit`.
Full verified replay applies only over-cap on explicit request.

Scope: $ARGUMENTS

```text
/commit
/commit lib/engine/core/memory
/commit lib/engine/core/Core.Memory.cppm
```
