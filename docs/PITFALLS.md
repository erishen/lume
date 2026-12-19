# Lume 实战坑位清单（PITFALLS）

> 在 Lume 上真刀真枪搭过完整业务（标讯信号仪表盘、CRM、个人投资台账）后沉淀。
> 目标是：**让下一个人写 `.lume` 时，用 C 实现的直觉就能绕开 80% 的运行时惊吓。**
> 每条都标注了「已修复 / 现状如此」，修复版本见 git log。
>
> 配套 **[STYLE.md](STYLE.md)**：这里说「别踩什么」，那里说「踩过的坑之后
> 正确的写法长什么样」（箭头表达式体 / `try` 固定键 / 字符串键 map / 写路径纪律）。

---

## 1. 同名变量与函数会静默覆盖 —— 已修复（编译期拦截）

**坑**：`let crm_lock = "/tmp/x.lock";` + `export func crm_lock() { ... }` 曾经编译全绿。
`let` 和 `func` 进同一个作用域表，后声明的覆盖先声明的，**运行时按声明顺序决定谁活着**——
最坏的一类 bug：编译过、主进程不触发、只在 fork 出来的 worker 里、只在特定写路径上报错。

**现状（2026-09-27 起）**：`--check` 报 `duplicate declaration of 'xxx' in the same scope`。
只拦**用户声明之间**的重名（let/let、let/func、func/func、参数之间、函数体内 let 与参数）。
以下仍然合法：

- 内层遮蔽外层：`let x = 1; { let x = 2; }` ✓
- 遮蔽内置函数：`let len = 3;` ✓（内置名允许用户覆盖）
- for-in 迭代变量复用：`let k; for (k in m) { ... }` ✓（迭代是赋值式绑定，不是声明）

**建议**：写业务时仍定期自查「锁路径变量 vs 同名函数」这类命名，编译器现在能兜底，
但别依赖它。

---

## 2. 列表不能在 DSL 层 push —— 已修复（`push` 内置）

**坑**：`list_push` 曾经只是 C 内部 helper，DSL 里无法原地追加元素。只能
`map(fn, keys(m))` 现造列表，人体工学很差。

**现状（2026-09-27 起）**：`push(list, item)` 是普通内置函数，返回原列表：

```lume
let acc = [];
push(acc, 1);
push(acc, 2);      // [1, 2]
```

> 提示：数据设计仍然建议「以 map 为骨干」（id → 记录），读的时候再现造列表——
> 这是 Lume 的数据模型强项（map 键查找 + 迭代键），不是缺陷。

---

## 3. map 字面量键只收标识符/数字，不收字符串 —— 已修复

**坑**：`{"a": 1}` 报 `expected map key (name or string)`——报错文案写着 "string"，
实际只收标识符类 token。而 `json()` 解码出来的键**又是字符串**，于是
「字面量写法」和「round-trip 的键类型」不一致，种子数据只能 `put()` 动态搭。

**现状（2026-09-27 起）**：字符串字面量可直接作 map 键和成员名：

```lume
let m = {"a": 1, "b": 2};
m."带 空 格 的 键" = 3;   // 成员访问也能用字符串键了
```

**注意（现状如此）**：字符串键剥掉首尾引号，**键内的转义序列原样保留**
（`{"a\nb": 1}` 的键是字面 `a\nb`，不是换行后的 `a`+换行+`b`）。含转义的键极罕见，
如果真用到，用 `put(m, "a\nb", 1)`（运行时字符串求值会正确反转义）绕过。

---

## 4. `json()` 解析失败直接 500，DSL 接不住 —— 已修复（`try` 内置）

**坑**：`json()` 解析失败会置起 VM 级 error，它是 sticky 的——DSL 层没有捕获机制，
整个 handler 直接 500。合法 body 没事，但「宽松解析 + 兜底」写不出来。

**现状（2026-09-27 起）**：`try(func)` 捕获被调函数内部的一切 VM error，返回
**固定双键结构** `{ ok: 结果, err: null }`（成功）或 `{ ok: null, err: 消息 }`
（失败）——两个键始终都在，`r.err == null` 即成功。参数可以是 `func` 字面量
或箭头函数（含表达式体 `=> expr`，2026-09-27 起支持）：

```lume
let r = try(() => json(req.body));          // 表达式体箭头
if (r.err != null) {
  return { status: 400, body: { err: "body 不是合法 JSON: " + r.err } };
}
return { status: 200, body: r.ok };
```

**注意一**：`try` 返回的是普通 map，不是 Result 类型——不需要 `?` 操作符
（`?` 是给 `{ok}/{err}` 字面量结果用的）。error 在 `try` 返回前已被清理。

**注意二（成员访问 vs get()，真实踩坑 2026-09-27）**：Lume 的成员访问
`m.xxx` 是**严格**的——键缺失时抛 sticky error（`map has no field 'xxx'`），
不是返回 null；只有 `get(m, key, default)` 是宽容的。曾在 `try` 还返回单键
结构时，成功路径（map 只有 `ok` 没有 `err`）用 `r.err` 直读判空，反而 500。
现在 `try` 返回双键结构，`r.ok` / `r.err` 直读安全；但对**未知来源的 map**
（`json()` 解码、外部数据、上游返回值）判断键是否存在，一律用
`get(m, key, null)`，不要用成员访问。

---

## 5. 静态伺服没有 SPA fallback —— 已修复（`server { spa = true }`）

**坑**：前端用 history 路由（React Router 等）时，刷新 `/customers/42` 会 404——
之前被迫 hash 路由 + 壳脚本归一化旧 URL（还修过它刷新时把 hash 覆盖掉的坑）。

**现状（2026-09-27 起）**：

```lume
server {
  port = 8091;
  workers = 2;
  docroot = "./www";
  spa = true;      // 静态 404 且客户端要 HTML 时回退到 docroot/index.html
};
```

回退条件是**三者同时满足**：`GET` + `Accept: text/html` + 静态路径解析失败。
API 404、非 HTML 请求（`fetch`、curl 无 Accept）、HEAD 全部保持原样 404，
不会把前端壳吐给 API 客户端。

---

## 6. 其他值得知道的现状（设计如此，别踩）

### for 尾分号
`for (init; cond; incr) { }` 的 `incr` 表达式**必须**以分号结尾，漏了会报语法错。
`for (x in xs) { }` 没有此问题。

### map 键类型：标识符 vs 字符串
- 字面量 `{ ok: 1 }` / `{ err: 1 }` 单键会被类型检查器识别为 **Result**。
- 如果你真的想构造一个**普通 map**、恰好键叫 `ok`/`err`，用两个键以上，或
  `put(m, "ok", 1)` 动态搭。

### 保留字做不了变量名
`let type`、`let put`、`let get` 都会在 parser 层报 `expected variable name`
——这些是类型/动词/路由关键字。但它们**都能做 map 键和成员名**（`m.type`、`{ put: 1 }` 合法）。
调用同名内置没问题：`put(m, "k", v)`、`get(m, "k")` 照常工作。

### 函数调用位置宽松，声明位置严格
调用 `put(m,k,v)`、`get(m,k)` 合法（表达式层接受方法关键字），
但 `let put = ...` 不合法（声明层只收纯标识符）。两边行为不一致，记住即可。

### import 命名空间 vs 内置函数（已修复 v0.4.2）
`import "m.lume" as tools` 曾经与内置 `tools()` 重名时报 `duplicate name`，
而 `let len = 3` 遮蔽内置是合法的——两条声明路径行为不一致。v0.4.2 起
import 命名空间与 `let`/`func` 同语义：**内置名允许遮蔽**。仍拦：两个
import 同名、import 与用户声明（`let`/`func`）同名。注意：遮蔽内置后该名字
的内置调用不可用（`as tools` 后 `tools()` 会尝试调用命名空间对象而报错），
确实还需要内置函数时，换个命名空间名（如 `as topics`）。

### hash 路由刷新覆盖（已随 SPA fallback 解决）
旧前端用 `#/items` 路由，刷新时浏览器会把 `#` 后的部分当作 URL 的一部分发给服务端。
现在用 `spa = true` 走 history 路由，不再需要 hash。

### 日志脱敏口径
数据库错误原文只进 **stderr**（`[db] 类别: 原文`），DSL 侧拿到的只有简短类别
（`postgres: query failed` 之类）——不要试图在 handler 里拼 SQL 错误细节给用户看，
拿不到（这是刻意的）。

### 金融内建的单位与命名口径（容易静默算错）
140 个内建逐条说明在 `editor/lume-vscode/builtins.lume`（`make builtins-doc-gate` 守着），
这里只挑三处最会算错的：

- **单位不统一**：`pct_change` / `max_drawdown` / `calmar_ratio` 的收益与回撤都是
  **百分数**（`12.3` = 12.3%），而 `cumulative_return(prices)` 返回 **小数**（`0.123`），
  `annualized_return(prices)` 也是小数。三者放同一张表里必须先换算。
- **`annualized_return` 现在真年化（2026-12 起），`geometric_return` 才是单步**：
  `annualized_return` = `(P_last/P_first)^(252/(n-1)) - 1`，与 `annualized_volatility`
  / `sharpe_annualized` 的 `sqrt(252)` 同口径；`geometric_return` 是
  `(P_last/P_first)^(1/(n-1)) - 1`（日线数据即日均几何收益）。**升级注意**：更早的
  版本把后者塞在 `annualized_return` 这个名字里，同一「10 个交易日 +4%」序列旧值
  `0.00392977`、新值 `1.68683`，把旧值当日均收益用的地方要重算。
- **`len` / `substr` 是字节，`len_chars` / `substr_chars` 才是字数**：字符串是字节
  序列，`len("中文")` 得 `6`、`substr("中文",0,1)` 只切出 1 个字节（半个汉字，非法
  UTF-8）；做 CJK 截断/分页用码点版，`len_chars("中文")=2`、
  `substr_chars("中文",0,2)="中文"`。两套都是负 `start` 从尾部倒数、越界夹紧。
- **序列内建等长、前置 NaN**：`rolling_*` / `rsi` / `macd` / `bollinger` / `kdj` 输出与
  输入等长、不足窗口的前缀填 `NaN`（方便直接和价格画在一起）；唯一例外是
  `pct_change`，长度是 `n-1`。`ewma` 用首值作种子，所以没有前置 NaN。
- **`atr` 是 Wilder RMA（2026-12 起）**：首值取前 `period` 根 TR 的算术平均，之后
  `atr[i] = (atr[i-1]·(period-1) + TR[i]) / period`，与多数行情软件一致。**升级注意**：
  更早的版本用的是窗口简单平均（SMA），同一段数据给 `1.9`，现在是 `1.7728`，历史
  数值对比会有小差。`TR = max(h-l, |h-prev_c|, |l-prev_c|)` 没变。
- **`skew` / `kurtosis` 的口径钉在 G1 / G2 上**：`skew` 是调整后 Fisher-Pearson
  `G1 = sqrt(n(n-1))/(n-2)·g1`，`kurtosis` 是无偏超额 `G2`（正态 = 0），两者都与
  `pandas Series.skew()/kurt()`、R `e1071` type=2 一致。2026-12 之前这两个公式是错的
  （`skew` 少了 `sqrt(n)` 换算、`kurtosis` 漏了 `(n-1)^2` 因子），`[1,2,3,4,10]` 的偏度
  算成 `0.212`（应 `1.697`）、`1..6` 的峰度算成 `-6.048`（应 `-1.2`），而文档一直写着
  「与 pandas 一致」——**文档说对了不等于代码做对了**，所以现在由
  `tests/builtin-numeric.lume` + `make builtin-numeric-gate` 逐值钉住，断言数少一条就红。
- **`ed25519_keypair()` 的字段是 `sk` / `pk`**：不是 `secret` / `public`。写错名字
  `get(kp, "secret", "")` 会**静默拿到空串**，直到 `ed25519_sign()` 报
  "secret key must be 64 hex chars" 才发现。`sk` 是 64 hex 的私钥种子，`pk` 可由
  `ed25519_pubkey(sk)` 重新导出。

### 字符串是字节序列，`len` / `substr` 都按字节
没有"字符"概念：`len("中文")` 是 **6**（不是 2），`substr(s, start, len)` 的 start/len
都是**字节偏移**。按字符数分页/截断（CJK 标题、名称列表）时直接拿 `len` 算窗口，就会
切到半个汉字，拿到 1 字节的非法 UTF-8 片段——它既不等于那个字，也不等于空串，塞进
JSON/HTML 就是乱码或坏响应。要么自己按 UTF-8 前缀字节（`<0x80` / `110xxxxx` /
`1110xxxx` / `11110xxx`）找字符边界，要么别在 DSL 里按字符切。
配套三条同族口径：`upper`/`lower` 只动 ASCII（`é` 原样）；`split` 保留空段
（`"a,b,,c"` → 4 段）；`replace(s, "", x)` 是 no-op，`contains(s, "")` 恒 true。
`tests/builtin-format.lume` 把这 6 条都钉住了。

### `strftime` 用本地时区，且曾把长模板静默变空
`strftime(fmt, ts)` 走的是 **localtime**，不是 UTC：`1700000000` 在 CST 开发机上是
`2023-11-15`，在默认 UTC 的容器里是 `2023-11-14`——同一份报表两边差一天。需要固定
口径就把容器 `TZ` 钉死（`TZ=Asia/Shanghai`），或只用 `%s`（epoch 秒，与时区无关）
自己算偏移。`now()` 给的是整数 epoch 秒（无小数）。
另外它原来的实现是固定 `char[160]`，而 `strftime(3)` 在「放不下」和「格式非法」两种
情况下**都**返回 0，于是任何展开超过 160 字节的模板都会静默变成 `""`（200 字节的
模板返回空串，看起来像格式写错）。2026-12 改成按需扩容，超过 64KiB 才报
`formatted output exceeds 64KiB`；空模板仍返回空串。`tests/builtin-format.lume`
用一条 200 字节模板钉住这条行为。

### 出站 HTTP 内建真能用，但默认拒绝内网
`http_get/post/put/patch/delete(url[, opts])` 的实现在 `lang/builtins_http.c`（裸 socket +
手写 HTTP/1.1，libssl 只负责 TLS 那一层），返回 `{ok, status, body, err}`，`opts` 支持
`headers` / `timeout`（默认 10s）/ `max_bytes`（默认 16KiB）/ `allow_private`。POSIX 构建
默认 `LUME_HAS_HTTP=1`；只有 Windows 构建编成 0 时才退化成 `http_* unavailable` 桩。

- **默认拒绝回环/私有/链路本地/云元数据地址**（`127.0.0.1` 也拒），要打本机服务必须
  `allow_private: true`——给本地看板/自测用，开了它这个内建就挡不住指向本机的请求。
- https 需要编译期探测到 libssl，缺了报 `needs libssl`，不会静默降明文；
  代理跟随 `https_proxy`/`http_proxy`/`NO_PROXY`，`LUME_HTTP_PROXY` 强制覆盖。
- 301/302/303 把带 body 的方法降级成 GET 并丢 Content-Length，307/308 保留方法与 body；
  重定向最多 5 跳且逐跳重校验地址。

实测（2026-12-19，本机）：`http_get("https://example.com")` → `ok=true status=200`；
`http_get("http://127.0.0.1:10093/")` → `ok=false err=… private/reserved address`，
加 `{allow_private:true}` → 200。写抓取自测脚本时别把这两条搞反。

### `read_stdin()` 默认只读一行
不带参数时读到第一个 `\n` 就停（CLI 逐行处理的语义）；要整个 stdin 必须
`read_stdin("all")`，上限 16MB，超出报错。管道喂 JSON 时漏了 `"all"` 会拿到半截。

---

### 编辑器跳转是静态启发式（别拿它当类型检查）

扩展的跳转/大纲用正则 + 花括号深度扫描，不解析表达式：

- 跨文件只认 `import "…" as ns` 映射，别名转发（如 `let db = data; db.x`）跳不动；
- 字符串/注释里的 `//`、`{}` 会干扰行级解析（多数自平衡，偶发误判只影响跳转）；
- 用户定义的同名符号会覆盖内置函数跳转（期望行为）。
- 内置 → C 实现的落点是 `lang/*.c` / `*.inc`（`builtins_math_gbdt.inc` 也是），别名
  （如 `regex` → `b_str_match`）会顺着 `interp.c` 注册表找到真实现 `native_str_match`，
  不再停在一行 `vm_native` wrapper 上。`make editor-jump-gate` 逐条验证 140 个都能落地。

不影响编译与运行——`make check` 才是权威校验。

## 7. 运维成熟度（现状）

- **单维护者 + 嵌入式 C 库**：agent-httpd 是 git submodule，改动要
  「子模块提交 → push → Lume 根 bump → 独立项目 pull」四步，见 DEVELOPMENT.md。
- **prefork 的内存是 `workers × 堆`，而 GC 默认值是按单 worker 定的**：垃圾只在
  `bytes_allocated` 撞到阈值（1MB 起、2× 增长、上限 `LUME_GC_CEILING` 16MB）时才收，
  所以「每个请求都把整张表搬进 DSL 对象」的 handler 峰值会随数据量线性放大——实测
  `/metrics` 每次抓取读回 2.4MB 的 runs/deployments 再解析，24 个 worker 各自涨到
  ~100MB，2GB 容器被顶穿，且**只涨不落**，只能重建容器。两条护栏：① 聚合/大表统计
  下推到 SQL 或数据层，别把全表物化成对象；② `LUME_GC_CEILING` 按 worker 数下调、
  `LUME_GC_REQUEST_BYTES`（默认 2MB）在请求边界兜一次回收。
  「哪个 worker 胖」看内建 `vm_stats()` 的 `pid` 标签：它是**独立序列**，不能和
  `lume_pid` 那条数值做 join；另外 Prometheus 复用 TCP 连接，一条连接整个生命周期由
  一个 worker 服务，所以 `count by (pid)` 长期停在 1~2 是正常的，不是指标坏了。
- **数据规模**：JSON + flock 是目标形态，适合个人/小团队内部工具；
  多人多租户、大数据量请另选型（但 SQLite/PG/MySQL 驱动已插件化，`sql_query` 可直接用）。

---

## 8. 避坑优先级（新手先看这三条）

1. 变量/函数命名：同名覆盖已编译期拦截，但**保持命名区分**（`crm_lock_path` vs `crm_lock()`）。
2. 数据统一走 map（id → 记录），列表只做展示层现造。
3. 任何解析/外部输入进 JSON 之前包一层 `try(func(){...})`，让 500 变 400。
