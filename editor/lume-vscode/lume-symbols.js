// lume-symbols.js —— Lume 符号扫描纯逻辑（不依赖 vscode API，可在 node 单测）
// 支持：同文件函数/变量定义跳转、跨 import 文件的 export 定义跳转、大纲符号。
// 定位策略：轻量正则扫描（非完整编译）——足够覆盖 .lume 的实际写法（顶层
// func/let/import），不解析函数体。

'use strict';

const FUNC_RE = /^\s*(export\s+)?func\s+([A-Za-z_][A-Za-z0-9_]*)\b/;
const LET_RE = /^\s*(export\s+)?let\s+([A-Za-z_][A-Za-z0-9_]*)\b/;
const IMPORT_RE = /^\s*import\s+"([^"]+)"\s+as\s+([A-Za-z_][A-Za-z0-9_]*)\s*;?\s*$/;

// 去掉行注释（// 之后）。字符串内出现 // 的写法极少，简化处理不影响跳转。
function stripComment(line) {
  const i = line.indexOf('//');
  return i >= 0 ? line.slice(0, i) : line;
}

// 返回符号表：[{ name, line, col, exported, kind }]（kind: 'func' | 'let'）
// 只收顶层声明：跟踪花括号深度（粗粒度行级计数），函数体/tool 体/路由体内
// 的局部 let 不收集。map 字面量与字符串里的花括号多数自行平衡，偶发误计
// 只影响大纲/跳转的启发式判断，不影响使用。
function scanDocumentLines(lines) {
  const syms = [];
  let depth = 0;
  for (let i = 0; i < lines.length; i++) {
    const line = stripComment(lines[i]);
    if (depth === 0) {
      let m;
      if ((m = line.match(FUNC_RE))) {
        const col = line.indexOf(m[2]);
        syms.push({ name: m[2], line: i, col: col >= 0 ? col : 0, exported: !!m[1], kind: 'func' });
      } else if ((m = line.match(LET_RE))) {
        const col = line.indexOf(m[2]);
        syms.push({ name: m[2], line: i, col: col >= 0 ? col : 0, exported: !!m[1], kind: 'let' });
      }
    }
    depth += countChar(line, '{') - countChar(line, '}');
    if (depth < 0) depth = 0;
  }
  return syms;
}

function countChar(s, ch) {
  let n = 0;
  for (let i = 0; i < s.length; i++) if (s[i] === ch) n++;
  return n;
}

// 返回 import 映射：{ ns: 相对路径 }（相对当前文件解析由调用方完成）
function scanImportLines(lines) {
  const imports = {};
  for (let i = 0; i < lines.length; i++) {
    const line = stripComment(lines[i]);
    const m = line.match(IMPORT_RE);
    if (m) imports[m[2]] = m[1];
  }
  return imports;
}

// 光标处标识符：行文本 + 字符偏移 → { ns, name } | null
// ns 非 null 表示是 "ns.name" 成员访问（如 data.load_stage_by_id 的光标落在 name 上）。
// 光标落在标识符中间时，向后吞并标识符字符取完整名字（VS Code 的
// getWordRangeAtPosition 语义，这里用纯文本实现以便 node 单测）。
function wordAtLine(line, character) {
  // 找光标前最近的标识符起点
  const before = line.slice(0, character);
  const m = before.match(/([A-Za-z_][A-Za-z0-9_]*)$/);
  if (!m) return null;
  let name = m[1];
  const nameStart = character - name.length;
  // 光标在标识符中间/结尾：向后吞并后续标识符字符
  let i = character;
  while (i < line.length && /[A-Za-z0-9_]/.test(line[i])) {
    name += line[i];
    i++;
  }
  // 名字前是 '.' → 取命名空间
  if (nameStart > 0 && line[nameStart - 1] === '.') {
    const nm = line.slice(0, nameStart - 1).match(/([A-Za-z_][A-Za-z0-9_]*)$/);
    if (nm) return { ns: nm[1], name };
  }
  return { ns: null, name };
}

function findInSymbols(syms, name, exportedOnly) {
  for (const s of syms) {
    if (s.name === name && (!exportedOnly || s.exported)) return s;
  }
  return null;
}

// ── 内置函数 → C 实现定位（纯逻辑，可 node 单测）──

// BFS 探测：从各 base 出发（深度 ≤ maxDepth，跳过 .*/node_modules/dist），
// 返回所有含 lang/builtins.c 的目录（即 lume 仓库根）。调用方决定选哪个。
function findSourceRoots(bases, maxDepth) {
  const fs = require('fs');
  const path = require('path');
  const hits = [];
  const queue = [];
  for (const b of bases) if (b) queue.push({ dir: b, depth: 0 });
  let qi = 0;
  while (qi < queue.length) {
    const { dir, depth } = queue[qi++];
    let ok = false;
    try { ok = fs.existsSync(path.join(dir, 'lang', 'builtins.c')); } catch (e) { ok = false; }
    if (ok) hits.push(dir);
    if (depth >= maxDepth) continue;
    let entries;
    try { entries = fs.readdirSync(dir, { withFileTypes: true }); } catch (e) { continue; }
    for (const e of entries) {
      if (!e.isDirectory()) continue;
      const n = e.name;
      if (n.startsWith('.') || n === 'node_modules' || n === 'dist') continue;
      queue.push({ dir: path.join(dir, n), depth: depth + 1 });
    }
  }
  return hits;
}

// 在内置名对应的 C 源码里找实现，返回 { file, line, path }（path 相对仓库根，
// 供 extension 拼绝对路径；旧版只回 file 名，扩展却拼 root/src/ 于是全 null）。
// 目录：lang/ 是现在的布局，src/ 只留作旧布局兼容——之前这里写死 src/，而仓库
// 早已搬到 lang/，导致 Ctrl+Click 内置函数跳到 C 一直静默失效。
// 后缀：.c 与 .inc（gbdt_* 的实现在 builtins_math_gbdt.inc）。
function scanForNative(lumeRoot, pattern, opts) {
  const fs = require('fs');
  const path = require('path');
  const re = new RegExp(pattern);
  const skipBuiltins = !!(opts && opts.skipBuiltins);
  for (const sub of ['lang', 'src']) {
    const dir = path.join(lumeRoot, sub);
    let files;
    try { files = fs.readdirSync(dir); } catch (e) { continue; }
    for (const f of files.sort()) {
      if (!f.endsWith('.c') && !f.endsWith('.inc')) continue;
      if (skipBuiltins && f === 'builtins.c') continue;
      let lines;
      try { lines = fs.readFileSync(path.join(dir, f), 'utf8').split('\n'); } catch (e) { continue; }
      for (let i = 0; i < lines.length; i++) {
        if (re.test(lines[i].trim())) return { file: f, line: i, path: sub + '/' + f };
      }
    }
  }
  return null;
}

// 注册表里的 {"name", b_xxx}：别名（如 {"regex", b_str_match}）本身没有
// native_<name>，必须顺着 bfunc 再找一轮，否则只有 wrapper 层可跳。
const _bfuncCache = new Map();
function bfuncOf(lumeRoot, name) {
  const key = lumeRoot + '\u0000' + name;
  if (_bfuncCache.has(key)) return _bfuncCache.get(key);
  const fs = require('fs');
  const path = require('path');
  let found = null;
  for (const sub of ['lang', 'src']) {
    let text;
    try { text = fs.readFileSync(path.join(lumeRoot, sub, 'interp.c'), 'utf8'); } catch (e) { continue; }
    const m = text.match(new RegExp('\\{"' + name + '",\\s*(b_[A-Za-z0-9_]+)\\}'));
    if (m) { found = m[1]; break; }
  }
  _bfuncCache.set(key, found);
  return found;
}

// 顺序：native_<name> → native_<bfunc>（别名）→ b_<name> wrapper → b_<bfunc>。
// 真实现优先，wrapper 只在找不到函数体时兜底。
function findNativeLine(lumeRoot, name) {
  const bfunc = bfuncOf(lumeRoot, name);
  const stem = bfunc && bfunc.indexOf('b_') === 0 ? bfunc.slice(2) : null;
  const tries = ['^(static\\s+)?void native_' + name + '\\('];
  if (stem && stem !== name) tries.push('^(static\\s+)?void native_' + stem + '\\(');
  tries.push('^Value b_' + name + '\\(');
  if (stem && stem !== name) tries.push('^Value b_' + stem + '\\(');
  // 同名双定义（http_* 在 builtins.c 有桩、在 builtins_http.c 有真实现，
  // 由 LUME_HAS_HTTP 二选一编译）先跳过 builtins.c 找真实现，再回头兜底。
  for (const skip of [true, false]) {
    for (const p of tries) {
      const hit = scanForNative(lumeRoot, p, { skipBuiltins: skip });
      if (hit) return hit;
    }
  }
  return null;
}

module.exports = {
  stripComment,
  scanDocumentLines,
  scanImportLines,
  wordAtLine,
  findInSymbols,
  findSourceRoots,
  findNativeLine,
  FUNC_RE,
  LET_RE,
  IMPORT_RE,
};
