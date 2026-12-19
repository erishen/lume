#!/usr/bin/env node
// 门禁：builtins.lume 里每个内建都必须能跳到一个真实存在的 C 实现行。
//
// 为什么需要它：扩展的 findNativeLine 曾经写死 `root/src/`，而 C 源码在
// `lang/`，于是 Ctrl+Click 内置函数对全部 140 个都返回 null——编辑器不报错，
// 编译器不报错，只有人真的去点才会发现「跳了个寂寞」。2026-12-19 修好后加这道
// 门禁，避免下次目录/命名再变时又静默失效。
//
// 用扩展自己的扫描器（lume-symbols.js）跑，不另写一套逻辑：
//   1. 每个内建都要解析出 path + line；
//   2. 那个文件必须存在；
//   3. 那一行必须是 native_xxx( 或 b_xxx( 的定义行（0-based 行号）。
//
// 用法：node editor/lume-vscode/scripts/check-jump.js  （make editor-jump-gate）

'use strict';

const fs = require('fs');
const path = require('path');
const sym = require('../lume-symbols.js');

const ROOT = path.resolve(__dirname, '../../..');
const BUILTINS = path.join(ROOT, 'editor/lume-vscode/builtins.lume');
const DEF_RE = /\b(?:native_[a-z_0-9]+|b_[a-z_0-9]+)\s*\(/;

const text = fs.readFileSync(BUILTINS, 'utf8');
const names = [...text.matchAll(/^func ([a-z_][a-z0-9_]*)\(/gm)].map((m) => m[1]);
// 生成器写在行尾的 `// 实现: lang/xxx.c` 也得和实际跳转一致，否则「文档说 A、
// 跳转到 B」——这一类漂移光看两边各自都自洽，只有并排比才看得出来。
const hints = {};
for (const m of text.matchAll(/^func ([a-z_][a-z0-9_]*)\([^)]*\) \{\}  \/\/ 实现: (\S+)/gm)) {
  hints[m[1]] = m[2];
}
if (names.length === 0) {
  console.error('check-jump: builtins.lume 里没扫到 func 声明，文件坏了？');
  process.exit(1);
}

const bad = [];
for (const name of names) {
  const hit = sym.findNativeLine(ROOT, name);
  if (!hit) {
    bad.push(`${name}: 解析不到实现（native_${name} / b_${name}）`);
    continue;
  }
  const abs = path.join(ROOT, hit.path || hit.file);
  if (!fs.existsSync(abs)) {
    bad.push(`${name}: 跳到不存在的文件 ${hit.path || hit.file}`);
    continue;
  }
  const line = (fs.readFileSync(abs, 'utf8').split('\n')[hit.line] || '').trim();
  if (!DEF_RE.test(line)) {
    bad.push(`${name}: ${hit.path}:${hit.line + 1} 不是定义行（${line.slice(0, 60)}）`);
    continue;
  }
  if (hints[name] && hints[name] !== hit.path) {
    bad.push(`${name}: 注释说 ${hints[name]}，跳转落到 ${hit.path}`);
  }
}

if (bad.length) {
  console.error(`check-jump: ${bad.length}/${names.length} 个内建跳不动`);
  for (const b of bad.slice(0, 20)) console.error('  - ' + b);
  if (bad.length > 20) console.error(`  … 还有 ${bad.length - 20} 条`);
  process.exit(1);
}

const files = new Set(names.map((n) => sym.findNativeLine(ROOT, n).path));
console.log(`check-jump: ${names.length} 个内建全部可跳到 C 实现（${files.size} 个源文件）`);
