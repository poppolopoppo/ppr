import { setTimeout as delay } from "node:timers/promises"

// Only refreshes write the index. Keep ordinary reads and lexical metrics parallel.
const writers = new Map()

export async function withIndexWriter(root, signal, run) {
  signal.throwIfAborted()
  const previous = writers.get(root) ?? Promise.resolve()
  const job = previous.then(async () => {
    signal.throwIfAborted()
    try {
      return await run()
    } catch (error) {
      // Another plugin host or CLI may own clice's real cross-process lock.
      if (!error.message.includes("holds the index writer lock")) throw error
      await delay(500, undefined, { signal })
      return run()
    }
  })
  // A failed job must not poison the next job's turn.
  const tail = job.then(() => {}, () => {})
  writers.set(root, tail)
  let cancel
  const aborted = new Promise((_, reject) => {
    cancel = () => reject(signal.reason)
    signal.addEventListener("abort", cancel, { once: true })
  })
  tail.then(() => {
    if (writers.get(root) === tail) writers.delete(root)
  })
  try {
    return await Promise.race([job, aborted])
  } finally {
    signal.removeEventListener("abort", cancel)
  }
}

export function queryFailure(error) {
  const stdout = error.stdout?.trim() ?? ""
  const stderr = error.stderr?.trim() ?? ""
  let data
  if (stdout.startsWith("{")) {
    try {
      data = JSON.parse(stdout)
    } catch (parseError) {
      if (!(parseError instanceof SyntaxError)) throw parseError
      // Truncated output is still useful alongside the process diagnostic.
    }
  }
  // Ordinary lookup misses include overload candidates and stale paths.
  if (error.code === 1 && data?.error && !String(data.error).includes("holds the index writer lock"))
    return data

  const reason = data?.error ?? (stdout || error.message)
  const detail = typeof reason === "string" ? reason : JSON.stringify(reason)
  const diagnostic = stderr ? `\nstderr: ${stderr.slice(-400).trimStart()}` : ""
  throw new Error(`clice ${error.code ?? error.signal}: ${detail.slice(0, 600)}${diagnostic}`)
}
