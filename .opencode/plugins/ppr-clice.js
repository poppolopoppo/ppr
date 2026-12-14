import { execFile } from "node:child_process"
import { relative } from "node:path"
import { promisify } from "node:util"

const run = promisify(execFile)
const queries = {
  find: "symbol-search", read: "read-symbol", refs: "references",
  callers: "call-graph", callees: "call-graph", outline: "document-symbols",
  impact: "impact-analysis",
}

async function query(root, { action, target, fresh }, signal) {
  if (!Object.hasOwn(queries, action) || !target.trim() || target.startsWith("-"))
    throw new Error("Expected a C++ symbol, #id, source position or project file.")

  const args = ["query", queries[action], target, "--workspace", root]
  if (action === "find") args.push("--limit", "6")
  if (queries[action] === "call-graph") args.push("--direction", action)
  if (fresh) args.push("--fresh")

  try {
    const { stdout } = await run("clice", args, {
      cwd: root, signal, timeout: fresh ? 120000 : 15000, maxBuffer: 8 * 1024 * 1024,
    })
    return JSON.parse(stdout)
  } catch (error) {
    if (signal.aborted) throw error
    // clice returns useful JSON (including overload candidates) on lookup failure.
    if (error.code === 1 && error.stdout?.trim().startsWith("{")) {
      const data = JSON.parse(error.stdout)
      if (data.error) return data
    }
    throw new Error(`clice ${error.code}: ${String(error.stderr || error.stdout || error.message).slice(0, 600)}`)
  }
}

// clice returns source-ordered line ranges, not parent IDs. Attribute members
// to the innermost enclosing record; these are investigation cues, not gates.
function structuralSignals(rows) {
  const owners = [], stack = [], bodies = []
  let extent = 0
  for (const row of rows) {
    const { kind, startLine, endLine } = row
    const span = endLine - startLine + 1
    extent = Math.max(extent, endLine)
    while (stack.length && stack.at(-1).endLine < endLine) stack.pop()
    if (kind === "Class" || kind === "Struct" || kind === "Union") {
      const owner = { ...row, span, fields: 0, methods: 0 }
      owners.push(owner)
      stack.push(owner)
    } else if (kind === "Field" && stack.length) {
      stack.at(-1).fields++
    } else if (["Function", "Method", "Operator", "Constructor", "Destructor"].includes(kind)) {
      if (stack.length && kind !== "Function") stack.at(-1).methods++
      if (span >= 80) bodies.push({ ...row, span })
    }
  }

  const signals = []
  if (extent >= 1000) signals.push(`file reaches L${extent}`)
  const large = owners.filter(o => o.span >= 500 || o.fields >= 20 || o.methods >= 30)
  const largest = (items, describe) => {
    items.sort((a, b) => b.span - a.span)
    for (const item of items.slice(0, 3))
      signals.push(`${item.name.slice(0, 80)}:${item.startLine} ${item.span}L${describe(item)}`)
    if (items.length > 3) signals.push(`+${items.length - 3} more`)
  }
  largest(large, o => ` ~${o.fields} fields/~${o.methods} methods`)
  largest(bodies, () => "")
  return signals.length ? `Inspect ownership (advisory): ${signals.join("; ")}` : ""
}

function render(root, action, data, offset) {
  const { result, error, candidates, stale } = data
  const path = file => relative(root, file).replaceAll("\\", "/")
  const lines = []
  if (stale?.length) lines.push(`STALE (${stale.length}): ${JSON.stringify(stale).slice(0, 350)}. Retry with fresh:true.`)
  if (error) lines.push(`Error: ${error}`)

  let rows
  if (error) rows = candidates ?? []
  else if (action === "read") {
    lines.push(`${path(result.file)}:${result.startLine}-${result.endLine} ${result.symbol}`)
    rows = result.text.split("\n").map((line, i) => `${result.startLine + i}: ${line}`)
  } else if (action === "impact") {
    rows = [...result.directDependents.map(f => `direct ${path(f)}`),
            ...result.transitiveDependents.map(f => `transitive ${path(f)}`)]
  } else rows = result.symbols ?? result.references ?? result[action]

  lines.push(`${rows.length} ${action === "find" ? "matches (top 6)" : "rows"}`)
  let size = 0
  if (action === "outline" && !offset && !error && !stale?.length) {
    const signals = structuralSignals(rows)
    if (signals) {
      lines.push(signals)
      size += signals.length + 1
    }
  }
  for (let i = offset; i < rows.length; i++) {
    const row = rows[i]
    let text
    if (typeof row === "string") text = row
    else if (row.context != null) text = `${path(row.file)}:${row.line} ${row.function ?? ""} ${row.context.trim()}`
    else {
      const at = row.file ? `${path(row.file)}:${row.line}` : `${row.startLine}-${row.endLine}`
      text = `${at} ${row.kind} ${row.container ? row.container + "::" : ""}${row.name}${row.signature ?? ""} ${row.symbol}`
    }
    if (size + text.length > 6000 && i > offset) {
      lines.push(`More: offset=${i}`)
      break
    }
    lines.push(text.length > 6000 ? text.slice(0, 6000) + " [line truncated]" : text)
    size += text.length + 1
  }
  return lines.join("\n")
}

export default {
  id: "ppr-clice",
  async setup(ctx) {
    const root = ctx.location.project.directory
    await ctx.tool.transform(editor => editor.add({
      name: "cpp",
      description: "First choice for PPR C++ and modules (clice). Find symbols, read a definition, trace callers/callees or get refs including fields and tests. Outline/impact take a file.",
      options: { codemode: false, permission: "read" },
      input: {
        type: "object", additionalProperties: false, required: ["action", "target"],
        properties: {
          action: { type: "string", enum: Object.keys(queries) },
          target: { type: "string", description: "Qualified name, #id, file:line:column or checkout-relative file" },
          fresh: { type: "boolean", description: "Refresh after edits or stale results" },
          offset: { type: "integer", minimum: 0, description: "Continue from returned offset" },
        },
      },
      async execute(input, context) {
        const data = await query(root, input, context.signal)
        return { content: render(root, input.action, data, input.offset ?? 0) }
      },
    }))
    // Keep the system prefix identical when compaction reuses the agent's prompt.
    const remind = event => {
      if (event.tools.cpp) event.system.push({
        type: "text",
        text: "PPR: use cpp first for C++ throughout exploration, edits and review. Use refs for fields/tests, read for bodies, fresh:true after edits. Reuse results. Use text search for literals, macros, Slang and gaps.",
      })
    }
    await ctx.session.hook("context", remind)
    await ctx.session.hook("compaction", remind)
  },
}
