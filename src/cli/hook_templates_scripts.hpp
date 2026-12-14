#pragma once
// hook_templates_scripts.hpp - non-bash hook scripts (Grep hook in node, embedder in python).
//
// Split out of init_cmd.cpp (#314) so the templates are one include away for
// tests that write and RUN the real generated hooks (tests/cli/test_hook_templates.cpp).
// `icmg init` writes these to .claude/hooks/. Keep every template ASCII-only, and
// read every OPTIONAL env var as ${VAR:-}: the bash hooks run under `set -u`,
// where a bare unset var aborts with exit 1 -- which the hook protocol reads
// as "allow" (only exit 2 blocks).

namespace icmg::cli {

// Phase 40 T2: PreCompact hook - auto-snapshots session before /compact
// or auto-compaction wipes context. Runs `icmg session save auto-precompact-<ts>`.
// v1.31.0 A0: PRECOMPACT_PY removed. settings.json wires PreCompact
// directly to `icmg hook precompact` (C++ handler since v0.54.0). The
// .py script was dead-code 12+ versions. Core icmg now Python-free.

// Embedded sidecar - kept in sync with embed/icmg_embedder.py.
// `icmg init` drops this to ~/.icmg/embed/icmg_embedder.py so binary-only
// installs (where source tree isn't adjacent) can still find the sidecar.
inline const char* EMBEDDER_PY = R"PY(#!/usr/bin/env python3
"""icmg embedder sidecar - auto-installed by `icmg init`.
Protocol: line-delimited JSON over stdin/stdout. Only JSON to stdout.
"""
import io, os, sys, json, warnings, logging, contextlib

sys.stdin  = io.TextIOWrapper(sys.stdin.buffer,  encoding="utf-8", errors="replace", newline="\n")
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace", newline="\n", line_buffering=True)
sys.stderr = io.TextIOWrapper(sys.stderr.buffer, encoding="utf-8", errors="replace", newline="\n")

warnings.filterwarnings("ignore")
logging.getLogger().setLevel(logging.ERROR)
os.environ.setdefault("TRANSFORMERS_VERBOSITY", "error")
os.environ.setdefault("HF_HUB_DISABLE_PROGRESS_BARS", "1")
os.environ.setdefault("TOKENIZERS_PARALLELISM", "false")

MODEL_NAME = "all-MiniLM-L6-v2"
DIM = 384

def emit(obj):
    sys.stdout.write(json.dumps(obj, ensure_ascii=False) + "\n")
    sys.stdout.flush()

def main():
    try:
        with contextlib.redirect_stdout(sys.stderr):
            from sentence_transformers import SentenceTransformer
            model = SentenceTransformer(MODEL_NAME)
    except ImportError as e:
        emit({"op": "error", "error": f"sentence-transformers not installed: {e}"})
        return 0
    except Exception as e:
        emit({"op": "error", "error": f"model load failed: {e}"})
        return 0

    emit({"op": "ready", "dim": DIM, "model": MODEL_NAME})

    for line in sys.stdin:
        line = line.strip()
        if not line: continue
        try:
            req = json.loads(line)
        except Exception as e:
            emit({"id": 0, "error": f"bad json: {e}"}); continue
        op = req.get("op", "")
        if op == "shutdown": return 0
        if op != "embed":
            emit({"id": req.get("id", 0), "error": f"unknown op: {op}"}); continue
        text = req.get("text", "")
        try:
            with contextlib.redirect_stdout(sys.stderr):
                vec = model.encode(text, normalize_embeddings=False).tolist()
            emit({"id": req.get("id", 0), "vec": vec, "dim": DIM})
        except Exception as e:
            emit({"id": req.get("id", 0), "error": str(e)})
    return 0

if __name__ == "__main__":
    sys.exit(main())
)PY";

inline const char* GREP_HOOK_JS = R"JS(#!/usr/bin/env node
// PreToolUse:Grep hook - intent(find) + loop-detector + icmg grep w/ safe rg
// fallback (icmg shells rg unquoted, so regex metachars like | break it).
// injection-safe (argv, no shell).
const { spawnSync } = require('child_process')
const fs = require('fs')
const path = require('path')
let raw = ''
process.stdin.setEncoding('utf8')
process.stdin.on('data', d => raw += d)
process.stdin.on('end', () => {
  let payload = {}
  try { payload = JSON.parse(raw) } catch(_) {}
  const ti = payload.tool_input || {}
  const pattern = ti.pattern || ''
  const searchPath = (ti.path || '.').replace(/\\/g, '/')
  const glob = (ti.glob || '').replace(/\\/g, '/')
  const safeInt = v => { const n = parseInt(v, 10); return isNaN(n) ? null : String(Math.abs(n)) }
  const ICMG = process.env.ICMG_EXE || 'icmg'
  const RG = process.env.RG_EXE || 'rg'
  const ctx = safeInt(ti.context), lA = safeInt(ti['-A']), lB = safeInt(ti['-B'])
  const SHELL_META = /[|()&<>`;]/
  const LINES = ti.output_mode !== 'count' && ti.output_mode !== 'files_with_matches'
  const BUG_SIG = /is not recognized|CommandNotFound|The term '|IO error|os error|cannot find|No such file/i
  function run(exe, a) {
    const r = spawnSync(exe, a, { encoding: 'utf8', maxBuffer: 4*1024*1024 })
    return ((r.stdout || '') + (r.stderr || '')).trim()
  }
  function viaIcmg() {
    const a = ['grep']
    if (ti['-i'] || ti.case_insensitive) a.push('-i')
    if (ti.output_mode === 'files_with_matches') a.push('--files-with-matches')
    if (ti.output_mode === 'count') a.push('--count')
    if (glob) a.push('--glob', glob)
    if (ctx) a.push('-C', ctx)
    if (lA) a.push('-A', lA)
    if (lB) a.push('-B', lB)
    if (LINES) a.push('-n')
    a.push('-e', pattern, '--', searchPath)
    return run(ICMG, a)
  }
  function viaRg() {
    const a = []
    if (ti['-i'] || ti.case_insensitive) a.push('-i')
    if (ti.output_mode === 'files_with_matches') a.push('-l')
    if (ti.output_mode === 'count') a.push('-c')
    if (glob) a.push('-g', glob)
    if (ctx) a.push('-C', ctx)
    if (lA) a.push('-A', lA)
    if (lB) a.push('-B', lB)
    // rg prints line numbers (and, for one file, the name) only to a TTY; piped
    // here it printed bare lines, so the model could not tell WHERE a hit was
    // and spent turns re-locating it (awk NR, sed -n) before an Edit/Read.
    if (LINES) a.push('-n', '-H', '--no-heading')
    a.push('-e', pattern, '--', searchPath)
    return run(RG, a)
  }
  // --- intent heuristic: multi-word prose (no regex metachars) => find ---
  function isIntentLike(p) {
    const s = (p || '').trim()
    if (!s) return false
    const words = s.split(/\s+/).filter(Boolean)
    if (words.length < 2) return false
    const meta = '[](){}|^$*+?\\'
    for (const c of s) if (meta.indexOf(c) !== -1) return false
    return true
  }
  // --- loop-detector: near-identical re-grep within a session -----------
  function wordSet(s) {
    const o = new Set()
    for (const t of String(s || '').toLowerCase().split(/[^a-z0-9]+/)) if (t.length >= 2) o.add(t)
    return o
  }
  function jac(a, b) {
    const x = wordSet(a), y = wordSet(b)
    if (!x.size || !y.size) return 0
    let i = 0; for (const w of x) if (y.has(w)) i++
    const u = x.size + y.size - i; return u ? i / u : 0
  }
  const norm = s => String(s || '').toLowerCase().replace(/\s+/g, ' ').trim()
  const singleTok = s => !!s && !/\s/.test(s)
  // Substring rule only for plain identifiers: a regex alternation like
  // `\[rg\]|context_lines` has no space, so it looked like ONE token that
  // "contains" `\[rg\]` -- a false loop banner on a genuinely new search.
  const plainId = s => /^[\w.-]+$/.test(s)
  function isLoop(p, c) {
    if (norm(p) === norm(c)) return true
    if (jac(p, c) >= 0.5) return true
    if (singleTok(p) && singleTok(c) && plainId(p) && plainId(c)) {
      const lp = norm(p), lc = norm(c)
      if (lp.length >= 4 && lc.length >= 4 && (lc.indexOf(lp) !== -1 || lp.indexOf(lc) !== -1)) return true
    }
    return false
  }
  let loopBanner = ''
  if (pattern) { try {
    const sid = String(payload.session_id || '')
    const dir = '.icmg', file = path.join(dir, 'grep-loop.json')
    const TTL = 180, now = Math.floor(Date.now() / 1000)
    let st = { sid: '', hist: [] }
    try { st = JSON.parse(fs.readFileSync(file, 'utf8')) || st } catch(_) {}
    if (st.sid !== sid) st = { sid, hist: [] }
    st.hist = (st.hist || []).filter(h => h && (now - (h.ts || 0)) < TTL)
    // Same pattern in a DIFFERENT path/glob is a new search, not a loop.
    const tgt = searchPath + '|' + glob
    for (const h of st.hist) { if ((h.t || tgt) === tgt && isLoop(h.p, pattern)) { const ago = now - (h.ts || now); loopBanner = '[note] a near-identical pattern [' + h.p + '] was searched ~' + ago + 's ago this session; its results are already in this context -- reuse them, or change the target (pattern/path) or use icmg graph symbol for a symbol.\n\n'; break } }
    st.hist.push({ p: pattern, t: tgt, ts: now })
    if (st.hist.length > 20) st.hist = st.hist.slice(-20)
    try { fs.mkdirSync(dir, { recursive: true }) } catch(_) {}
    try { fs.writeFileSync(file, JSON.stringify(st)) } catch(_) {}
  } catch(_) {} }
  // --- intent-layer: ranked slices for prose (skip count/files modes) ----
  // --- literal layer first: icmg grep with rg fallback ---------------------
  let label = 'icmg grep', out
  if (SHELL_META.test(pattern)) { label = 'rg'; out = viaRg() }
  else { out = viaIcmg(); if (BUG_SIG.test(out)) { label = 'rg'; out = viaRg() } }
  // A literal hit answers the search: the intent layer only runs when the
  // literal search came back empty, and its slices from worktrees, build trees,
  // vendored deps and session transcripts are dropped (pure token noise).
  const literalHit = out.split('\n').some(l => /\S/.test(l) && !/^\[|^\(no |no matches|^0$/i.test(l.trim()))
  const JUNK = /(^|[\\/])(\.wt|\.git|\.icemage|\.icmg|node_modules|vcpkg[^\\/]*|build[^\\/]*)[\\/]/i
  let findOut = ''
  if (!literalHit && pattern && ti.output_mode !== 'count' && ti.output_mode !== 'files_with_matches' && isIntentLike(pattern)) {
    findOut = wordFallback()
  }
  // Word-wise fallback for a prose pattern that matched nothing literally.
  // icmg find cannot exclude folders and ranks session transcripts first (and
  // takes seconds), so rank with rg instead: it honours .gitignore and the
  // Grep's own path. Files score by how many DISTINCT words they contain.
  function wordFallback() {
    const words = [...new Set(pattern.toLowerCase().split(/\s+/).filter(w => w.length >= 3))].slice(0, 6)
    if (words.length < 2) return ''
    const esc = w => w.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')
    const ex = words.flatMap(w => ['-e', esc(w)])
    const hits = run(RG, ['-i', '-o', '-H', '--no-line-number', '--no-heading', ...ex, '--', searchPath])
    const by = new Map()
    for (const l of hits.split('\n')) {
      const m = l.match(/^(.*):([^:]+)$/)
      if (!m || JUNK.test(m[1])) continue
      const e = by.get(m[1]) || { d: new Set(), n: 0 }
      e.d.add(m[2].toLowerCase()); e.n++; by.set(m[1], e)
    }
    const need = Math.min(2, words.length)
    const top = [...by].filter(([, e]) => e.d.size >= need)
      .sort((a, b) => (b[1].d.size - a[1].d.size) || (b[1].n - a[1].n)).slice(0, 5)
    if (!top.length) return ''
    return top.map(([f, e]) => {
      // Show the 3 lines carrying the most distinct words, in file order.
      const score = s => words.filter(w => s.toLowerCase().includes(w)).length
      const lines = run(RG, ['-i', '-n', '-m', '60', ...ex, '--', f]).split('\n')
        .map((s, i) => ({ s: s.replace(/\r$/, ''), i, k: score(s) }))
        .sort((a, b) => (b.k - a.k) || (a.i - b.i)).slice(0, 3).sort((a, b) => a.i - b.i)
        .map(o => o.s.length > 200 ? o.s.slice(0, 200) + '...' : o.s).join('\n')
      return '=== ' + f + ' (' + e.d.size + '/' + words.length + ' words) ===\n' + lines
    }).join('\n')
  }
  // --- combine: loop banner, then intent slices, then literal results ----
  let combined = ''
  if (loopBanner) combined += loopBanner
  if (findOut && !/^icmg find: no relevant lines/.test(findOut)) combined += '[words: no literal hit, files ranked by words of ' + pattern + ']\n' + findOut + '\n\n'
  combined += '[' + label + ']\n' + (literalHit ? out : '(no literal match)')
  const MAX = 8000
  if (combined.length > MAX) combined = combined.slice(0, MAX) + '\n[output truncated to 8k chars]'
  process.stdout.write(JSON.stringify({
    hookSpecificOutput: { hookEventName: 'PreToolUse', additionalContext: combined },
    decision: 'block',
    reason: 'Search results are in additionalContext above -- use them directly. For a phrase with no literal hit the [words] ranking is usually what you want. If you need something different, change the target or use GraphSearch (symbol) / Read (open a file).'
  }))
})
)JS";

}  // namespace icmg::cli
