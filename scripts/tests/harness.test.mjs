import assert from "node:assert/strict"
import test from "node:test"
import { queryFailure, withIndexWriter } from "../../.opencode/lib/clice.mjs"
import cpp from "../../.opencode/plugins/ppr-clice.js"
import metrics from "../../.opencode/plugins/ppr-metrics.js"

test("compiler warnings do not hide clice failures or overload candidates", () => {
  const stderr = "not UTF-8 ".repeat(120)
  const data = { error: "ambiguous", candidates: [{ symbol: "#a" }] }
  assert.deepEqual(queryFailure({ code: 1, stdout: JSON.stringify(data), stderr }), data)
  assert.throws(() => queryFailure({ code: 2, stdout: '{"error":"index damaged"}', stderr }),
    /clice 2: index damaged\nstderr: not UTF-8/)
  assert.throws(() => queryFailure({ code: 2, stdout: '{"incomplete"', stderr }),
    /clice 2: .*incomplete/)
})

test("refreshes serialize per checkout and cancellation never starts a queued process", async () => {
  const { signal } = new AbortController()
  const cancelled = new AbortController()
  const gate = Promise.withResolvers()
  const calls = []
  const first = withIndexWriter("one", signal, () => gate.promise)
  const second = withIndexWriter("one", cancelled.signal, () => calls.push("cancelled"))
  const third = withIndexWriter("one", signal, () => calls.push("third"))
  await withIndexWriter("two", signal, () => calls.push("other"))
  cancelled.abort()
  await assert.rejects(second, { name: "AbortError" })
  assert.deepEqual(calls, ["other"])
  gate.reject(new Error("index damaged"))
  await assert.rejects(first, /index damaged/)
  await third
  assert.deepEqual(calls, ["other", "third"])
})

test("external writer conflict gets one bounded retry, never a stale fallback", async () => {
  const { signal } = new AbortController()
  let attempts = 0
  await assert.rejects(withIndexWriter("one", signal, () => {
    attempts++
    queryFailure({ code: 2, stdout: '{"error":"another process holds the index writer lock"}' })
  }), /writer lock/)
  assert.equal(attempts, 2)
})

test("both direct tools register and compaction uses the normal prompt prefix", async () => {
  const tools = {}, hooks = {}
  const ctx = {
    location: { project: { directory: process.cwd() } },
    tool: { transform: fn => fn({ add: tool => { tools[tool.name] = tool } }) },
    session: { hook: (name, fn) => { hooks[name] = fn } },
  }
  await cpp.setup(ctx)
  await metrics.setup(ctx)
  assert.deepEqual(Object.keys(tools), ["cpp", "metrics"])
  const prefix = async (name, tools) => {
    const system = []
    await hooks[name]({ tools, system })
    return system
  }
  const normal = await prefix("context", tools)
  assert.equal(normal.length, 1)
  assert.deepEqual(await prefix("compaction", tools), normal)
  assert.deepEqual(await prefix("context", {}), [])
})
