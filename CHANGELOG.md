# Changelog

All notable changes to Lume are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/), and versions aim for
[SemVer](https://semver.org/).

## [Unreleased]

## [0.17.5] - 2026-12-21

### Fixed

- **`/evidence` 只读普通文件。** 记录读取原来走 `fopen()`，会跟随符号链接：
  能写证据目录的流水线只要放一个 `<run_id>.json -> /etc/passwd`，就能让这个
  "审计端点不是文件服务器"的承诺失效，把 worker 有权限读到的任意文件按
  `application/json` 送出去；名字是 `x.json` 的**目录**也回 200 + 空正文。
  现在 `open()` 带 `O_NOFOLLOW`（平台支持才带），对同一个 fd `fstat` 要求
  `S_ISREG`，大小也从该 fd 取，顺带消掉 stat/open 竞态；索引侧 `lstat` 后跳过
  非普通文件，索引与单条读取对"什么是证据"口径一致。冒烟新增 3 条，换回旧实现
  实测分别是 200 / 200 / 照旧列出。
- **两个运维端点不再允许被缓存复读。** `/evidence`（索引、单条、各错误分支）与
  `/metrics` 都回 `Cache-Control: no-store`：审计链是快照，前面挂一层共享缓存就会
  把昨天的记录当今天的返回。冒烟新增 3 条断言。
- README 的「运维端点」一节同步写明这两条约定（只有普通文件算记录、响应 no-store）。

## [0.17.4] - 2026-12-20

### Fixed

- **`/evidence` 过 128 条时留下的是最新的 128 条。** 索引以前先按 readdir 顺序
  填满 128 格、之后再排序，于是"选谁"也取决于目录顺序：APFS / ext4 这类哈希目录
  下，审计链会丢掉最新的 run、留着最旧的——0.17.2 加的 `truncated` 只解决了"别
  假装看到全部"，没解决"留下的是哪一批"。现在边读边按名字降序插入（`run-` 前缀
  是 `YYYYMMDD-HHMMSS`，名字序即时间序），满表时只有比表内最小名更新的记录才
  挤掉它。冒烟用 200 条夹具钉住边界：`truncated:true` + 128 条 + 首条
  `run-2026-199` + 末条 `run-2026-072`；换回旧逻辑实测首条 `run-2026-198`、
  末条 `run-2026-000`，断言确实能抓住。

### Docs

- **两个运维端点写进发布包里的 README。** `/metrics` 与 `/evidence` 都由二进制
  直接提供，但此前在包里查不到：`/evidence` 只在 agent-httpd 的 README 有一节，
  `/metrics` 只在 `docs/ARCHITECTURE.md` 与 `docs/PITFALLS.md` 里被顺带提到。
  `README.md` / `README.zh.md` 的「文档」之后新增「运维端点」一节，写清指标族与
  共享计数器的来由，以及 `/evidence` 的索引形状、只回叶子名的 `dir_name`、
  `truncated`、单段 `run_id`、未配置/目录缺失两种回应和只收 GET/HEAD 的约定。

## [0.17.3] - 2026-12-20

### Fixed

- **语言 CGI 组不再靠首次 exec 的运气。** Ubuntu smoke 腿在 `288e111` 上红过：
  `java CGI GET (expected=1 actual=0)`，而紧邻的 `java CGI POST` 通过——JVM 首次
  启动在负载高的 runner 上越过 `CGI_TIMEOUT_SECONDS`（3s），服务端正确回了 504，
  内容断言把它读成"缺 marker"。脚本里早有 `warm_cgi()` 和"首次 exec 是抽奖"的
  注释，但那组 `go/ruby/rust/java/php` 循环早于该 helper，一直没预热。现在断言前
  先打一次废弃请求，只消化冷启动代价，不动 slow-CGI 用例依赖的超时预算。

### Added

- **`release-version` 有了负例门禁**：`tests/test_set_release_version.py` 共 18 条
  断言，在临时树里覆盖 5 类拒绝（空/格式错/同版本/倒退/两个字面量本就不一致）、
  一次正常改写，以及数值比较（`0.9.0` 不算倒退）。已挂进 `make check` 的
  `release-version-gate`；删掉脚本里的倒退检查可看到门禁变红。

### Docs

- **agent-httpd 的两个 README 补上 `/evidence`**：端点此前只有 CHANGELOG 与 smoke
  覆盖，文档里查不到。现在中英两版都在 `/metrics` 条目后说明两个查询、`dir_name`
  叶子名与 `truncated` 语义、1 MiB 上限与未配置时的 `configured:false`。

## [0.17.2] - 2026-12-20

### Fixed

- **`/evidence` 索引不再静默截断，也不再回吐绝对路径。** 列出记录有 128 条上限，
  之前撞到上限和"目录里正好 128 条"在响应里长得一模一样——审计端点最不能做的事
  就是让人以为看到的是全量。现在会多探一条，还有记录就出 `"truncated":true`。
  另外索引原本把 `LUME_EVIDENCE_DIR` 原样回给客户端，等于把服务端目录结构交出去；
  改成只回挂载点的叶子名 `dir_name`（够分辨两份挂载，不含路径）。三个分支（正常 /
  目录缺失 / 未配置）字段形状一致。
  实测：130 条目录 → `truncated:true` + 128 条最新记录；2 条 → `false`；目录缺失
  → 空列表 + `false`。

### Added

- **`/evidence` 进了 smoke 套件**（10 条断言）：索引命中 fixture、单条 200 并带
  chain、未知记录 404、POST 405、HEAD 200、`..%2f` 穿越拒绝，以及未设
  `LUME_EVIDENCE_DIR` 时的 `configured:false`（短命第二实例）。本机
  `PASS=172 FAIL=0`（node 相关 2 条 SKIP）。

### Build

- **`make release-version VERSION=x.y.z`**：一次改写 `Makefile` 与
  `Dockerfile.scanner` 里的版本字面量。两者必须同步，0.17.0 就是因为 scanner 的
  `ARG` 还指着 `v0.16.7` 而红过一次。它拒绝空/格式错、同版本、倒退、以及两个字面量
  本来就不一致的情况；CHANGELOG 标题仍由人写，`check-version` 会在缺失时报红。
- **`make check-cross`**（随 0.17.1 之后的文档补充）：`check-sync` / `check-parity`
  / `check-version` / `check-baseline` 合成一条，CONTRIBUTING 新增「Cutting a
  release」章节，把 core→host 顺序和打 tag 后要核对的东西（两条工作流、资产数、
  Release 正文、latest、解包跑一次）写成了固定步骤。

## [0.17.1] - 2026-12-20

### Added

- **`GET /evidence` / `GET /evidence/<run_id>`**：`agent-httpd` 的只读审计端点，
  把 lume-verified-exec 的执行证据链暴露成 HTTP（索引按 run_id 倒序，单条原样
  返回，1 MiB 上限）。目录由 `LUME_EVIDENCE_DIR` 显式开启，未设置时回
  `configured:false`；仅 GET/HEAD（写方法落到 405），位置在 same-origin gate
  之前、与 `/metrics` 同一条限流/鉴权闸门之后。`run_id` 在路由层与 handler 各
  校验一次：单段 `[A-Za-z0-9._-]`、禁 `..` 与 `/`，所以是审计端点而不是文件
  服务器——无穿越、无递归。
  审查中修掉三个缺陷：索引把 `run-....json` 当作 `run_id` 暴露（回查必然 404）、
  成功分支的 `dir` 未走 JSON 转义（目录名含引号即输出非法 JSON）、超长路径
  `snprintf` 截断未检查。

### Changed

- **`agent-httpd` 指针 `16f2b2f` → `69e4f55`**，同时吃到上游 `v0.13.2`：发版
  不再可能给同一 tag 留下两个 Release 对象（`release-init` job + `finalize`
  只读断言）、Release 正文改为 `CHANGELOG.md` 对应小节、`make check` 落地并接
  进 CI、`src/http/body_tail.c` 把两处 body 尾发送收成一份（带单测）。线上行为
  不变：`/health`、`/login`、`/logout`、`/metrics`、`/evidence` 均在 same-origin
  gate 之前，写方法仍落到 405。

### Build

- **`make check-cross`**：把 `check-sync`、`check-parity`、`check-version`、
  `check-baseline` 四条跨仓门禁收成一个目标。它们都需要同级的 lume-core 检出，
  所以都不在 `make check` 里——0.17.0 发版因此连红两次（`Dockerfile.scanner`
  的 tag 陈旧、8 个已变成 shared 的 builtin 仍留在 core-only 清单）。CONTRIBUTING
  的 pre-PR 清单改为指向它。

## [0.17.0] - 2026-12-20

### Changed

- **`lang/loader.c` 不再是 fork**：它曾是宿主自己的一份加载器（内存模块加载 +
  写死的「入口脚本前注入 `builtin://visits`」），因此 `lang/PIN` 只能把它列为
  host_owned，上游在这个文件里做的任何事都拿不到——包括 `std:` 命名空间，而
  它恰好就解析在这个文件里。
  lume-core 已把那段能力收成 API（`load_module_source` /
  `loader_exec_module` / `loader_set_pre_entry`），于是 fork 的理由消失了：
  `lang/loader.c` 现在是上游原样副本（`lang/` 已 pin 到 lume-core `aaec6b6`），
  访客统计的注入改由 `lang/builtin_visits.c` 的
  `lume_builtin_visits_pre_entry()` 承担，`lang/main.c` 在 `loader_run` 之前
  `loader_set_pre_entry()` 注册它——时机不变（entry 绑定之后、顶层执行之前，
  `--check` 不触发），但宿主不再拥有加载器源码。
  顺带得到 **`import "std:名字"`**：搜索 `$LUME_LIB`（PATH 风格）→
  `<exe>/../lib` → `<exe>/../share/lume-core/lib`，扩展名可省，`..`/绝对路径
  被拒。宿主自身没有 `lib/`，所以宿主侧要显式给 `LUME_LIB=<lume-core>/lib`。
  验证：`make` 干净、137 条 smoke 全过、`LUME_VISITS=1` 仍先注册
  `/api/visit` + `/api/visits`（`POST /api/visit` 返回 `{recorded,excluded}`）。

### Added

- **§6.7 描述统计/正态反函数补面**：`mean` / `variance` / `stddev` /
  `median` / `percentile` / `covariance` / `rank` / `norminv` 此前只有
  lume-core 有。上一节让宿主拿到了 `std:`，但 `lib/stats.lume` 第一行就是
  `mean(...)`，于是 `import "std:stats"` 在宿主上能解析、能类型检查，一执行就
  `undefined variable 'mean'`。公式逐字照抄 core 的
  `builtins_math_quant_stats.inc` / `quant_regress.inc` /
  `stoch_a_special.inc`（Welford 单遍、样本方差除 n-1、百分位线性插值、
  `rank()` 并列取平均秩、`norminv()` 复用已有的 Acklam 反演），入参口径也
  照抄（空列表 / 两列不等长 / 常数序列一律 `vm_set_error`）。
  验证：lume-core 的四个一致性套件（`tests/{dist,stats,survival,glm}-consistency.lume`，
  657 个输出记号）在宿主上跑出与 core 相同的数（core 只印 6 位有效数字，
  宿主印 15 位，逐记号按 6 位对齐后差异 0）；`LUME_LIB=<lume-core>/lib` 下
  `import "std:stats|survival|glm|dist"` 四个库在同一脚本里跑通。

## [0.16.7] - 2026-12-19

### Added

- **`vm_stats()`**：0 参 → map，本进程的内存与 GC 状态（`pid` / `rss_bytes` /
  `gc_pending_bytes` / `gc_threshold_bytes` / `gc_ceiling_bytes` /
  `gc_request_bytes` / `gc_collections`）。`lang/` 已 pin 到 lume-core v0.17.0
  （52f44a2），宿主与核心同形。RSS 走平台 API，读不到给 0；`gc_request_bytes`
  恒为 0（请求边界强制回收机制尚未实现）。顺手把宿主 host-owned 的
  `builtins_fs.c` strftime 跟上核心口径：4 KiB 仍放不下就返回空串，不再报
  「output exceeds 64KiB」（MSVCRT 没有 POSIX 扩展 %s，旧代码把它误报成超长）。

### Changed (数值结果会变)

- **`annualized_return()` 改成真正的 CAGR**：`(P_last/P_first)^(252/(n-1)) - 1`，
  与 `annualized_volatility()` / `sharpe_annualized()` 的 `sqrt(252)` 同口径。旧行为
  （`^(1/(n-1)) - 1`，其实是日均几何收益）原样搬到新内建 **`geometric_return()`**。
  同一「10 个交易日 +4%」序列：`annualized_return` = `1.68683`、
  `geometric_return` = `0.00392977`。把旧值当日均收益用的地方要重算。
  `lume-core` 已同步（`src/builtins_math_quant_ratio.inc` + `rt_07_perf_ratios.inc`）。

### Added

- **`len_chars(s)` / `substr_chars(s, start[, len])`**：UTF-8 码点视角的字符串内建。
  字符串仍是字节序列，`len("中文")=6`、`substr("中文",0,1)` 切出半个字符；这两个
  按字数：`len_chars("中文")=2`、`substr_chars("中文",0,1)="中"`。负 `start` 从尾部
  倒数、越界夹紧、`len` 负按 0、超尾自动截，非法 UTF-8 不报错。`lume-core` 已同步。

### Fixed

- **`atr()` 改为 Wilder RMA（数值结果会变）**：原来是「最近 period 根 TR 的简单平均」，
  与行业标准/看盘软件的 Wilder 递推不一致。现在首值取前 period 根 TR 的平均、之后
  `atr[i] = (atr[i-1]·(period-1) + TR[i]) / period`；实测 `[.., 1.5, 1.7333, 1.9]`
  变成 `[.., 1.3889, 1.6593, 1.7728]`。TR 定义不变，回溯对比历史数值会有小差。
- **`skew()` / `kurtosis()` 公式修正（数值结果会变）**：`skew` 算的是
  `g1·n/((n-1)(n-2))`，少了 `sqrt(n)` 那层换算，结果随 n 漂移且永远对不上
  pandas/R；正确是调整后 Fisher-Pearson `G1 = sqrt(n(n-1))/(n-2)·g1`。
  `kurtosis` 的 `sum(d^4)/s^4` 漏了 `(n-1)^2` 因子（分子分母还各留一个 `(n-1)`），
  导致接近 `-(n-1)^2` 量级的荒谬值。实测：`skew([1,2,3,4,10])` 由 `0.212132`
  变为 `1.697056`（pandas 一致），`kurtosis([1,2,3,4,5,6])` 由 `-6.048` 变为
  `-1.2`。**同一处公式在 `lume-core` 里同源存在，已在 lume-core 侧一并修复**
  （`src/builtins_math_quant_ratio.inc`），两边口径现在一致。

- **`strftime()` 不再把长模板静默变空串**：实现用固定 `char[160]`，而 `strftime(3)`
  在「缓冲区放不下」与「格式非法」两种情况下都返回 0， indistinguishable，于是展开
  超过 160 字节的模板直接变成 `""`（实测 200 字节模板返回空串，看着像格式写错）。
  改成按需扩容、超过 64KiB 才报错；空模板仍返回空串，时间戳越界改为明确报错。
  另外文档写明它用的是 **本地时区**（`1700000000` 在 UTC 是 11-14、在 CST 是 11-15），
  容器与开发机不钉 `TZ` 就会差一天。

### Added

- **`tests/builtin-format.lume`**（并入 `make builtin-numeric-gate`）：10 条断言——
  200 字节模板完整返回、空模板返回空串、`%s` epoch 往返、`%Y` 4 位；以及字符串的
  字节语义（`len("中文")` = 6、`substr` 按字节切到半个汉字得到 1 字节片段、
  `upper` 只动 ASCII、`split` 保留空段、`replace` 空模式 no-op）。
- **`tests/builtin-numeric.lume`** + `make builtin-numeric-gate`**（已挂进 `make check`
  与 `make test`）：38 条数值断言，钉住分布函数（`normcdf`/`erf`/`gamma`/`lgamma`/
  `igamma`/`ibeta`/`tdist_cdf`/`chisq_cdf` 到 1e-12）、`skew`/`kurtosis` 口径、
  `correlation`/`spearman`/`linreg`、`rsi` 与 `rsi_cutler` 的差异、`atr` 的 SMA 口径、
  `bollinger`/`ewma`、收益率单位（小数 vs 百分数）、`sha256`/`hmac_sha256`/`base64`/
  `hex_decode` 已知向量、以及 `ed25519` 的 `sk`/`pk` 字段名 + 签验闭环。门禁比的是
  `numeric ok 38` 这个计数而不是退出码——脚本里断言失败只是少算一条、rc 仍是 0，
  「只看 rc」正是这两个 bug 能静默活到现在的原因。
- **GC 可调 + 请求边界回收**：`LUME_GC_CEILING`（threshold 翻倍上限，默认 16MB，
  `0` = 不设上限）与 `LUME_GC_REQUEST_BYTES`（请求结束时的强制回收阈值，默认
  2MB，`0` = 关闭）。`vm_after_request()` 在请求边界检查本轮分配量，超阈值就
  `gc_collect` + `malloc_trim`，把「重 handler 的峰值」与「攒到上限才收」解耦。
  起因：cicdkit-lume 的 `/metrics` 每次抓取把 runs/deployments 全表解析成对象，
  24 个 prefork worker 各约 100MB，2GB 容器只涨不落，只能重建容器清空。
- **`vm_stats()` 内建**：本进程 `rss_bytes` / `gc_pending_bytes` /
  `gc_threshold_bytes` / `gc_ceiling_bytes` / `gc_request_bytes` /
  `gc_collections` / `pid`，把内存与 GC 从黑盒变成可抓取的指标。
  host-only，理由记在 `tests/builtin-parity.allow`。
- **`tests/gc-knobs-gate.sh`**（接进 `make check`，Windows 免疫）：起真服务钉住
  四件事——默认值 16MiB/2MiB、`1M`/`128K` 这种后缀能被解析、`128K` 阈值下每次
  ~181KB 的请求确实在**请求边界**回收（`gc_collections` 逐次增长、`pending` 回落到
  1KiB 量级）、`LUME_GC_CEILING=0` 被报成 0（不设上限）。

### Docs

- `builtins.lume` 三条说明纠错：`ed25519_keypair()` 返回的是 **`{sk, pk}`**（原写
  `{secret, public}`，照文档取会静默拿到空串）；`atr` 是 TR 的**简单平均（SMA）**，
  不是原文写的 Wilder 平滑；`skew` / `kurtosis` 写明是调整后 Fisher-Pearson `G1` 与
  无偏超额 `G2`（正态 = 0，与 pandas/R type=2 一致）。`docs/PITFALLS.md` 补上这三条口径。

- `docs/LUME.md`：`server{}` 之后补「worker 池与内存旋钮」两条目——`WORKERS` / `WORKERS_MAX`
  （默认 `2 × WORKERS`，硬顶 64）/ `POOL_BURST_IDLE_SECONDS` / `WORKER_MAX_REQUESTS` 与两个
  GC 旋钮的默认值、`0` 的语义，并写明内存最坏情况要按 `WORKERS_MAX × 堆` 估；内建函数表补
  `vm_stats()` 一行的字段与用法（按 `pid` 看、别 `sum`、非 Linux `rss_bytes` 为 0）。
- **编辑器 Ctrl+Click 内置函数 → C 实现整条链修好**：`lume-symbols.js` 的
  `scanForNative` 写死 `root/src/`，而源码早在 `lang/`，于是 140 个内置的跳转全部
  返回 null（编辑器不报错、编译不报错，只有人真去点才会发现）。现在扫 `lang/`（`src/`
  留作旧布局兼容）、`.c` 与 `.inc` 都收，返回相对仓库根的 `path` 由 `extension.js`
  直接拼接；别名顺着 `interp.c` 注册表的 `bfunc` 解析（`regex` → `native_str_match`），
  不再停在 `vm_native` wrapper。新增 `make editor-jump-gate`（node，缺 node 跳过）
  逐条验证 140/140 落到真实定义行。
- `editor/lume-vscode/builtins.lume` 的 89 个「自动条目」全部升级成精讲条目（140/140）：
  每个内建都写清参数语义、返回形态（等长输出 + 前置 NaN、`n-1` 长度）与单位约定
  （`pct_change` / `max_drawdown` / `calmar_ratio` 用百分数，`cumulative_return` 用小数），
  并钉住几处最容易误用的实现事实——`read_stdin()` 默认只读一行（`"all"` 才读完）、
  `annualized_return()` 名字带 annualized 但只做按步长几何折算、`http_*` 默认拒绝内网地址
  （打本机要 `allow_private:true`）、`multipart()` 每项字段是 `{name,filename,type,body}`。
  自动条目通道保留，只服务将来新增的内建（漏写说明时仍会标「行为说明待补」）。
- `editor/lume-vscode/builtins.lume` 与注册表重新对齐（51 → 140 个内建）：生成器改成两层
  ——手写说明的「精讲」条目 + 其余名字的自动条目（签名取 `typecheck.c` 的 arity 表、
  实现位置从 `lang/*.c|*.inc` 里找、`host-only` 按 `tests/builtin-parity.allow` 标注），
  不再因为“没人写说明”而拒绝生成。新增 `--check`（只校验漂移）与 `make builtins-doc-gate`，
  挂进 `make check` 与 `make check-sync`。
- `docs/PITFALLS.md` §7：把 prefork 内存放大写成运维条目——现象（只涨不落、只能重建
  容器）、两条护栏（聚合下推数据层 / 按 worker 数下调 `LUME_GC_CEILING`）、以及
  「`pid` 是独立序列不能数值 join、keep-alive 让 `count by (pid)` 长期停在 1~2」这两个
  读指标时最容易误判的点。

### Fixed

- **改 `Makefile` 里的 `LUME_VERSION` 之后 `make all` 不重编，`--version` 还报旧号。**
  版本号与各特性宏都是从 `CFLAGS` 灌进二进制的，而 make 看不见变量变化：0.16.6
  升版时对象全部被判“最新”，`bin/lume --version` 依旧打 `0.16.5` —— 一条看起来
  绿了的发版。`build/%.o` 的两条规则（POSIX 与 Windows 分支）都把 `Makefile` 列进
  依赖，与 lume-core 对齐；代价是改 Makefile 会全量重编（约 40 秒）。验证方式是
  升号 → 重编 → 打 `0.16.7`、退回 → 重编 → 打 `0.16.6`。

## [0.16.6] - 2026-12-18

### Fixed

- **发版不再可能给同一个 tag 留下两个 Release 对象。** 矩阵腿各自
  `gh release create ... || true`，同一瞬间通过守卫时 GitHub 两个都接受
  （lume-core v0.16.8 就是这么多出一个空 Release 的）。创建移到独立
  `release-init` job（仅 tag、`contents: write`），腿只上传；`build` 改为
  `needs: [verify, gate-test, gate-asan, release-init]` 并显式 `if` 判三个门的结果，
  PR 上照样跑。`finalize` 增加只读断言：该 tag 的 Release 必须恰好一个。

### Changed

- **GitHub Release 页面的正文改成 `CHANGELOG.md` 里对应那一节。** 与 lume-core 同一
  处改动：`gh release create --generate-notes` 只列 commit，而本仓的更新说明全写在
  CHANGELOG.md 里，Release 页面于是只剩一行 `Full Changelog`。新增
  `scripts/release-notes.py`（按 tag 抽 `## [x.y.z]` 小节，查不到就输出空、调用方
  回退到 `--generate-notes`；`--prev` 从上一个小节推出 compare 链接的基准版本，
  不依赖浅克隆里的 tag），`release.yml` 改用 `--notes-file` 并保留
  `**Full Changelog**` 链接；`make check-version` 顺带断言当前版本能抽出非空正文。

## [0.16.5] - 2026-12-15

### Added

- **`unlink(path)` / `rename(old, new)` 文件内建（与 lume-core 同步）。** 此前 DSL 只能读/写/建目录，无法删除或重命名文件——`write_file` 内部虽用 rename 做原子写，但没有暴露给脚本层；`lume-lan` / `lume-crm` 只能把「待删清单」返回给宿主 worker 代劳。`unlink` 删单个普通文件（不存在/目录 → `false`，有意不提供 rmdir）；`rename` 移动普通文件，**目标已存在即拒绝**（不覆盖），两个端点都过写侧护栏 `--no-fs` / `LUME_FS_RO=1` / `LUME_FS_ROOT`（不能把文件移出根目录）。注册链齐全：`lang/builtins_fs.c` 实现 + `builtins_internal.h`/`builtins.c`/`builtins.h` 包装 + `interp.c` seed + `typecheck.c` 名称/arity；`make check` 与 `make check-parity` 全绿（两树都已加，无需改 allowlist）。`docs/LUME.md` 文件内建表与 `--no-fs` 帮助文本同步。

## [0.16.4] - 2026-12-13

### Fixed

- **`let` 遮住同名 `func` 声明时，checker 按被遮住的闭包签名检查函数体，空指针
  解引用崩溃（移植 lume-core 0.16.6）。** `let f = (x) => x;` 后跟 `func f() {}`：
  函数声明在注册阶段已进作用域，所以 `let` 那条报「duplicate declaration」，但
  **收集用的那遍走查不会因诊断停下**，接着检查 `func f` 的函数体时按名字取回来
  的却是闭包类型（一个参数），而声明本身没写参数（`names == NULL`）——参数循环
  于是 `names[i]` 解引用 NULL，进程直接 SIGSEGV（`./bin/lume` 退出码 139），
  而不是打一行诊断。修法与上游同构：注册时把函数类型反向标到自己的声明节点
  （`Type.func`），检查函数体只认这个身份，被遮住时按声明自己写出来的签名重建；
  `ck_fn` 在 `names == NULL` 时也不再走进参数循环。`lang/typecheck.c` 与
  `lang/typecheck_stmt.c` 都是 host_owned，手工移植；`make check-sync` 的
  `lang/PIN.lag` 基线随之接受，`lang/PIN` 折到 core 0.16.6。回归：
  `tests/run_all.sh` 新增一条「拒绝但不崩」断言（退出码不得 ≥128）。

## [0.16.3] - 2026-12-13

### Fixed

- **空表检查补齐第二种形状：`let a = []; f(a);`。** 移植 lume-core 0.16.2。
  0.16.2 那条规则只认裸字面量，绑定形状照样能过 `--check`、编不过原生后端。
  类型上区分不了（空字面量与「元素没推出来的表」都是 `list`(any)），所以改由
  符号表记形状：`CSym` 多一个 `empty_list_init`，只在无标注且初值是空字面量时
  点亮，第一次非空赋值就熄灭。`lang/typecheck_internal.h` 属同步文件，靠
  `make sync-lang` 带过来；`typecheck.c` / `typecheck_expr.c` / `typecheck_stmt.c`
  是 host_owned，手工移植，门禁也各存一份。

## [0.16.2] - 2026-12-13

### Fixed

- **`--check` 拒绝把裸 `[]` 传给具体 list 形参。** `func f(v: float[])` 配 `f([])`
  以前能过 `--check`、解释器也照跑，但原生后端在 codegen 期才拒绝（「一个函数名
  只有一个签名」报 `argument 1 of 'f' is a ?[]`），写代码的人拿到的是一句没有
  修复方向的话。现在检查器先一步给出同样结论，并把写法写进提示
  （`bind it first: let v: float[] = []`）。规则只认**字面量**形状：`let a = [];`
  这类元素从未定型的绑定保持放行——检查器区分不了两种形状，编不过的判定留给后端。
  `lang/typecheck_expr.c` 是 host_owned，core 的同步不会带过来，所以是手工移植的
  同一份规则，门禁也各存一份（`tests/typecheck-empty-list-arg-gate.sh`，接入
  `make check`）。

### Added

- **`docs/TIMESERIES.md` —— 时序存储取舍的取证与结论。** 这是 `TODO.md` 里唯一
  剩下的 open 条目（2026-11-22 登记的 TSDB 缺口）。结论是**不引入 TSDB 后端、
  不链客户端库**：TimescaleDB 本身就是 PostgreSQL 扩展，已有 libpq 后端直接就到，
  差的只是一个 `CREATE EXTENSION`（部署步骤，不是要发布的代码）；InfluxDB /
  TDengine 都是 HTTP-first，应用层用现成原语就能写；而链客户端库是"每字节省价值
  最低、CVE 面最大"的依赖。

  支撑结论的是实测，不是估计：最初担心的"写入放大"其实是**每条语句一次提交**，
  不是存储模型 —— 2,000 行逐行写 1.77 s（sys 0.80 s，fsync 主导），同样 2,000 行
  按 50 行/语句批量写 0.07 s（约 25×），10 万行 3.06 s，100 万行 47 s。读侧在
  100 万行 / 7 条序列上是另一种形状：60 秒窗口单序列查询 136 ms → 建
  `(sym, ts)` 索引后 2 ms，取最新 100 点 265 ms → <1 ms，但**全表桶聚合 4.85 s
  与有无索引无关**（扫表 5 µs/行），所以降采样必须落增量物化的 rollup 表，不能
  每次请求重算。

  顺带记下两条由护栏决定的事实：`sql_write` 只放行 `INSERT`/`UPDATE`/`DELETE`/
  `CREATE TABLE`，所以 `CREATE INDEX` 属于项目自己的初始化脚本；DSL 也碰不到
  `PRAGMA`，因此 `journal_mode=WAL` / `synchronous=NORMAL` 不可达 —— 批量是唯一
  的杠杆，而这就够了。

### Changed

- **TODO 勾选归一化：`[x]` 现在也表示"已决定不做"，并新增 `make todo`。** 此前
  `TODO.md` 里 10 条未勾选项没有一条是待办 —— 它们是「不引入 Redis」「不上 ORM /
  迁移 / OpenAPI」「中间件保持 per-handler 约定」这类决定，以及 P13/P19 已记录的
  verdict。于是 `grep '\[ \]'` 这个最自然的问法得不到答案，只能逐条读上下文。
  现在决定类条目一并标 `[x]`（推理全部保留，作用正是防止下次当 gap 重开），文件
  顶部写了约定，`make todo` 只列未勾选项。归一化后本仓唯一的 open 项（2026-11-22
  时序存储）也于同日按 `docs/TIMESERIES.md` 的实测结论关闭，本仓现在 0 条待办。

- **`make check` 现在覆盖 `examples/` 下每一个示例，而不是一份手写清单。**
  清单停在 12 个条目，而树里有 17 个示例：`download` / `http-live-test` /
  `minimal-server-gc` / `rea-demo` / `serena-demo` / `upload-spool` 这六个不在
  任何门禁里 —— POSIX 的 CI 从来没跑过 `make check`，Windows 跑了但读的是同一份
  清单。也就是说这六个文件里写错语法，CI 全绿。现在改成
  `$(wildcard examples/*.lume)`：新加的示例落地即受检，清单不会再落后于目录。
  顺带把这条检查从 `check` 里拆成 `check-examples`：`check` 含 `crypt-test` 等
  平台相关件，此前只有 Windows 那份 job 跑得动，而它的 `SRCS` 是换过 bridge 桩的
  另一套。拆出来之后 Linux 的 `test` job 在构建完成后直接跑
  `make WERROR=1 check-examples`，示例的解析/类型门禁终于有了 POSIX 车道。
  负向用例仍写在 `/tmp`（测试套件本来就那么做），不放进 `examples/`。

- **`docs/DEVELOPMENT.md` 的「常规操作」补齐了 lint / todo 两条。** 这张清单是新人
  的第一入口，`make check` 的描述还停在"类型检查 demo.lume"——它现在含 lint 与
  四个门禁。改完之后清单与 Makefile 一致，不用再去翻 Makefile 才知道有这个目标。

## [0.16.1] - 2026-12-13

### Added

- **`make lint`，并纳入 `make check`。** 宿主 `lang/` 是 host-owned 的（相对上游差几千行），core 从 2026-12 起把 `-Wshadow` + `-Wstrict-prototypes` + `-Werror` 的 lint 挂进 check，宿主这边一直没有，只有构建时默认告警—— `-j8` 编译里滚过去的那条告警等于没人看。现在口径与 core 一致，`-fsyntax-only` 跑 30 个源文件约 1 秒。落地时零告警，不需要改代码。

  只挂 POSIX 构建：Windows 分支的 `SRCS` 会换入 bridge 桩和 vendored BSD regex，MSYS2 的 `-Wstrict-prototypes` / `-Wshadow` 会在那份第三方代码里刷屏，把没人维护的告警变成自己的门禁没有意义 —— 第一次推送时正是这一点把 Windows 的 `make check` 打红，现已按 `HEADER_BYTE_GATE` 的同款条件收窄。

  验证：往 `lang/localfns.c` 里塞一个内层同名变量，lint 立刻报错退出（rc=2）；移除后恢复绿。

### Changed

- **agent-httpd 从 `v0.13.0` 重新钉到 `v0.13.1`。** 上游那版把 `-Wshadow` 与
  `-Wstrict-prototypes` 纳入 `CFLAGS`（顺带改掉 `fastcgi.c` 里一个被遮蔽的 `n`，
  以及 `framework.c` 里遮蔽了 `agenthttpd_config c` 的循环变量），并把 `pool_reap()`
  的声明补进了公共头。行为无变化，但 `lume` 链接的正是这份源码，所以 bump 后按
  TODO CW2 的规矩跑了完整门禁：`make check`（含新 lint）、`make test` 177 ok、
  `check-sync` / `check-parity` / `check-version` / `check-baseline` /
  `privacycheck` / `treecheck` 全绿。pin 落在 tag 提交上，不是中间某个 sha。

### Fixed

- **README 的发布资产口径从来就不成立。** 原文写「8 tarballs，4 平台 ×
  dynamic/static」，但 macOS 不能静态链接，实际每个版本是 6 个：Linux 4 个
  （动态 + 静态）、macOS 2 个（仅动态）。体积也从 v0.15.3 的 5.0/1.3/0.8 更新为
  v0.16.0 实测的 5.3/4.1/1.4/1.4/0.8/0.8 MB，合计 13.78 MB，并给出
  `gh release view v0.16.0 --json assets` 的复现方式；中英文 README 同步改。

## [0.16.0] - 2026-12-12

### Added

- **`make privacy-audit`: history audit that can actually be green.** 全历史
  口径原先只有 `--all`，而它在这棵树上恒红 —— 5 个 `lang/builtins_math.c` 旧
  blob 的注释里写过一个私有仓名，清理提交（`fix(privacy): 守卫补齐私有仓名
  词表并中性化注释`）已在 `origin/main`，即早已公开，要清只能改写公开历史。
  一个永远红的闸门等于没人看：真能修的那类（新泄露）反而被这 5 条淹掉。

  `scripts/check-repo-privacy.py` 增加 `--all --baseline <file>`：基线按
  **blob id** 认领，而 id 是内容哈希，新泄露必然是新 id，所以登记过的条目挡
  不住明天新加的东西。基线永不作用于 HEAD 口径（`--baseline` 不带 `--all`
  直接 exit 4），每次运行都打印被豁免的条数，条目已消失时只 warn 提示 prune。
  `scripts/privacy-historical-baseline.txt` 记录这 5 个 id，注释里刻意不写出
  该仓名（守卫自己的正则会把字面量判成泄露）。`make privacycheck` 仍是 HEAD
  口径，未受影响。

  验证：`privacy-audit` 1560 项 0 命中、5 条 excused；删掉一条基线 → 1 finding
  并明确提示 “NOT in baseline”；`privacycheck` 227 项仍 0 命中。

### Changed

- **lang/ 同步 now reads lume-core expanded.** 上游把大翻译单元拆成了
  「索引 + 片段」（`parser_expr.c` 只剩 28 行注释与六条
  `#include "parser_expr_*.inc"`），而 `lang/` 一直是一文件一 TU。同步脚本原先
  整份复制，于是 `check` 报 `DRIFT parser_expr.c`，`sync` 会把 28 行索引写进
  `lang/` 并在宿主构建时炸在找不到片段上；`check-parity` 更进一步，从
  `interp.c` 里读内建注册表，而注册表已经搬到 `interp_g_seed.inc`，读到的集合
  为空 —— 它把每个宿主内建都当成 host-only，红在一个注册表其实完全一致的树上。

  新增 `scripts/lang_upstream.py`：把索引的片段就地展开，系统头与同级头一律
  原样保留，环或多出来的片段直接报错退出。`sync-lang.py`（比较、同步、
  PIN.lag 的 md5 三条路径）与 `check-builtin-parity.py` 都改走它。展开按语句
  拼回，只去掉 include 行本来就带的那个换行 —— 用 `rstrip` 会连带吃掉片段末尾
  的空行，`builtins.c` 一处就少 6 个分隔空行。

  验证：`lang/parser_expr.c` 同步后正文零变化（只有横幅 16 行），宿主
  `make` 全绿；`check --strict` 与 `check-parity` 恢复绿；假上游里给片段加一行 /
  给注册表加一个内建，两条守卫分别报 DRIFT 与 `new core-only`。PIN 推到
  c8da722，`lang/PIN.lag` 的数字改为按展开内容统计（上游大文件此前按 hub 计数，
  数字本身没有意义）。

- **README 的体积口径改按 release 资产实测**，弃用「~1.7 MB executable」
  这个无出处、也无法复现的数字。对照 v0.15.3 的 GitHub release：
  `lume-linux-x64-static.tar.gz` 5.04 MB（仅 `bin/lume` + `install.sh`，
  不含 `www` / `examples`），包内二进制 12.5 MB 未 strip（`strip` 后
  10.0 MB，仍零动态依赖）；完整包 `lume-linux-x64.tar.gz` 1.31 MB
  （二进制 + `www` + `examples` + `docs`，动态链接）；
  `lume-darwin-arm64.tar.gz` 0.77 MB（macOS 起不了静态链接）；本机 dev
  `bin/lume` 0.6 MB（动态、带 `-g`）。「< 20 MB」原写成单个 tarball 的口径，
  现改为四平台 × 动态/静态共 8 个发布物合计。

### Fixed

- **`make test` 不再因为机器上没装 pnpm 而全线失败。** `test` 依赖 `ui`（要断言
  产物里有 React 标记），而 `ui` 直接在 recipe 里调 `pnpm`，于是缺 pnpm 的机器
  连 177 项与前端无关的 C 检查一起挂掉（`/bin/sh: pnpm: command not found`）。
  本机登录 shell 正是这个状态。corepack 自带 package.json 里钉住的版本，但只能
  覆盖最外层那一次调用 —— `build` 脚本自己是 `pnpm run typecheck && …`，嵌套调用
  又在 PATH 里找 `pnpm`。

  现在 `ui` / `ui-items` 依赖 `pnpm-shim`：pnpm 缺失时往被忽略的 `build/` 里写一个
  单行 wrapper（`exec corepack pnpm "$@"`），只对它自己的调用生效。不装全局包，
  构建完不留痕迹，`make clean` 随 `build/` 一起清掉；PATH 里有 pnpm 时该目标什么
  都不做。wrapper 写在 recipe 里而不是变量里 —— make 变量赋值里的 `#` 起注释作用，
  shebang 存进去会被截断，recipe 报引号不配对。

  验证：`make test` 首次在本机跑完全程 —— 177 ok、0 FAIL、"all tests passed"。

- **smoke-test 拼接 SSE 聊天增量时先剔除 `id: <seq>` 行**（agent-httpd 子模块
  重钉到 `3b38996`）。可恢复重连让每个事件都带 `id:` 行，flatten 后正文被
  id 切断（`C ` id `demo ` id `engine`），demo 引擎校验、开场 note、UTF-8
  回环三处全部读成 0；同时把「note 先于首个 delta」的断言从「第 2 行」改成
  按事件顺序判断。此前 `make test` 的 full-chain 冒烟就是在这两处误判。

## [0.15.3] - 2026-12-05

### Added

- **`fmt_cents(cents, decimals)` — 整数分金额格式化内建**（自 lume-core
  v0.15.1 的 P20-1 手工并入 lang/）。i64 整数分进、定点小数字符串出，
  全程不经过浮点——符号、补零、小数点拆分全在整数域完成（`printf %.2f`
  打 `LLONG_MAX / 100.0` 会漂 2 分）；`LLONG_MIN` 的绝对值在无符号域取
  （朴素的 `-(INT64_MIN)` 是未定义行为），i64 全域可精确格式化。语义由
  独立 C 原型（17/17 边界）先行验证，并与 oscar-paypal-lume 手搓的
  `money2()` 逐字节对齐后才落地。宿主侧触点：lang/builtins_str.c
  （实现）、lang/builtins.h、lang/interp.c（分发表）、lang/typecheck.c
  （名表 + 精确 arity）；`lang/PIN` 重钉到 lume-core `c2fd706`，
  PIN.manifest / PIN.lag 基线同步重录。二进制冒烟 13/13（含
  `decimals` 越界的 try() 错误通道）。

## [0.15.2] - 2026-12-05

### Fixed

- **GC 后把已清扫的内存页归还 OS（`malloc_trim(0)`）。** glibc 把 free
  后的 GC 堆页扣在 free list 上不还 OS，长驻 worker 的 RSS 因此单调
  爬向 cgroup 上限，直到被 OOM 杀掉——而存活堆其实恒定（~0.8 MiB）。
  实测 2-worker 博客：54 次文章页请求从 13.8 MiB 线性涨到 151 MiB；
  每次 GC 收尾加一次 `malloc_trim(0)` 后同一负载稳定在 ~30 MiB 并
  可回落。GC 每 `gc_threshold`（≤16 MiB，堆顶已在 0.15.1 的
  88edcef 收紧）分配至多触发一次，trim 遍历开销可忽略。
  仅 `__GLIBC__` 构建生效（musl 自带 madvise 归还，无需处理）。

## [0.15.1] - 2026-12-03

### Added

- **`hex_decode(s)` — hex → 原始字节串内建。** `hmac_sha256` 只返回 hex，
  SigV4 派生密钥链需要把每步 HMAC 的 hex 还原成原始字节作下一步 key。
  非偶数长度或非 hex 字符直接报错，不做静默截断。
- **`on_chunk` 流拦截钩子。** 响应流式输出时按 chunk 回调，网关可做
  usage 观测与计费解析，不改变响应内容、不重复扣费。
- **`num_str(x)` — 全精度往返数字格式化。** 整数保留精确 i64 拼写，
  浮点按 `%.15g`→`%.16g`→`%.17g` 逐档试探，取第一个 `strtod()` 能位级
  还原的拼写；`str()`/`json()` 仍是紧凑 `%g` 展示档。
- **`typeof(v)` — 运行时类型自省内建。** 返回 `null`/`bool`/`int`/`float`/`string`/
  `list`/`map`/`function`/`native`/`env` 名字符串。`type` 是编译期类型词，`typeof`
  补运行时自省：判断 `json()` 结果或未知 map 值类型不再靠手工猜。
- **`error(msg)` — 主动抛运行时错误。** 设 sticky VM error，未捕获则报错并以非零
  退出；`try(() => error("..."))` 可接住（返回 `{ ok: null, err: msg }`）。替代
  `1/0` 这类靠运行时崩溃凑退出码的 hack。
- **`let x;` / `let x: T;` — 无初始化声明。** 未注解的类型为 `any`（后续赋值自由），
  注解则保持 `T`；运行时初始为 `null`。`let tr;` 后分 if/else 赋值不必再
  `let tr = {};` 兜底。
- **默认参数 `func f(a, b = 3)`。** 尾部参数可带默认值（一旦出现默认值，其后的参数
  也必须默认——尾随约束）；调用时缺省参数以默认表达式填充，可引用外层变量与更早的
  参数（`b = a * 2`、`c = base`）。`func`/箭头/闭包三者通用。arity 检查按
  `required..arity` 区间（`expects 1 to 2 argument(s)`），默认值类型按参数注解强制。
- **`let x = null;` 无注解时统一为 `any`。** 声明类型放宽为 `any`，后续可赋任意值
  （`best = {...}` 或 `best = "s"`）；运行时值仍为 `null` 直到赋值。带注解
  （`let x: map = null`）则保持注解不变。

### Fixed

- **`str_match` / `regex` 支持内嵌 NUL。** regcomp/regexec 是 C 字符串 API，
  pattern 或 haystack 里的字节 0 会截断输入。改为在本侧做 1:1 备用字节
  转写（`regex_nul.h`），正则偏移不变，匹配出的 text/groups 再还原成 NUL。
- **`lang/` 与 lume-core 的 pin 同步。** pin 推到 `a80ec70`，`regex_nul.h`
  纳入同步集；`lume_str_abi.h` 保持 core-only（只有 rt.c 与 native emitter
  引用它，host 自带字符串内建）。


## [0.15.0] - 2026-11-26

### Added

- **梯度提升回归内建：`gbdt_fit` / `gbdt_predict`。** 零依赖的平方误差 GBDT 回归树，
  `.lume` 管线无需 sklearn 即可训练/打分信号模型。`gbdt_fit(X, y, rounds, depth,
  lr, min_leaf)` 返回 GC 持有的 model map（前序扁平树列表），`gbdt_predict(model, X)`
  对行矩阵打分。以自包含 `lang/builtins_math_gbdt.inc` 实现（gb_ 前缀 helper，
  不依赖任一树的本地 helper 名），四处登记（builtins.h / builtins_math.c /
  interp.c / typecheck.c）；与 lume-core 双树镜像，两份字节一致。解释器专用
  （同 `server{}`），本版无原生/LLVM 后端 parity、无分类、无缺失值处理。
  两棵树的二进制均在 `y = 2*x1 - x2` 冒烟测试上验证通过。
- **同步规则更新**：`lang/PIN.lag` 接受 GBDT 引入的 4 个 host-owned 文件 delta
  （builtins.h / builtins_math.c / interp.c / typecheck.c），`make check-sync`
  恢复通过。

## [0.14.2] - 2026-11-21

### Fixed

- **`stringify()`/`str()`/`print()` 浮点精度截断。** JSON/字符串序列化用
  `%g` 只保留 6 位有效数字，`cost_usd`/`error_rate` 等被截断
  （`2.141205` → `2.1412`）。新增 `lume_fmt_double()`（host-pinned
  `value.c`）：尝试 `%.*g` 从 1 到 17 位，取第一个能 `strtod` round-trip 的
  （Go `strconv 'g' -1` / `json.Marshal` 语义）；整数值走 `%lld`（避免
  `110.0` → `1.1e+02`）。常见值仍紧凑（`0.1` → `0.1`），高精度保留完整
  （`13.979032000000005` 原样）。替换 `json_append_value`/`vdom`/`print`/
  `str` 的 4 处 `%g`。这是 host 有意与 lume-core 的差异（`PIN.lag`
  accept-lag 记录）。

## [0.14.1] - 2026-11-21

### Added

- **`proxy_stream` 流式透传信封（HTTP 路由）。** 路由返回
  `{ proxy_stream: { url, method?, headers?, body?, timeout?, allow_private? } }`
  时，把上游 HTTP 响应**逐块**转发给客户端（读一块写一块，不缓冲整响应）：
  `builtins_http.c` 新增 `lume_http_relay()`（复用连接逻辑，按
  Content-Length / chunked / EOF 转发），`bridge.c` 识别信封并装
  `stream_fn`。响应透传状态码 + Content-Type + 安全头，不跟随重定向。
  与 `{ sse: [...] }` 预生成数组不同，这是**真流式**（SSE/长响应首字节
  更快、内存 O(块)）。见 `docs/LUME.md` 路由信封一节。

### Fixed

- **Built-in visitor stats: retention was never enforced.** `cleanup_visits`
  set `visit_last_cleanup` only *after* a successful delete, while the
  trigger guarded on `visit_last_cleanup > 0` — so on a fresh process the
  condition was false and the cleanup call was unreachable. `VISIT_RETENTION_DAYS`
  (default 90) therefore never deleted anything and the DB only grew. The
  timestamp is now stamped before the delete (a failed attempt is rate-limited
  to one per 24h instead of retrying on every request), `0` = "never cleaned"
  triggers one pass on the first visit, and `VISIT_RETENTION_DAYS<=0` skips it
  entirely.

- **Built-in visitor stats: 172.20–172.29 were counted as public.** The
  private-address check only enumerated `172.16–19` and `172.30–31`, so ten
  `/16`s inside `172.16.0.0/12` were treated as real visitors and inflated
  `total`/`uv`. Detection is now a numeric octet test over the whole `/12`
  (`is_172_private()`), shared with the new `ip_is_local()` helper.

- **Built-in visitor stats: `X-Forwarded-For` was trusted unconditionally.**
  The header is client-controlled, so anyone could spoof an IP to slip past
  `VISIT_EXCLUDE_IPS` (their own visits counted again) or inflate `uv`. New
  `VISIT_TRUST_XFF` policy: `auto` (default) honours XFF only when the peer
  itself is loopback/private — i.e. the request really came from a local
  reverse proxy; `1`/`0` force it on/off. Deployments exposed directly should
  set `0`.

- **Built-in visitor stats: duplicate routes shadow silently.** The module
  registers before the entry script and `agenthttpd_route()` does not check
  for duplicates (dispatch is first-registered-wins), so a project that keeps
  its own `/api/visit` is not rejected — the built-in handler quietly takes
  over and the project's own fields/dedup rules stop running. Documented as
  a hard migration step in `builtin_visits.c` and the config header.

### Changed

Privacy hardening for the built-in visitor stats (audited against the
minimum-necessity principle; IP + UA + path are personal information):

- **`path` no longer stores query strings and is capped at 200 chars.**
  Previously `path` was written verbatim, so a site sending `location.href`
  persisted `?email=…&q=…` into the analytics DB (verified against a live
  server). It is now cut at `?`/`#`, must be an in-site path (`/`-prefixed),
  and truncated to 200; `visitor` is capped at 64. The summary endpoint
  re-sanitizes on read so rows written before this change don't keep leaking
  query strings. `referrer` was already stripped.

- **`POST /api/visit` rejects malformed bodies instead of storing a phantom
  row.** A body that failed `json()` (or lacked `path`) used to fall back to
  defaults, insert `anon|/`, and answer `recorded:true` — a public, unauthenticated
  endpoint that anyone could use to inflate the table. Now it returns
  `{ok:null,err:…}` and writes nothing.

- **Loopback visits are dropped at record time.** The header claimed
  "self-visits never land on disk", but with no exclude list a `127.0.0.1`
  visit was stored (it was merely filtered during aggregation). Recording now
  drops loopback alongside `VISIT_EXCLUDE_IPS`. Note the interaction documented
  in the header: `VISIT_TRUST_XFF=0` plus a local reverse proxy leaves only
  the loopback peer, so stats would be empty — keep the default `auto` there.

- **`recent` masks client IPs by default** (IPv4 keeps its /24, IPv6 its first
  two groups) and only returns raw addresses when `VISIT_SHOW_RAW_IP=1`. The
  PIN is the only gate on this endpoint, and a PIN in a query string lands in
  upstream nginx/CDN access logs, so the blast radius of a leaked PIN is now
  bounded.

- **Per-IP throttle on the public beacon**: `VISIT_RATE_LIMIT_PER_MIN`
  (default 20, `0` disables). `visitor` is client-supplied, so the existing
  60s dedupe could be bypassed by changing it; the IP cap closes that path.

- **`Authorization: Bearer` is the documented way to pass `VISIT_PIN`.** The
  `?pin=` form still works for backward compatibility with existing dashboards
  (the contract is shared with nsbp / specpulse / tnsbp / lume-crm /
  lume-fastapi-web), but new callers should use the header.

- **Default retention lowered from 90 to 30 days.** Site analytics does not
  need a quarter of IP-level history. This applies to deployments that never
  set `VISIT_RETENTION_DAYS`: on their first beacon after upgrading, the
  cleanup prunes everything older than 30 days. Back up `visits.db` first if
  that history matters; set the variable explicitly to keep a longer window.

### Added

- **Optional IP de-identification: `VISIT_HASH_IP=1` + `VISIT_IP_SALT`.**
  With a salt configured, the table stores `sha256(salt + ":" + ip)` truncated
  to 16 hex chars instead of the address, and `uv` counts distinct hashes.
  The salt is mandatory on purpose — IPv4 is small enough that an unsalted
  digest is reversible by enumeration, i.e. fake anonymisation; without a salt
  the switch stays off and storage remains plaintext (documented fallback).
  Consequences, also documented: private/loopback peers are dropped **before**
  hashing (they can no longer be classified in the summary), and neither
  `VISIT_EXCLUDE_IPS` matching nor raw-IP lookback works on hashed rows.

## [0.13.1] - 2026-11-15

### Added

- **Startup `.env` loader.** `main.c` now reads `$LUME_ENV_FILE` (or
  `<script-dir>/.env` when unset) before the script runs and seeds `env()`
  with it, so per-deployment configuration (PINs, exclude lists, retention)
  can live in a gitignored file instead of scattered `run_args`. Set
  `LUME_NO_ENV=1` to disable; existing process environment variables are
  never overwritten (`setenv(..., 0)`). Plain `KEY=value`, quoted values,
  `export`, inline comments, `#` inside quotes, blank lines, and CRLF
  line endings are all handled.

- **Built-in visitor stats (`LUME_VISITS=1`).** The engine now embeds a
  `builtin://visits` DSL module (SQLite-backed) and auto-registers it before
  the entry script when `LUME_VISITS` is set:
  - `POST /api/visit` — record a visit (body `{path,referrer,visitor,ua,wd}`);
    drops the request's own IP / exclude-list IPs up front (privacy), and
    dedupes the same visitor within 60s.
  - `GET /api/visits?pin=` — `{total,today,uv,days,recent}` summary, gated
    by PIN (fail-closed: unset PIN or wrong PIN returns 403). Filters bots,
    private/loopback IPs and exclude-list IPs during aggregation.

  Configuration via `env()`/`.env`: `VISIT_PIN`, `VISIT_EXCLUDE_IPS`
  (comma-separated exact IPs or CIDRs), `VISIT_RETENTION_DAYS` (default 90),
  `VISIT_DB` (default `.data/visits.db`). The contract matches the
  per-project implementations (nsbp / specpulse / tnsbp / lume-crm /
  lume-fastapi-web), so an opted-in project can drop its own visits routes
  and gain the built-in ones. Unset `LUME_VISITS` leaves existing projects
  untouched (routes not registered).

  Internally `loader.c` grew an in-memory source loader
  (`load_module_source()`) and a pre-entry injection point; `loader.c` is
  now host-pinned in `scripts/sync-lang.py` (the hook calls host-only
  `builtin_visits.c` symbols).

## [0.13.0] - 2026-11-14

### Added

- **`http_*` returns `headers`.** The request builtins used to hand back only
  `{ok, status, body, err}`, so a script could send a `Cookie` header but never
  read the `Set-Cookie` that issued it. That made a whole class of protocols
  impossible to write in `.lume` — the common case being a router admin panel
  that hands out a session cookie on `GET /html/index.html` and then requires it
  for login and every request after. Such integrations had to stay in a
  sidecar in another language.

  Keys are lowercased because header names are case-insensitive while map keys
  are not; without normalisation the caller has to guess `"Set-Cookie"` vs
  `"set-cookie"`, and guessing wrong looks like "the header isn't there".
  Repeated headers are joined with `", "` (matching curl's rendering) rather
  than keeping only the last, which would silently drop a session cookie.

## [0.12.2] - 2026-11-01

### Fixed

- **Restored the linux-x64 release artifact.** v0.12.1 shipped without
  `lume-linux-x64-static.tar.gz`: the release workflow's `ubuntu-latest` job
  failed at `make`, while `ubuntu-24.04-arm` and `macos-14` both succeeded.
  Two causes, both fixed after the tag was cut:

  1. `agent-httpd` submodule pointer was at `f4d1cab`, where
     `parse_range` assigns `char *` from `strchr(const char *)` — GCC 15
     (the `ubuntu-latest` image) rejects that. Fixed in `e62c346`.
  2. Static link order: compression / jitterentropy libs must follow
     `-lcrypto`, and the jitterentropy dev package name differs per runner
     image (`24.04-arm` has none at all).

  Why this mattered beyond one platform: v0.12.1 is what every sibling project
  pins. Anything built with `--platform linux/amd64` — which includes every
  `docker buildx build` for a x64 target — got a 404 on the download and could
  not build at all.

### Changed

- `Dockerfile.scanner` runtime stage uses `alpine:3.20` instead of
  `debian:bookworm-slim` (116 MB → 19 MB). Only `curl`, CA certs and a
  non-root user are needed; the rest was Debian's base system.

## [0.12.0] - 2026-10-31

### Changed

- `LUME_VERSION` 0.11.0 → 0.12.0 (binary self-report 单一来源).
- Bumped vendored `agent-httpd` gitlink to v0.12.0 (`f4d1cab`) — 含 MCP
  tool-registry HTTP 端点、路由级 SSE、Referrer-Policy 放宽、以及
  `tools/call` 的 fail-closed 防御. **部署注意:** 改版本宏后须
  `rm -f build/*.o bin/lume` 再重建, 否则二进制自报旧 0.11.0.

## [0.11.0] - 2026-10-25

### Added

- Request map (`lang/bridge.c`): `origin` and `referer` fields, plus a
  generic `headers` map built from agent-httpd's new unknown-header
  capture (submodule `08884f0`) — node `serve.mts`-style Origin checks
  are now portable.
- Response envelope: optional `headers` map (RFC 9110 token names,
  CR/LF-free values, enforced with a loud 500) appended as response
  headers; a name matching a framework default security header
  suppresses that default (case-insensitive), so per-route
  `X-Frame-Options` / CSP overrides are expressible.
- `server { csp = "..." }`: server-wide Content-Security-Policy
  replacing the built-in default (CR/LF rejected at ingest). Backed by
  `agenthttpd_config.csp` (submodule `08884f0`) and mirrored on the
  lume-core native serve path, so both serve paths behave alike.

### Changed

- Outbound HTTP timeout cap 60s → 600s (`lang/builtins_http.c`,
  mirrored from lume-core `80ac91a`); `opts.timeout` still tightens
  per call. Slow upstreams (300s refresh proxies) no longer 502.

### Fixed

- `lang/` synced to lume-core `v0.10.1` (`95abfbb`): `lang/loader.c` gains
  the per-run latch reset (vm->error / error_msg / stack_count cleared at
  `loader_run` entry) — an embedded host calling `loader_run` twice on one
  VM handle used to silently no-op the second exec after an aborted one.
  PIN bumped `v0.9.3-53` → `v0.10.1`.
- agent-httpd gitlink bumped to `3ff62f9` (ubuntu-smoke CI job).
- CI: `check-sync` upgraded to real drift detection — the job now checks
  out `erishen/lume-core` next to the host checkout and runs
  `sync-lang.py check` against the pinned commit, catching upstream
  changes to synced files (the loader.c drift above) that the committed-md5
  leg alone could not.

- Hand-merged from lume-core: cast accessors answer in the cast's own
  type (`lang/builtins.c` — the fallback default converts over the same
  bridge the direct cast builds, so `int(m, "k", true)` answers `1`, not
  `true`), and `/` on two integers types as float in the checker
  (`lang/typecheck_expr.c`) — the interpreter's long-standing behavior
  the static type used to contradict. Closes the five-run CI red on
  lume-core `ci.yml` (accessor compile refusal + the integer-division
  bit-pattern print it was hiding).

- **Family version alignment to lume-core `v0.11.0`.** `LUME_VERSION`
  bumped `0.8.1 → 0.11.0` so the host's self-reported version matches the
  coordinated lume-core `v0.11.0` release. The agent-httpd submodule pin
  (`3ff62f9`) is exactly the agent-httpd `v0.11.0` commit, keeping the
  mirror debt clean. `lang/PIN` is intentionally left at lume-core
  `06dcfec` (accept-lag discipline — no `sync-lang`); the vendored
  `lang/` tree tracks core one commit behind `v0.11.0`.

## [0.8.0] - 2026-10-22

### Added

- Compile-time builtin arity contract hand-merged from core (`1a2aa80` +
  `172fe01` current tree): the `LUME_BUILTIN_SIG` signature table
  (exact / variadic / min-max) validates builtin call shapes at compile
  time — `bool`/`json`/`stringify` are 1-arg, the `str/int/float(map, key)`
  three-argument accessor forms included. `type_func` split into
  `type_func_arity`; the host smoke suite covers the exact/variadic/
  mismatch rejections.
- `make deepcheck` privacy gate (`check-tree-privacy.sh --history`):
  batch-all-objects blob set vs `rev-list --objects --all` reachability —
  unreachable (loose) blobs must be zero, HEAD must survive. Not part of
  the `make test` aggregate; run on demand before releases.
- SSR relay `react_prefix` (`87e284f`): configurable relay prefix +
  reserved-path exclusion, closing the `bridge.c` config-field contract
  with agent-httpd `6bab252` — a fresh `clone --recurse-submodules` now
  reproduces the React SSR relay end to end.

### Fixed

- P9 for-in inline-temp GC root loss, hand-merged from core `475e099`
  (`effa2b2`): an inline iterable was popped off the VM stack before the
  loop body ran, so GC only rooted the stack below it and any body
  allocation past the 2 MiB threshold collected the iterable mid-iteration
  (use-after-free — the `chinese/server.lume` crash chain). The iterable
  now stays on the stack across the whole loop. Regression legs:
  `tests/for-in-gc.lume` plus `examples/minimal-server-gc.lume` with
  `run_all.sh` 4e (HTTP bracket side asserts `1799970000`); the HTTP leg
  runs on Linux CI (Windows builds have no HTTP bridge).

### Changed

- `lang/` PIN bumped to lume-core `5bd5f04` (`v0.9.3-53`); statistical
  builtins hand-merged (`dfdacf0`); `value.c` pinned host-owned with
  upstream lag tracked (core's OBJ_SQLTX sql-tx mark+release must not
  overwrite the host's sql surface — `fb9bff1`); abac `respond()` unified
  to an anonymous 3-field map so native backends compile (`2b3b624`).
- agent-httpd submodule gitlink bumped `b998e7f` → `23b1c4e` (react_prefix
  /SSR relay on main, remote-reachable; clone verified).
- `LUME_VERSION` bumped `0.7.3` → `0.8.0` (Makefile line 29, single source
  for `lume --version`); the machine-readable version now self-reports
  `0.8.0`.

## [0.7.3] - 2026-10-19

### Changed

- `lang/` synced to lume-core `v0.9.3` (`sha 4f24037`) — `lang/lexer.c`
  now supports scientific notation (`e`/`E` exponent) in numeric literals,
  matching `1e5` / `2.3E-4` style constants. `lang/PIN` and
  `lang/PIN.manifest` refreshed accordingly.
- `LUME_VERSION` bumped `0.7.2` → `0.7.3` (Makefile line 29, single source
  for `lume --version`); the machine-readable version now self-reports
  `0.7.3`.

## [0.7.2] - 2026-10-19

### Changed

- `agent-httpd` submodule pinned to `ee18006` — adds a `.gitattributes`
  (`* text=auto eol=lf` plus an explicit binary list: `*.gz *.class
  *.jar *.png *.jpg *.jpeg *.gif *.ico *.woff *.woff2 *.ttf *.eot *.db
  *.sqlite *.sqlite3 *.pem *.crt *.key *.pdf`). The vendored agent service
  now keeps LF line endings on every platform; the Windows default
  `core.autocrlf=true` would otherwise CRLF the sources on clone. Pure
  cross-platform hygiene for the embedded tree — no runtime or binary
  change.

## [0.7.1] - 2026-10-19

### Fixed — fold in the two upstream memory-safety fixes (lume-core 59ac8a4)

- `lang/typecheck.c` (host-owned, hand-merged from core `de00906`): the
  Pass-C `calloc`'d param scratch was orphaned after `type_func()` started
  copying params (P2 Stage 1) — leaked 40 bytes per module that declares
  functions, caught by CI LeakSanitizer. Now arena-owned, matching
  `N_FUNC_LIT`.
- `lang/lexer.c` (synced from core `59ac8a4`): `lex_istr`'s `EXPR_STR`
  escape skip `p += 2` is now guarded so a trailing backslash at EOF no
  longer reads one byte past the buffer (ASan heap-buffer-overflow).

## [0.7.0] - 2026-10-19

### Added

- `sha256()` / `hmac_sha256()` / `base64_encode()` / `base64_decode()`
  builtins, with the SHA-256 implementation vendored from lume-core
  `compat/` and compiled into the host build — the DSL can now sign
  requests and emit HTTP Basic credentials (accepted upstream from
  lume-core v0.8.0; covered by `tests/test-crypto.lume`).
- Type annotations for `fn` values (`fn(int, string) -> bool`) with
  funclit capture fields, hand-merged from upstream.
- Route table capacity raised 32 → 128 (`MAX_AL_ROUTES`, both definition
  sites changed together).
- `rea-demo` (reverse-engineering MCP service, with homepage examples and
  agent steering away from the 170-tool guessing spiral) and
  `serena-demo` (source-analysis MCP service, `lang/` mounted as the
  analysis target; MCP responses anchored on the JSON-RPC frame).

### Fixed

- The typechecker validated only the LEFT operand of an arithmetic
  expression, so `1 + "x"` passed `--check` and then blew up at runtime —
  a `watch` hot-reload then "recovered" by restarting the child, killing
  the served app. Both operands must now be numeric (`type_compat(FLOAT)`).
- `ty_str`'s diagnostic spelling sized its `snprintf` calls with the ring
  pointer (8 bytes) instead of the ring slot (128), truncating type names
  longer than 7 characters in checker messages. Hand-merged from
  lume-core @ `98ceb48`.
- The interpreter's JSON parse errors now carry the same shape as the
  native emitter's (5xx body matches what `--compile` runs produce).
- `native_split` wraps its root list so the GC can no longer collect it
  mid-call (use-after-free).
- Windows build: duplicate http stubs dropped, the POSIX regex builtins
  vendored (no more `-lgnurx` dependency).

### Security

- Privacy gate: `check-tree-privacy.sh` ported and wired as
  `make treecheck`, with a CI leg that fails the build on any leak at
  HEAD; the 2026-10-18 history scrub is documented in the script, and a
  Dockerfile comment carrying a real build-machine path was replaced with
  a `/Users/<user>` placeholder.

### Sync

- Pinned lume-core v0.8.0 (`436b744`) → v0.9.0 lineage (`c9271a6`): the
  P2 bump-arena regime (parser + Asg/arm-scope strings) rides the synced
  `lang/` files; pinned drift converged byte-for-byte along the way.
- `agent-httpd` submodule bumped to `f1c0047` (v0.4.0): sqlite guard
  mirror + portfolio-escape fix, auth hot-reload, MCP frame fixes.

## [0.6.3] - 2026-10-11

### Added

- `lang/` hand-merged upstream lume-core @ `1435930` (pin `6e7a691` →
  `1435930`): the DSL gains `sort(list)` (in-place, homogeneous
  int/float/string, exact i64 ordering) and `str_match(pattern, text)` /
  `regex` (POSIX ERE findall → `[{text, index, groups}]`), and the outbound
  HTTP builtins now honor `NO_PROXY` / `no_proxy` (`.domain` suffix, exact
  host/IP, `*`, optional `:port`; `LUME_NO_PROXY` wins over
  `LUME_HTTP_PROXY`). Host-only parts kept: `HTTP_DBG` debug logging,
  proxy-failure direct-connect fallback, `sql_*` registrations.

### Fixed

- READMEs (en/zh) no longer claim the DSL has no outbound HTTP builtin —
  `http_get`/`http_post`/`http_put`/`http_patch`/`http_delete` are compiled
  in (via the pinned lume-core `lang/builtins_http.c`), so an untrusted
  script can exfiltrate data to a public endpoint. The security notes now
  state the real surface: private/reserved addresses are refused by
  default, scripts must be audited, and `--no-net` / `LUME_NO_NET=1` kills
  all outbound sockets. `lang/` layout stats refreshed (36 files /
  ~11.3k lines; 21 synced / 14 host-owned / 6 host-only per
  `make check-sync`).

### Build

- `LUME_VERSION` bumped to 0.6.3 (landed just after the tag, together
  with compiling the vendored SHA-256 — the binary now self-reports the
  release version).

## [0.6.2] - 2026-10-09

### Added

- `lume --version` / `-V` now prints the build version (`LUME_VERSION`,
  injected by the Makefile as a single source of truth) so an installed
  binary self-reports the same version as the GitHub Release tag it shipped
  from; the flag is listed in `--help`.
- Response envelopes can now carry `cache_control`: a map returned by a route
  handler (or by `respond`-style helpers) may set the `cache_control` key, and
  it is forwarded verbatim as the `Cache-Control` response header. The field is
  absent by default (each request memsets the response, so no header is
  emitted unless set) — pair it with `PURGE_CLIENT_CACHE` on the HTTP engine
  when a route serves staleable content. Daoye-signal's dashboard uses
  `cache_control: "no-store"` on every JSON endpoint.

- Route handlers now see `req.query` (raw query string without the `?`;
  null when absent) and `req.query_params` (URL-decoded map; a segment
  without `=` gets an empty value, repeated keys last-wins, `+` decodes
  to space).

- `examples/react-ssr.lume` (:8085, `make react-ssr`): a React SSR content
  page driven by a resident node backend — the `server` block sets
  `react_socket` (`./.data/react-ssr.sock`) and the built-in HTTP engine
  FastCGI-relays `/react/*` to `bin/react-ssr-server` (built from
  `frontend/react-ssr/` TSX by `pnpm install` + `scripts/build-react-ssr.sh`;
  `make react-ssr` builds, starts the backend, then runs lume). React components render with `react-dom/server`
  `renderToString` + `StaticRouter` — `/react`, `/react/about`,
  `/react/counter` all server-render; query strings (`?name=Ada&message=hi`)
  are relayed and echoed. No CGI fork, no Lume vdom. Without the backend,
  `/react` degrades to the static `www/react/home.html` shell.

### Fixed

- Route handler lookup now matches the path with the query string stripped
  (the framework already dispatched on the stripped path, but the DSL shim
  compared the full URI, so any `/echo?a=1` request fell through to a 404).

- Call-argument lists now accept a trailing comma (`f(a, b,)`), matching
  list and map literals; previously the extra comma made the parser try to
  parse the closing paren as another expression.

## [0.2.0] - 2026-09-25

### Security

- `env()` masks credential-named environment variables (`*API_KEY`, `*TOKEN`,
  `*SECRET`, `*PASSWORD`, `*CREDENTIAL`, case-insensitive, word-boundary
  match) from `.lume` scripts — they read as `null`. The runtime still reads
  them itself; config-like names (`HTPASSWD_FILE`, ...) are unaffected.
- Startup prints a one-time stderr WARNING when the server binds a
  non-loopback address with Basic Auth off, noting that /chat, /dsl and the
  SQL data behind them are reachable by any host that can reach the port.
- Session retention is configurable via `SESSION_TTL_DAYS` (default 30,
  `0` disables the sweep; memory.json is never pruned).
- README/README.zh.md document the privacy posture: chat + SQLite schema ride
  along to the configured `LLM_API_URL` endpoint; `.lume` files are trusted
  code (only run authored/audited scripts); data backup/deletion is
  user-managed.

### Changed

- /dsl page UI overhaul: sections now render as cards, a status badge
  shows data readiness / row count / errors, tables get styled headers,
  zebra striping, right-aligned numeric columns and monospace symbol
  cells, and the code sample sits in a proper code panel. The page's
  Tailwind utilities were previously never emitted because `dsl.tsx`
  was missing from `app.css` `@source` — tables and the bare `<pre>`
  had no styles at all; the source list now includes it.

## [0.1.2] - 2026-09-25

### Added

- `for` loops in both forms: C-style `for (init; cond; incr)` (all three
  optional) and iteration `for (x in xs)` / `for (let x in xs)` over a
  list's items or a map's keys (sorted). `for (;;)` is an infinite loop.
- `break` / `continue` in `for` and `while`; both are statically rejected
  outside a loop (typechecker tracks loop nesting, function-local).
- Collection builtins: `range(stop)` / `range(start, stop, step)`,
  `map(fn, list)`, `filter(fn, list)`, `reduce(fn, list, init)` — the fn
  forms accept named functions and lambdas and run through the shared call
  machinery (GC-rooted, `return`/`?` unwinding intact).
- Adjacent string literals merge JS-style: `"a" "b"` is `"ab"` (merged at
  parse time pre-escape, so `\n` / `\"` inside either part keep meaning
  across the join). Non-string neighbours still error as before.
- SQL builtins: `sql_query(sql[, params])` / `sql_query(path, sql[, params])`
  (read-only SELECT returning a list of row maps) and `sql_write(sql[,
  params])` / `sql_write(path, sql[, params])` (guarded INSERT / UPDATE /
  DELETE with mandatory WHERE, or CREATE TABLE for a new table; returns
  affected rows, 0 for DDL). `params` binds `?` placeholders via
  sqlite3_bind_* — values never enter the SQL text, so the guardrails see
  only the statement skeleton and injection through a parameter value is
  impossible (quotes, `;`, `--`, DDL keywords in a value are inert). The
  single-statement checks, SELECT-only read and write allow-list are shared
  with the agent chat tools via agent-httpd's exported `sqlite_query_json`
  / `sqlite_write_exec` — one guardrail implementation, no duplication. The
  default database comes from env `SQLITE_DB`; an explicit path opens any
  SQLite file (read-only for queries).
- Typecheck: un-annotated list literals may mix element types (element
  type falls back to `any`), needed for heterogeneous `?` parameter lists
  like `[3, "c"]`; annotated lists stay homogeneous.
- `sqlite-write` example grows a /dsl demo page (chat UI gains a DSL entry
  in the shared nav) and the page migrated from Lume SSR to a React
  client that fetches the `/dsl/data` JSON API.

### Changed

- Release assets are now tarballs (`lume-<os>-<arch>.tar.gz`) containing
  `bin/lume` plus the web UI (`www`, including the esbuild bundles that
  are gitignored in the repo), `examples/`, `docs/` and the READMEs —
  a bare binary alone cannot serve /chat /dsl because the docroot
  resolves `./www` from the working directory. Each tarball ships with a
  `.sha256` sidecar; `install.sh` downloads the tarball, puts the binary
  in `~/.local/bin` and the web UI/examples/docs in `~/.local/share/lume`.
- `install.sh`: installs from the tarball (needs `tar`), still honors
  `LUME_VERSION` / `LUME_PREFIX` / `LUME_SHA256` (checksum now applies to
  the tarball).

## [0.1.1] - 2026-09-25

### Added

- `--help` / `-h` CLI flag: prints usage and exits 0 (previously fell into
  the unknown-flag error path and exited 2).
- One-command installer `install.sh`
  (`curl -sSfL https://raw.githubusercontent.com/erishen/lume/main/install.sh | sh`)
  — downloads the platform binary from GitHub Releases to `~/.local/bin/lume`;
  `LUME_VERSION` / `LUME_PREFIX` / `LUME_SHA256` overrides.
- Prebuilt binaries for all four platforms (linux-x64/arm64, darwin-x64/arm64)
  as `lume-<os>-<arch>`, built by a GitHub Actions matrix and attached to the
  release on tag push; the same matrix runs on push/PR to catch cross-platform
  build failures before a tag is cut. (darwin-x64 was delayed on 0.1.1 by a
  starved macos-13 runner and shipped with 0.1.2 via cross-compilation.)

## [0.1.0] - 2026-09-24

Initial release — a self-contained agent DSL server (one C11 binary serving
static sites, JSON APIs, SSE chat, agent tools and SSR pages).

### Added

- Lume DSL: lexer/parser/type-checker/tree-walking interpreter with `el()`
  and `html()` page builders, agent-httpd bridge (HTTP, chat SSE, MCP, tools).
- Product API (`iquest`): weekly report archive + approval settings endpoint
  with whitelisted keys, same-origin CSRF guard, atomic .env write-back.
- Native SQLite: `sql_query` (read-only, physically enforced via
  `SQLITE_OPEN_READONLY`), opt-in guarded `sql_write`, `sql_tables`,
  `sql_schema` — no Python, no MCP stdio process.
- Text2SQL: live schema + data discipline injected into the chat system
  prompt (DataPulse-style describe), cached by db mtime.
- `lock_file(path, wait_ms?)` / `unlock_file()` built-ins: flock-based
  advisory lock (auto-released on process death), serializing invest ledger
  read-modify-write across workers.
- `write_file` is atomic: payload goes to a sibling `.tmp.<pid>` file renamed
  over the target; created files are `fchmod`'d 0600.
- invest weekly reports get a `YYYYMMDD_HHMM` timestamp — same-day
  regenerations no longer overwrite each other.
- Kubernetes manifests (`docker/k8s/`): invest / hub deployments with Basic
  Auth from a Kubernetes Secret.
- Six examples: demo / hello / invest / hub / lang-basics / sqlite-write.
- Tooling: `make dev|invest|hub|demo-sqlite|test|check|clean`, `make asan`
  (ASan/UBSan), `make vsix` (VS Code extension pack), `make ui` (esbuild /
  Tailwind frontend bundles).
- CI: GitHub Actions (test + asan) with agent-httpd vendored as a git
  submodule pinned by gitlink.
- Docker: two-stage image rebuilding the C binary inside a Linux container;
  compose stack for invest / hub behind Basic Auth.

### Changed

- `examples/invest.lume` and the frontend report/date handling accept the new
  timestamped report names.
- invest default tool whitelist is read-only; `sql_write` is opt-in via the
  whitelist (`HARNESS_TOOLS_ALLOW`).

### Security

- Same-origin guard covers **GET and POST** product endpoints
  (`/api/reports`, `/api/reports/*`, `/api/settings`): cross-origin browser
  reads are rejected 403 (DNS-rebinding style theft), `Origin: null`
  rejected, origin-less curl / local scripts still work.
- invest server binds `127.0.0.1` by default (loopback only); dead
  `write_file` entry removed from the invest tool allow-list; cross-border
  data disclosure banner + privacy policy added to the settings page.
- Settings endpoint redacts `env_file` and upstream URLs (`configured`/`null`),
  provider control characters rejected (400), write-back refused when
  `IQUEST_ENV_FILE` is unset.
- Portfolio ledger write path: per-process flock + atomic rename; load
  failure prints an explicit corruption warning instead of silently
  continuing with an empty ledger.
- Private data permissions: `.data` 0700 via `mkdir`, mcp config written with
  `fchmod 0600`, session files 0600, access logs never record query strings.
- Frontend has zero third-party calls; `read_file` jailed to web root; MCP
  children get LLM keys unset; sessions TTL 30 days.
