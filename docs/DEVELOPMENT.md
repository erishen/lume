# Lume 开发文档

Lume 是一门内嵌的可强类型脚本 DSL，宿主语言为 C11，运行时驱动
[agent-httpd](agent-httpd/) 的静态链接库 `libagenthttpd.a`，用来配置
HTTP 路由、注册 agent 工具、声明服务器参数，然后调用 `run()` 把进程交给
agent-httpd 的嵌入接口。

```
lexer -> parser(AST) -> type checker(compile-time) -> tree-walk interpreter -> bridge -> agenthttpd
```

---

## 目录结构

```
lume/
├── lang/                    # lume-core 语言树的钉住副本，8.6k 行 C11（见 lang/PIN）
│   ├── PIN                  # 上游 sha/版本 + host_owned 名单
│   ├── PIN.manifest         # synced 文件的 md5 基线，CI 比对用
│   ├── PIN.lag              # host-owned 已接受的落后行数，check-sync 只看增量
│   ├── lume.h               # 全部公共头：token/Type/Node/Value/Obj/GC/VM/桥接原型
│   ├── token.c              # 枚举 -> 名字表（错误信息用）
│   ├── lexer.c              # 源码 -> Token 数组
│   ├── parser.c             # Token -> AST 入口（递归下降），含类型标注/`type`/`?`
│   ├── parser_expr.c        # 表达式优先级链（从 parser.c 拆出）
│   ├── parser_stmt.c        # 语句级解析（声明/控制流/方法简写路由）
│   ├── parser_internal.h    # parser 内部共享声明
│   ├── typecheck.c          # 静态类型检查器 + Type 类型对象/构造器
│   ├── typecheck_expr.c     # 表达式检查 ck_expr / ck_list
│   ├── typecheck_stmt.c     # 语句与函数体检查 ck_stmt / ck_blk / ck_fn
│   ├── typecheck_internal.h # typecheck 内部共享声明
│   ├── value.c              # Value/Obj、GC（mark-sweep）、map/env/string、json 编解码
│   ├── interp.c             # 树遍历解释器（value stack + jmp_buf 展开）+ 内建函数
│   ├── vdom.c               # SSR 虚拟 DOM（el/render/html），从 interp.c 拆出
│   ├── loader.c             # 多文件 import/export 模块加载
│   ├── bridge.c             # DSL <-> libagenthttpd 翻译层（route/tool/run shim）
│   ├── builtins.h           # 内建函数指针形态（host_owned，永不覆盖）
│   ├── builtins.c           # 通用内建实现（host_owned，永不覆盖）
│   ├── builtins_catalog.c   # 工具/技能/MCP/发现端点类内建
│   ├── builtins_fs.c        # 文件/环境/目录/lock/时间内建
│   ├── builtins_str.c       # 字符串内建（replace 等）
│   ├── builtins_math.c      # abs/sqrt/exp/log/ln/pow/floor/ceil/round/min/max
│   ├── builtins_crypt.c     # crypt_sha512（系统 crypt(3) -> $6$）
│   ├── builtins_hof.c       # range / map / filter / reduce
│   ├── builtins_sql.c       # sql_query / sql_write（host-only）
│   ├── builtins_internal.h  # 内建层内部共享声明
│   ├── iquest.c             # 投资助手产品 API（reports/settings，settings 脱敏）
│   ├── iquest.h             # iquest 注册接口：必须在 agenthttpd_run() 前调用
│   └── main.c               # CLI：--check / --dump / --watch / 直接执行脚本
├── examples/                     # 10 个 .lume 入口（另有 5 个 import 的库：abac/policy、demo/ui、invest/ledger、modules/app、modules/tax）；invest/hub/hello 各带前端
│   ├── demo.lume                 # E2E 试验台（SSR + 路由 + 工具），:8081，make dev
│   ├── hello.lume                # 最小入门（含 /items React 页），:8082，make dev-minimal
│   ├── invest.lume               # 投资助手产品，:8082，make invest
│   ├── hub.lume                  # 网关能力台，:8083，make hub
│   ├── react-ssr.lume            # React SSR 内容页（/react/* FastCGI relay 到常驻 node 后端），:8085，make react-ssr
│   ├── sqlite-write.lume         # 原生 SQLite 写能力（显式放行 sql_write），:8084，make demo-sqlite
│   ├── query-demo.lume           # URL query 串与解码 params 对照，:8087，make query-demo
│   ├── abac.lume                 # ABAC 属性访问控制（策略在 abac/policy.lume 库），:8086，make abac
│   ├── modules-server.lume       # 多文件模块的 UI/服务端版（库 modules/tax.lume），:8090，make modules-ui
│   ├── lang-basics.lume          # 纯语言脚本（无 run()），run_all 用它断言输出
│   └── modules/                  # 库目录：app.lume（CLI 入口，make modules）+ tax.lume（策略库）
├── frontend/src/      # 每 example 一个子目录（src/<name>/ + 共享层）
│   ├── theme.css         # @theme token，共享层（app.css / items.css 都 @import）
│   ├── app.css           # 共享壳样式表（所有 www 壳都链接 /app.css）
│   ├── invest/           # ← invest.lume:Dashboard/Chat/Reports/Settings + markdown/report-utils
│   ├── hub/              # ← hub.lume:hub-home / hub-catalog / hub-discovery 三入口包 + hub-shared
│   └── hello/            # ← hello.lume:items 单页（独立 IIFE 包）+ items.css
├── www/                # docroot 产物；同样按 example 分子目录，URL 由 views 顶成根路径
│   ├── app.css          # 共享壳样式（所有壳都链接 /app.css）
│   ├── chunk-*.js       # esbuild 分包出的共享 React chunk（全站只此一份，缓存复用）
│   ├── invest/          # chat 的聊天 bundle 也住这（app.js），hub 的 /chat 复用
│   ├── hub/  hello/    # 每示例自己的壳 <html> 和 bundle <js>
├── tests/
│   ├── smoke.c        # 解释器 + 类型检查单测（条数以 ./tests/smoke-bin 输出尾部为准）
│   ├── tools_driver.c # 工具注册 + tools_dispatch JSON 往返
│   └── run_all.sh     # 端到端：构建、单测、live HTTP、300 请求 GC 压测
├── Makefile          # make / check / dump / dev / invest / hub / test / ui
└── bin/lume          # 编译产物
```

---

## 编辑器支持

VS Code 扩展 `editor/lume-vscode/` 提供 `.lume` 的完整编辑体验：

| 能力 | 说明 |
|---|---|
| 语法高亮 | TextMate grammar（字符串/注释/关键字/数字/函数/运算符） |
| 注释与括号 | `//` `/* */` 注释、`{}()[]` 自动配对（language-configuration） |
| 跳转到定义 | 同文件 `func`/`let`；跨文件 `ns.name` 按 `import … as` 解析到 `export`；内置函数直达 **C 实现**（Peek 里同时给 `builtins.lume` 文档声明） |
| 大纲符号 | 顶层 `func`/`let`（含 `export`）；函数体/tool 体/路由体内的局部变量不收录 |
| 内置函数文档 | `builtins.lume`（140 个，全部带行为说明：签名 + 边界 + 返回形态 + 实现位置），由 `scripts/gen-builtins.py` 从 `bridge_seed_builtins()` 注册表生成——签名取 `typecheck.c` 的 arity 表、实现位置从 `lang/*.c|*.inc` 里找定义。加内置后重跑即可，**忘了重跑会被 `make builtins-doc-gate`（已挂进 `make check` 与 `make check-sync`）拦下**。另有一条 `make editor-jump-gate`（需 node，缺 node 自动跳过）用扩展自己的扫描器验证每个内建都能跳到 `lang/*.c`（或 `*.inc`）里真实存在的定义行——2026-12-19 之前扩展把 C 目录写死成 `src/`，140 个内置的 Ctrl+Click 全是 null，两条门禁合起来才管住「清单一致」+「跳转落地」 |

内置函数跳 C 实现需要定位 lume 仓库根：优先 `lume.sourceRoot` 设置，
未配置时在工作区自动探测（BFS 深度 3，目录名含 `lume` 优先）。

安装（二选一）：

1. **打包安装**：`cd editor/lume-vscode && npx --yes @vscode/vsce package --allow-missing-repository -o dist/`，
   再用 VS Code "Extensions: Install from VSIX..." 选择 `dist/lume-<version>.vsix`；
2. **软链开发**：`ln -s "$PWD/editor/lume-vscode" ~/.vscode/extensions/cnb.lume-0.3.4`，
   重载窗口即生效——改仓库文件后只需重载，无需重打包。

局限：跳转与大纲是**静态启发式**（正则 + 花括号深度），不解析表达式；
跨文件只认 `import … as` 映射。详见该扩展的 README.md 与 docs/PITFALLS.md。

## 常规操作

```bash
make                  # 构建 bin/lume（缺 lib 时自动编译 agent-httpd）
make check            # 快腿：lint（-Wshadow -Wstrict-prototypes -Werror）+ crypt/头字节等门禁 + 全部示例 --check
make lint             # 只跑 lint（POSIX，30 个源文件 -fsyntax-only，约 1 秒）
make todo             # 列出 TODO.md 里未勾选项（已勾 = 已关闭：落地或明确不做）
make dump             # 打印 AST
make dev              # demo → http://localhost:8081（阻塞, Ctrl-C 停）
make invest           # 投资助手 → http://localhost:8082（白名单见 INVEST_* 变量）
make hub              # 网关能力台 → http://localhost:8083（HUB_* 变量）
make hub-watch        # --watch 热更新（invest-watch 同理）
make test             # 全部测试
make clean            # 清理 build/ 和 bin/
make sync-lang        # 从兄弟 lume-core 树重写 lang/ 的 synced 文件 + 刷新 PIN/PIN.manifest
make check-sync       # 看 lang/ 漂移：synced 是否变了、host-owned 比已接受基线多落后多少行
python3 scripts/sync-lang.py accept-lag   # 认下当前 host-owned 落后量（写 lang/PIN.lag）
```

> 每个启动目标的第 1 步(`KILL_SERVER` 宏)都会先清场:杀掉当前监听着目标端口的
> 进程 + 仍伺服该示例的旧 `bin/lume`(含 `--watch` 形态),并轮询直到端口真正
> 释放才绑定,因此可反复 `make hub` / `make invest-watch` 切换形态而不报
> "Address already in use"。

示例:`examples/demo.lume`(UI + JSON API 服务器)、`examples/lang-basics.lume`
(纯语言脚本,无 run(),打印后退出,可在 `main.c` 看到它的宽松退出)。

`main.c` 的 CLI 规则：先 `parse_program`，再 `type_check_program`（永远执行），
然后解释执行；`--check` 在类型检查后即退出（不产生副作用）。

### 语言树 pin：`lang/` ↔ lume-core

`lang/` 不是 Lume 自己维护的语言树，是兄弟项目 lume-core 的钉住副本。改之前先分清
自己动的是哪一类——只有第一类是 `make sync-lang` 会覆盖的：

| 身份 | 数量 | 说明 |
|---|---|---|
| synced | 13 | 与 core 逐字节相同，会被 `make sync-lang` 覆盖；手写改它会静默丢失（CI 的 `lang/PIN.manifest` md5 基线就是抓这个的） |
| host-owned | 12 | 与 core 的**真实分叉**（agenthttpd 集成、原生后端 CLI、ToolDef tag、sql_* 内建），永不覆盖，升级 pin 后要手工合并 |
| host-only | 4 | 只存在于 Lume：`bridge.c`、`builtins_sql.c`、`iquest.c`、`iquest.h` |

升级流程（core 有新东西时）：

```bash
make sync-lang        # 旁边有 lume-core 目录才拷得上；顺带写 PIN 与 PIN.manifest
make check-sync       # 三桶报告 + host-owned 相对 PIN.lag 基线的增量
make test             # 合并完记得跑
```

`check-sync` 对 host-owned 落后上游只提提示、**不 exit 1**——那 12 个文件是两棵树
真实分叉（Lume 链 agenthttpd 并自带注册表，lume-core 两个都不链），落后本身是常态。
判据不是「落后多少行」，而是比 `lang/PIN.lag` 记录的基线**又多了几行**：没有新东西就是
`host-owned ... (accepted)`，只有上游真长出新东西才报 `BEHIND ... +N since the last
acceptance`。认下当前落后量：`python3 scripts/sync-lang.py accept-lag`（写 `lang/PIN.lag`）。
会让它真正 exit 1 的只有 synced 文件漂移。core 的原生后端专属文件
（`codegen*.c` / `backend*.c` / `llvm_codegen*.c` / `rt.c`）根本不拷：Lume 没有原生后端。

> lume-core 目前还没推到 GitHub（远端是空仓），所以 CI 里的 `check-sync` 走
> `lang/PIN.manifest` 的 md5 基线那一支。core 一发布同条命令会自动升级成完整内容比对。

---

## 语言速览

```lume
// 结构体声明（编译期类型，运行时就是 map）
type User = { name: string, age: int };

server {
  port = 8081;
  workers = 4;
}

// func 参数/返回可选标注；未标注 = “宽松”(any)，route/tool 回调即如此
func greeting(u: User): string {
  return "hi, " + u.name + " (age " + str(u.age) + ")";
}

// 动态路径段：路径含 `:name` 段（`/api/stage/:id`）时，framework 匹配
// （agent-httpd/src/core/framework.c route_path_matches）逐段匹配并捕获
// URL 解码后的值到 HttpRequest.path_param_*，bridge.c route_shim 同步
// 逐段定位 DSL 路由，request_to_value 暴露为 req.params。匹配优先级：
// 字面量精确 > 动态段 > 尾部 `*`（framework_route_dispatch 三遍扫描）。
route "GET", "/hello", func(req) {
  return { status: 200, type: "text/plain", body: "hi" };
};

// 方法缩写 + 箭头函数:`get "path", fn` ≡ `route "GET", "path", fn`
// (get/head/post/put/patch/delete/options 七个关键字; `(a,b)=>{}` ≡
//  `func(a,b){}`，但箭头不支持返回类型标注、函数体必须是块)
get "/ping", (req) => { return "pong"; };

// `write`/`read` 是内置方法组（在 bridge_seed_builtins 里预置），无需声明：
// `write "/p", fn` 一次注册 POST/PUT/PATCH/DELETE，req.label 为约定标签。
write "/items", (req) => { return { method: req.method, action: req.label }; };

// handler 可省略：`write "/p";` 用 vm->default_handler（native_default_route，
// 返回 { action, method, got }，见 interp.c / value.c 的 GC root）。
write "/ack";

// 自定义方法组用 `verbs` 声明（见 lume.h TOK_VERBS/N_VERBS、interp.c N_ROUTE alias
// 分支）：列表 = 纯方法；映射 = 方法 -> 标签，标签经 RouteRec.label 注入 req.label
verbs crud = { POST: "created", DELETE: "removed" };
crud "/things", (req) => { return { method: req.method, action: req.label }; };

tool "greet", "say hi", { name: "string" }, func(arg) {
  return { msg: "hi " + arg.name };
};

// Result 错误处理（无泛型：{ok:..}/{err:..} 单键 map 即 Result）
func maybe(a: int): Result {
  if (a > 0) { return { ok: a }; }
  return { err: "negative" };
}
func use(): Result {
  let v = maybe(7)?;   // `?` 解包 ok；遇到 err 直接向上传播
  print(str(v));
  return { ok: v };
}

run();   // 启动服务器（阻塞）
```

### 类型系统
- 基本类型：`int` / `float` / `string` / `bool` / `null` / `Result`；
  全部**可空**（null 可赋任意类型），无需 `?` 后缀。
- 列表：`int[]`（`T[]`）；map 字面量/匿名结构体推断。
- 结构体：`type Name = { f: T, ... }`；具名结构体的字面量必须**字段齐全且不
  多余**。
- 推断：`let x = 5` 推导为 `int`；`5.5` 为 `float`；标注可省略。
- 规则：
  - `int -> float` 隐式加宽，其余无隐式转换（字面量 `5` 可给 `float` 参数）。
  - `if/while/and/or/not` 要求 `bool`（无 JS 式 truthiness）。
  - 类型关键字（`type/int/float/string/bool/Result`）在表达式里仍可作为普通
    标识符（所以 `int("42")` 内建可用）；也可作 map 键 / 字段名（如响应的
    `type` 字段）。
  - 未标注的参数/返回/handler = `any`，永不约束；内建函数全部 `any`。
  - 类型检查在**第一条错误即停**，停止后不执行。

### 内建函数
`run()` `print(...)` `str(...)` `int(...)` `float(...)` `bool(...)` `string(...)`
`len(x)` `keys(m)` `get(m,k[,def])`
`json(s)` `stringify(v)` `now()`（注册在 `interp.c: bridge_seed_builtins`）。
字符串变换：`replace(s, from, to)`（`lang/builtins_str.c`，字面量全局替换，
空 from / 无匹配返回原串）。
发现类内建：`env(k)`、`files(dir)`、`read_file(path)`、`tools()`、`skills()`、`mcps()`——
`tools()`/`skills()` 枚举 libagenthttpd.a 的注册表（工具:本地内建 + DSL tool +
MCP + router 代理;技能:SKILL.md 索引）,`files()`/`read_file()` 供目录/目录清单
页使用,`mcps()` 读取 router 同步的 `.data/mcp-servers-router.json`
（实现见 `interp.c` 的 `native_env`/`native_files`/`native_read_file`/
`native_tools`/`native_skills`/`native_mcps`,各有对应 smoke 用例）。

`str`/`int`/`float`/`bool`/`string` 被 seed 成 callable 原生（`int("42")` 一直可以，
`float`/`bool`/`string` 同理新增）。带多参数时 = 取值 + 转换：`int(m,"a")` ≡ `int(get(m,"a"))`，
缺键 → 类型零值（int→0、str→字面 `"null"`），可传第三个参数当缺省（见 `interp.c: value_from_map`）。

`tool` 的参数 map 支持**裸类型关键字**：`{ a: int }` 求值时 `int` 是全局里的 native 值，
`N_TOOL` 求值前会把 map 里 native/函数值 rewrite 成其名字字符串，于是序列化成 `{"a":"int"}`，
再走 `bridge.c: upgrade_tool_params` 升级成 `{"a":{"type":"int"}}`（见 `interp.c` 的 `N_TOOL` 分支）。

**tool handler 首参定型（零值缺省）**：`typecheck.c: N_TOOL` 从 params AST 直接推导一个匿名
struct（`tool_param_struct`，把 `int`/`float`/`string`/`bool` 关键字或字符串映射成标量类型），
经 `Checker.param_hint` 一次性喂给 handler `N_FUNC_LIT` 的第一个参数（仅 arity==1）。于是
`N_MEMBER` 命中该 struct 成员时把结果类型写回 `node->as.member.type`；运行时
`interp.c: N_MEMBER` 遇到缺键且 `member.type` 非空 → `vm_zero_value` 返回类型零值
（int/float→0、string→""、bool→false），未定型则照旧报 `map has no field`。params map 的
`ck_expr` 类型不能用作 schema（裸关键字求值为 `any`、引号形式为 `string`），故必须走 AST 推导。

---

## 解释器核心约定（改代码前必读）

1. **值栈即 GC 根**：每个 `eval_expr` 结束正好留下一个值在
   `vm->stack` 上。GC 在分配前触发（`vm->gc_threshold`，默认 2MB），所有
   临时值因此都是活跃根。**不要让值“悬空”（先 pop 再分配同类对象）**。
2. **map_set/env_set 内部自根**：它们会先把新值 push 上栈再 strdup 键，
   避免中间分配回收入参。
3. **函数调用契约**：调用方先压 `callee`，再压 `argc` 个实参（顺序）
   → `call_function(vm, callee, argc)` → 该区间被替换成**单个结果**。
4. **返回展开**：用户函数调用前 push 一个 `jmp_buf`
   （`vm->jump_bufs[vm->jump_depth]`），`return` 填 `vm->call_result` 后
   `longjmp` 到 `jump_depth-1`；`call_function` 在正常/长跳两条路径都恢复
   `jump_depth` 并停用 frame。
5. **`?` 传播**复用同一机制：`interp.c N_CALL` 中若结果 map 有 `err` 键 →
   `vm->call_result = 该map; longjmp(...)`；有 `ok` 键 → 栈顶换成 `ok` 值。
6. **VM 每进程一份**：`bridge.c` 假设初始化发生在 `agenthttpd_run` **fork
   之前**；worker 各自继承 VM 副本。shim 处理请求后调用 `vm_after_request`
   清 `error/stack/call_result` 以便复用于下一请求。
7. **shim 守则**：返回 0 = 已处理（框架负责序列化）；**不要**设
   `res->handled`（那个标志会跳过响应序列化，只用于自流式 handler）。
8. **AST/Type 生命周期 = 进程**：一次性解析，永不 free（worker 共享不可变
   树）；可直接借用 AST 里的 `Type** param_types` 数组（typecheck.c 就是这么做的）。
9. **OOM 是致命的，不是错误值**：`gc_alloc` / `gc_strdup` / `make_string`
   及所有 `make_*` 构造器遇到分配失败或尺寸溢出时统一调 `vm_oom()`
   （`interp.c`，打印诊断 + `exit(1)`），**不返回 null**。
   `try()` 接不住 OOM——半初始化的 VM 比干净退出更糟。
   因此源码里 86 处 `AS_OBJ(make_map(...))` / `AS_OBJ(make_list(...))`
   形式的调用点不需要判空：构造器在返回时一定给了有效对象。
   ⚠️ 新增分配路径时别引入「失败返回 `val_null()`」的降级分支——
   `val_obj(NULL)` 带 VAL_OBJ 标签，`IS_OBJ(v)` 为真、`v == null` 为假，
   第一个解引用就崩，而且能骗过调用方的判空。
   （hand-merged from lume-core；宿主树的 `gc_strdup` 仍保留特有的
   `bytes_allocated += n + 1` 计数，与 core 不同。）

---

## 怎么加功能

### 加一个内建函数
1. `interp.c` 写 `static void native_xxx(...)`，再包一层 `b_xxx`（NativeFn）。
2. 在 `bridge_seed_builtins` 的 `built[]` 里登记。
3. typecheck.c 的 `BUILTINS[]` 已默认按 `any` 放行，无需改。

### 加一种新语句/关键字
1. `lume.h`：加 `TokenType` 枚举项；token.c 好 `TOKEN_NAMES` 的对应名字。
2. `lexer.c`：`KEYWORDS[]` 或标点分支。
3. `parser.c`：`parse_statement` 分支生成新 `NodeType`；`lume.h` 扩 AST union；
   `node_print` 加调试输出。
4. `typecheck.c`：`ck_stmt`/`ck_expr` 处理新节点（编译期强类型就在这保证）。
5. `interp.c`：`exec_statement`/`eval_expr` 给运行时语义。
6. `tests/smoke.c` 补一条 `check(...)`（正常路径）和必要时 `reject(...)`
   （类型错误路径）。

### 加一种新语句/关键字
1. `lume.h`：加 `TokenType` 枚举项；token.c 好 `TOKEN_NAMES` 的对应名字。
2. `lexer.c`：`KEYWORDS[]` 或标点分支。
3. `parser.c`：`parse_statement` 分支生成新 `NodeType`；`lume.h` 扩 AST union；
   `node_print` 加调试输出。
4. `typecheck.c`：`ck_stmt`/`ck_expr` 处理新节点（编译期强类型就在这保证）。
5. `interp.c`：`exec_statement`/`eval_expr` 给运行时语义。
6. `tests/smoke.c` 补一条 `check(...)`（正常路径）和必要时 `reject(...)`
   （类型错误路径）。

### 多文件模块（import / export）约定
- **语法层**：`import "路径" as ns` 与 `export` 前缀在 `parser.c
  parse_statement` 顶部；`Node.is_export` + `N_IMPORT`（`as.imp.path` 保留
  **带引号原始串**，loader 负责解转义）。
- **加载链在 `loader.c`**（`make` 的 SRCS 里有它）：`loader_run` 是 `main.c`
  唯一入口——解析、类型检查、执行都从这里走；`--check` 与执行共用同一条链
  （递归检查依赖但**不执行**）。
- **作用域模型**：每个模块一个 `Module`（`lume.h`）：独立顶层 `Env` +
  `exports` 导出表；`N_IMPORT` 在运行时把 `ns` 绑定成导出表对象
  （`OBJ_ENV`），成员读取走 `interp.c` 的 `OBJ_ENV` 分支；类型检查侧
  `scope_put_ns/scope_get_ns` + `export_add` 写回 `export_types`。
- **GC 约定**：模块 `env/exports` 要挂进 `vm->active_envs` 链（loader.c
  `exec_module`），否则下一个模块执行触发 GC 时会被回收——这是进程级
  root，模块生命周期 = 进程。
- **入口模块**：`env = vm->globals`（内建与 `route/tool` 注册都靠它）；
  依赖模块 `env` 的 parent 指向入口 globals，保证内建可见。
- **循环检测**：`load_stack`（当前加载路径栈）+ `Module.loading`，报
  `circular import`。**缓存**：`Module.executed` 保证菱形依赖里被共享的
  库顶层只执行一次。
- **测试**：`tests/smoke.c` 的 `check_modules()`（多文件 helper，写临时目录
  后走 `loader_run`）；`examples/modules/` 是可运行示例，已进 `make check`。

### 加一个新内置类型（如 date）
- `lume.h TypeKind` / `typecheck.c` 的 `ck_expr` literal 与 `type_compat`、
  `ty_str/tp_inner` 都要同步加分支。

---

## 测试约定

- `make test` 起一个真服务器（默认 :8999，`tests/run_all.sh` 里 PORT），依次：
  1. `make` + `./bin/lume --check examples/demo.lume`
  2. `tests/smoke-bin`（解析+类型检查+执行，stdout 逐字节比对；条数见该二进制
     输出尾部，不在这里写死——之前写死过 64，早就不对了）
  3. `tests/tools-bin`（工具表 + `tools_dispatch` JSON 往返 + `session` 透传）
  4. live HTTP：GET /hello、GET /sum、POST /echo、
     `POST /react/api/chat`（agent demo SSE）+ 300 次请求 GC 压测
  - run_all 开头 `export LLM_API_KEY=`：即使仓库里有 `.env`，chat 测试也
    永远走**离线 demo 引擎**，不会真的调用外部模型。
- smoke 的 `capture_begin/End` 会用 `dup` 暂存原 stdout 再恢复；新增测试直接
  复用 `check(name, src, expect)` / `reject(name, src, 含的错误子串)`。
  `expect` 要写**整个 stdout**：`print()` 自带一个 `\n`，漏掉就只是看着一样却
  比对失败（`check` 是 strcmp，不是子串匹配）。
- 出站 HTTP（`lang/builtins_http.c`）只在「不需要网络」的地方测：畸形 URL、
  SSRF 闸门（私有段/回环地址）、以及闸门在配了代理时依然先拦。它跟 lume-core
  的口径不同——失败不抛 runtime error，而是回 `{"ok":false,"err":...}`，所以
  断言的是 `print(r.err)` 的完整输出；想验证某个动词真的接上了，expect 里要带
  它自己的名字（`http_patch(): ...`），否则「没注册」和「被拒了」长得一模一样。
  真连远端归 `run_all.sh` 的集成段。

---

## UI 层（Lume SSR 壳 + 真 React 客户端）

UI 分两层：**服务端是 Lume**（SSR 壳 + JSON API），**客户端是标准 React**
（frontend/src，TypeScript + JSX 由 esbuild 打包、Tailwind CSS 生成样式，
产物都落进 docroot）。

1. **服务端两套写法，可互相组合**：
   - `el(tag, props, ...children)`（原生内建）构建 vnode 树
     `{type, props, children}`；`render(tree)`（原生内建）一次性序列化整棵树
     为 HTML。
   - `html("...{0}...{1}...", a, b)`（原生内建）是**模板字符串**，`{N}` 按
     位置替换第 N 个实参。语义（`lang/interp.c` 的 `html_slot`）：
     - **独立标量槽**：字符串/数字/bool/null/map → 转义后按文本输出（默认
       安全，用户数据放这里）。
     - **列表槽**：视为子节点序列（children idiom）——vnode 结构性渲染、
       字符串原样输出（它们是模板产物，内部已转义标量）。
     - vnode 槽：结构性渲染、不转义。
     - `{{` / `}}` 输出字面 `{` / `}`。
   - 组件函数**刻意不加返回类型**（loose/any——UI 是动态结构），如 `nav()`
     `card()` 返回 vnode、`page()` 返回 `html()` 字符串；`route "GET", "/",
     home_page` 直接引用。函数参数定长，页面内容用**列表**打包给
     `page(title, id, [...])`。
2. **render()/html() 的序列化规则**（`lang/interp.c` 的 `render_value`）：
   - 文本与属性值一律 **HTML 转义**（`& < > "`）。
   - `on*` 事件属性在 SSR **丢弃**（事件只活在客户端）。
   - `data_page` → `data-page`（下划线转连字符，保持 Lume 标识符合法；
     在 `html()` 模板里可以直接写 `data-page='...'`，无需转换）。
   - void 标签（`img/link/meta/br...`）不输出闭合标签；`class:false` 不输出；
     bool true 输出 `k="true"`；裸值（非元素 map）回退成转义 JSON。
3. **客户端运行时（真 React + TypeScript + Tailwind，pnpm 管理依赖）**：
   前端按示例分区：`frontend/src/<example>/` 对应一个 `examples/*.lume`，
   `www/<example>/` 是它落到 docroot 的产物（页面壳 `<html>` + 各页入口 bundle）。
   共享层在 docroot 下：`www/chunk-*.js`（React 分包）、`www/app.css`
   （壳样式）`www/invest/app.js`（聊天 bundle），所有示例的壳都直接引用。
   - **一个例子一张或多张页面，一页一入口包**（invest：`dashboard`/`app`/
     `reports`/`settings` 四个入口；hub：`hub-home`/`hub-catalog`/
     `hub-discovery` 三入口包 + `hub-shared`；hello：`items` 独立单页）：
     一次 esbuild 构建把所有入口 `--bundle --splitting --format=esm` 打进
     `www/`——**React 抽成共享 `chunk-*.js`（约 140kb），每页只剩 3~10kb 的
     入口包**，页面壳 `<script type="module" src="/x.js">` 引用根 URL（静态层
     会把它映射进子目录）。首访任一页面后 React chunk 进浏览器缓存，其它
     页与跨示例的聊天页都复用同一个 chunk，不再每页重复下载。
   - `app.js`（invest 的 Chat）跨示例复用：hub 的 `www/hub/chat.html` 也挂
     `/invest/app.js`，`data-page="chat"` 决定挂哪个组件，所以 hub 聊天不需要
     自己的 Chat 包。
   - 构建：`cd frontend && pnpm install && pnpm run build`（或 `make ui`，缺
     依赖自动 `pnpm install`），产出 `www/chunk-*.js` + `www/app.css` +
     `www/invest/*.js` + `www/hub/*.js`；hello 另有 `pnpm run build:items` /
     `make ui-items`。`pnpm run dev` 现在 watch 四个进程（全量 esbuild 分包 +
     app 壳 CSS + items）改任一件 src 即增量重打。
   - **依赖管理**：pnpm（`packageManager: pnpm@9.15.9` + `frontend/pnpm-lock.yaml`，
     不再有 `package-lock.json`）；命令是 `pnpm run <script>`/`pnpm install`。
   - **Tailwind**：`frontend/src/theme.css` 用 `@theme` 定义色板/字体 token，
     `app.css`/`items.css` 各自 `@import` 它。SSR 壳发出的语义类名
     （`.hero`/`.card`/`.msg`…）不能在 C 字符串里换成 utilities，所以放在
     `app.css` 的 `@layer components`（用 `@apply` 由 token 生成）；React 组件
     可直接写 utilities（`items.tsx` 就是纯 utilities）。`source(none)` 关掉
     Tailwind 的自动扫描，避免它去扫 `node_modules`；`app.css` 的 `@source`
     列出各 `<example>/` 的 TSX 和 `../../www/<example>/*.html`。
   - **类型检查**：`pnpm run typecheck`（`tsc --noEmit`，`strict`），`build` /
     `build:items` 会先跑它，所以类型错误会让 `make ui` 直接失败。
   - 这套目录结构有意把 `frontend/` 放在 docroot 之外，`node_modules` 不会
     被框架 serve 出去。
4. **JSON API**：Lume 路由返回一张**不含 `body` 键的 map** 即自动按
   `200 application/json` + 整张 map JSON 化返回（`bridge.c
   result_to_response`）；需要改码/换 MIME 才写 `{status?, type?, body}`
   （body 非字符串时自动 JSON 化，无需 `stringify`）。返回裸字符串仍走
   `text/html`。客户端 `fetchJSON()` 消费。静态资源（css/js/html）由框架从
   `server{ docroot="./www"; }` 伺服；框架的 static handler 还实现了
   **无扩展名路径回退到 `.html`**（`GET /items` → `www/hello/items.html`，
   `agent-httpd/src/http/static.c`），所以静态页面 URL 可以省掉 `.html`。
   **`views`(可选)**：`server{ views = "<名字>"; }` 在 docroot 底下再挂一层
   页面子目录。分发顺序固定是 **DSL 路由表 → views 静态根 → docroot 静态根**
   （`agent-httpd/src/http/http_route.c`：`handle_views_file` 0 已服务 /
   -1 已拒绝 / 1 未中 → 回落 `handle_static_file`）。views 根里的文件以根 URL
伺服：`/dashboard.js` 命中 `www/invest/dashboard.js`、`/hub-home.js` 命中
    `www/hub/hub-home.js`,而 views 里没有的共享资产（`chunk-*.js`、
    `/invest/app.js`、`/app.css`）顺着回落 docroot 根。这正是
    "一示例一子目录 + 全站共享层"布局的实现。注意
    DSL 路由仍在 views 之前,所以 JSON 端点（如 `/discovery`）永远赢。
5. **Agent 聊天页 `/chat`**：页面壳由 Lume 的 `chat_page` SSR（只有一个
    `#chat-root` 挂载点 + 表单），真正的 Agent 是客户端 React `<Chat />`
    （`frontend/src/invest/app.tsx`，hub 的 /chat 复用同一 `www/invest/app.js`）：
   - `POST /react/api/chat`（服务器原生 SSE），`fetch` + `ReadableStream`
     逐块解析 `data: {"t":...}` 信封：`note`（状态条/工具调用行）/`delta`（流式
     token，逐字追加进当前 agent 气泡）/`error`/`done`，忽略 `:` 心跳。
   - **会话记忆**：浏览器 `crypto.getRandomValues` 造 `sess-<hex>` 存
     `localStorage`，随 `sessionId` 上行；服务器按 transcript 重放上下文。
     "New session" 按钮清掉旧 id 重启会话；有真 key 时 agent 的工具循环会回调
     Lume 的 `tool`。
   - 跨域 POST 一律 403（框架 CSRF 守卫）；无 `Origin` 的非浏览器调用放行
     （curl 调试用）。

**跨请求状态的关键约束**:agent-httpd 的 GET/HEAD 走 master 快路径、
POST/带 body 走 prefork worker,每进程各有一份 VM。所以 demo 里的可变状态
(`app_state` 全局 map,靠 N_ASSIGN_MEMBER 原地改对象)必须放在 **GET**
路由上,才能保证读写同属 master 的同一 VM(见 demo.lume 顶部注释)。要跨
进程持久就得接真存储,DSL 层不管。

---

## Agent / LLM 接线（libagenthttpd，源码在 `agent-httpd/src/agent`）

Lume 直接复用 agent-httpd 的 agent 能力,不需要在 DSL 里再造一套:

- **已经接上**:
  - **tools**:`tool "名","描述",{...},fn` → `agenthttpd_tool()` 注册;
    agent 的工具循环(`tools_dispatch`)会回调 DSL 函数。
  - **会话透传**:工具调用时把 `session_id`(agent 循环的多轮对话 id)作为
    `session` 键塞进实参 map,DSL 端 `get(a, "session")` 即可取到
    (`lang/bridge.c` 的 `tool_shim`;`tests/tools_driver.c` 的 `echo_sid` 验证)。
  - **chat 端点**:`POST /react/api/chat` 由框架层在路由分发前拦截
    (`agent-httpd/src/agent/llm.c`),Lume 起的所有 server 天然带这条路径,无需 DSL 代码。
    配合 `/react/api/pse`(POST)、以及 skills/session/mcp 都在框架侧。
- **server 配置的 env 兜底**:`bridge_run()`(lang/bridge.c)先把
  `llm_env_init()` 提前(加载 CWD `.env`),再按 **`server{}` 字面量 >
  `PORT`/`WORKERS`/`DOCROOT` 环境变量 > 框架默认**(18080 /
  fork-per-connection / `./www`)填 `agenthttpd_config`。字面量总是赢,
  要让部署环境覆盖就**别在 `.lume` 里写该字段**。
- **LLM 配置(`.env`,由 `bridge_run()` 里的 `llm_env_init()` 从进程 CWD
  加载)**,见 `.env.example`:
  - `LLM_API_URL`(OpenAI 兼容地址)、`LLM_MODEL`、`LLM_API_KEY`、
    `LLM_TIMEOUT`(默认 60s)。
  - **`LLM_API_KEY` 为空 = 离线 demo 引擎**:不发起任何外部调用,在服务器
    进程内生成 canned 回答并按 token 走 SSE 流式返回 —— 正好用来做;
    `curl -N -X POST -d '{"message":"hi"}' localhost:8081/react/api/chat`。
  - env 里已存在的变量(哪怕空字符串)**优先于 .env**,所以
    `export LLM_API_KEY=` 能强行切回 demo 引擎(测试就是这样保证不花钱)。
- **模型回路**:有 key 时 `agent_run()`(agent.c) 走多轮 ReAct 循环(工具
  调用都落在上面的 DSL `tool` 上),连同 skills 索引 + session 记忆一起拼进
  system prompt;每轮完成后把 transcript 持久化到 session 文件。
- **工具 schema（踩过的坑）**:DSL 里写 `tool ..., { name: "string" }` 是
  语法糖,`bridge_define_tool` 会在注册时自动升级成 OpenAI 要求的
  `{"name":{"type":"string"}}`（`upgrade_tool_params`,lang/bridge.c）。
  千万别把裸 `"string"` 直接塞进 `properties`——宽松的中继(sensenova)会
  静默放行,但严格网关(如 llm-router 后端的 agnes)会以
  **HTTP 400 "invalid 'parameters' schema"** 拒收,表现为偶发 `[agent
  error] upstream rejected the request (HTTP 400)`。`tests/tools_driver.c`
  断言 schema 里必须出现 `{"name":{"type":"string"}}` 防止回归。

## 已知约定 / 坑

- 端口一律 < 10000（demo :8081、invest/hello :8082、hub :8083、测试 :8999）。
  agent-httpd Docker 体系用的是 18080/18081/18101，**那是兄弟工程自己的端口，别碰**。
- `route`/`tool` 语句在加载期**立即求值**，被引用的函数必须**先定义再注册**
  （`route "GET", "/chat", chat_page` 写在 `chat_page` 函数体前面会运行时
  报 "undefined variable"，路由不注册——纯 `--check` 不会发现，因为那是
  运行期错误）。demo.lume 里 /chat 路由就放在函数定义之后。
- `start server {}` 里 `type` 等关键字可做字段名，但作为顶层变量名会被当作
  类型关键字（保留字语义）。
- 具名结构体返回类型要求字段齐全：`type P={x,y}` 时 `return {x:1}` 是类型
  错误（缺失 `y`）。
- 类型检查会拒绝 `not 0` / `not ""`（不是 bool），如需 truthiness 语义请
  显式转 bool。
- `--watch` 热重载的每次编辑都会重解析 + 重类型检查，新 AST / Type 树
  不释放——**这是有意的 dev 工具泄漏**（parse/typecheck 无 free 路径，
  且 Type 对象存在共享引用：多个引用点经 `resolve()` 指向同一个 struct
  定义，递归 free 会 double-free）。单次编辑约几十 KB，长期挂机定期重启
  watch 即可；**不要**给 Type 树加递归 free 而不先处理共享引用语义。
