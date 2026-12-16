import { execFile } from "node:child_process"
import { homedir } from "node:os"
import { join } from "node:path"
import { promisify } from "node:util"
import { withIndexWriter } from "../lib/clice.mjs"

const run = promisify(execFile)
const actions = ["file", "function", "class", "hierarchy", "coupling", "diff", "hotspots"]
const python = process.env.PPR_METRICS_PYTHON || join(homedir(), ".local", "share",
  "ppr-metrics", "1.26.1", process.platform === "win32" ? "Scripts/python.exe" : "bin/python")

export default {
  id: "ppr-metrics",
  async setup(ctx) {
    const root = ctx.location.project.directory
    await ctx.tool.transform(editor => editor.add({
      name: "metrics",
      description: "PPR C++ complexity (Lizard + clice). Advisory; verify ownership with cpp. Use hotspots only for broad audits.",
      options: { codemode: false, permission: "read" },
      input: {
        type: "object", additionalProperties: false, required: ["action"],
        properties: {
          action: { type: "string", enum: actions },
          target: { type: "string", description: "file: relative path; function: path:line or path:name; class/hierarchy/coupling: type or #id; diff: revision (default HEAD); hotspots: omit" },
        },
      },
      async execute({ action, target = "" }, context) {
        if (!actions.includes(action) || target.startsWith("-") ||
            (!target.trim() && !["diff", "hotspots"].includes(action)))
          throw new Error("Expected a metrics action and matching target.")
        try {
          const args = ["-I", "-X", "utf8", "scripts/cpp_metrics.py", action, target]
          const invoke = () => run(python, args, {
            cwd: root, signal: context.signal, timeout: 180000, maxBuffer: 1024 * 1024,
          })
          const semantic = ["class", "hierarchy", "coupling"].includes(action)
          const { stdout, stderr } = await (semantic
            ? withIndexWriter(root, context.signal, invoke) : invoke())
          if (stderr.trim()) throw new Error(stderr.slice(0, 500))
          return { content: stdout.trim() }
        } catch (error) {
          if (context.signal.aborted) throw error
          const detail = error.code === "ENOENT" ? "Install the metrics venv per .opencode/CONFIGURATION.md"
            : String(error.stderr || error.message).slice(-600)
          throw new Error(`metrics: ${detail}`)
        }
      },
    }))
  },
}
