# Lume

[English](README.md) | [简体中文](README.zh.md)

> 读音：**lu-mé**（/luˈmeɪ/，两音节，重音在后）。

![CI](https://github.com/erishen/lume/actions/workflows/ci.yml/badge.svg)

单二进制 **C11 后端框架**:业务逻辑写在 `.lume` 脚本里,一个自包含可执行文件
(linux/amd64 静态二进制约 12.5MB,release 包 5.0MB)直接伺服静态站点 + JSON
API + SSE 聊天 + LLM Agent 工具 + SSR 页面,自带原生 SQLite。没有 Node 运行
时、没有 nginx、没有独立 React 后端——静态页直接 COPY 进二进制旁,聊天走进
程内 SSE,工具注册在进程内。

> ℹ️ 与 [lumeland/lume](https://github.com/lumeland/lume)(Deno 静态站点生成器)
> 及 [lume/lume](https://github.com/lume/lume)(CSS3D/WebGL UI 工具包)**无关联**
> ——只是恰好同名的不同项目。

Lume 是 DSL 层,HTTP/聊天/MCP/会话由 [agent-httpd](agent-httpd/) submodule
提供,静态链 `libagenthttpd.a`。agent-httpd 版本由 gitlink 锁定(见 `.gitmodules`),
clone 用 `git clone --recurse-submodules`,或 clone 后 `git submodule update --init`。

## ⚠️ 安全 —— 暴露端口前必读

Lume 的 HTTP 服务器**自身不带鉴权**。聊天端点(`/react/api/chat`)能驱动
`fs` 工具读写文件,因此**任何能连上端口的人都能用 `/chat` 并读取本地文件**。
请把端口视作「可信、仅本地回环」的攻击面:

- **绑定回环地址**(`127.0.0.1`),或放到带鉴权的反向代理后面。切勿把端口暴露给
  不可信的局域网/公网。
- **非回环绑定时务必开启 Basic Auth**。容器部署通过内置 `htpasswd` + `.env` 实现;
  **本地的 `make dev` / `make invest` 默认不开启鉴权**——只在 `localhost` 用。
- **Basic Auth 门是全局的**——内置路由与 `.lume` 脚本里声明的自定义路由共用同一道
  前置门(`http.c`/`event.c` 在路由分发之前校验)。哈希格式:bcrypt
  (`$2a$/$2b$/$2y$`)走 lume 自带可移植校验器,全平台一致;`$5$`/`$6$` 走系统
  libcrypt,Linux(glibc/musl)正常,**macOS/BSD 的 libcrypt 只有 DES**——那里
  `$5$`/`$6$` 条目会永远拒绝(启动时会打响亮警告),可移植的 htpasswd 文件请用
  `htpasswd -bnB` 生成 bcrypt。
- **数据出境**。设置 `LLM_API_KEY` 后,聊天内容、会话记忆与 SQLite schema 会发往
  `LLM_API_URL`。若用公网/第三方 provider,这在 PIPL 意义下属于「向第三方提供个人
  信息」——应用内的设置/发现页已做披露,但若用他人数据来跑,需自备隐私告知与同意流。
- **同源守卫**。iquest 的 `/api/reports` 与 `/api/settings` 跨源读写均被拒;原生聊天端点
  (`/react/api/chat`) 在 agent-httpd 里同样有「同源 + 仅 POST」校验(`chat_origin_ok`),
  跨站浏览器请求会在生成/写会话前被 403 拒绝。无 `Origin` 的请求(非浏览器/测试)仍放行,
  所以上面的网络边界仍是主防线。

## 快速开始

```bash
make dev          # demo 完整示例            → http://localhost:8081
make dev-minimal  # hello 最小入门           → http://localhost:8082
make invest       # invest 投资助手产品      → http://localhost:8082
make hub          # hub 网关能力台           → http://localhost:8083

make test         # 全部测试:C 单测 + 工具派发 + 真实 HTTP/SSE + GC 压测
make check        # 只做类型检查,不启动
make clean        # 删 build/ 与 bin/
```

`make dev` 起的是 `examples/demo.lume`,浏览器看 `/`(首页)、`/counter`
(服务器状态)、`/chat`(Agent 聊天)、`/hello`(纯 API)。

### 核实"单二进制"这条主张

核心卖点是一个 C11 二进制(语言运行时 + `agent-httpd`)同时提供静态资源、JSON API、SSE 聊天、LLM 工具与 SQLite——没有 Node 运行时、没有 nginx、没有独立后端。怎么核实:

| 主张 | 怎么查 |
|---|---|
| 自包含、零动态依赖 | release tarball 是**静态链接**(`-static -Wl,--gc-sections`),丢进 `scratch`/`alpine` 就能跑——见「容器」 |
| 这个二进制里的能力 | `make test`——C 单测 + 工具派发 + **真实 HTTP/SSE** + GC 压力(e2e 那条腿 `tests/run_all.sh` 会起真服务器跑) |
| 生产部署里的体积 | `https://lume-crm.erishen.cn` 是已上线实例;全部 release 资产(6 个包:Linux 4 个动态/静态,macOS 2 个仅动态)合计约 13.2 MB |

> 体积均按 release 资产实测,不是本机 dev 构建(`bin/lume` 约 0.6 MB,动态、带 `-g`)。对照 v0.16.1 的 GitHub release:`lume-linux-x64-static.tar.gz` 5.1 MB(静态二进制 + `install.sh`)、`lume-linux-arm64-static.tar.gz` 3.9 MB;`lume-linux-x64.tar.gz` 1.3 MB(动态二进制 + `www/` + `examples/` + `docs/`)、`lume-linux-arm64.tar.gz` 1.3 MB;`lume-darwin-arm64.tar.gz` 0.8 MB、`lume-darwin-x64.tar.gz` 0.8 MB —— macOS 不支持静态链接,所以 darwin 只有动态包,「4 平台 × 动态/静态 8 个包」这个说法一直不成立。用 tag 构建(`.github/workflows/release.yml`)复现,或直接 `gh release view v0.16.1 --json assets` 读数字。

依赖:编译器(cc)、`node` + `pnpm`(只用于 `make ui` 打前端产物)。前端源码在
`frontend/src/`,产物进 `www/`——`www/` 里的 `*.js` / `*.css` 是构建产物
(已在 `.gitignore` 排除),手写的 HTML 壳 `www/*/index.html` 等才是源码。

## 安装

每个 GitHub Release 都附带预编译产物,一条命令安装:

```bash
curl -sSfL https://raw.githubusercontent.com/erishen/lume/main/install.sh | sh
```

按平台下载 `lume-<os>-<arch>.tar.gz`(macOS arm64/x64、Linux arm64/x64;
需要 `curl`/`wget` + `tar`):二进制落在 `~/.local/bin/lume`,Web UI(`www`)、
`examples/` 与 `docs/` 落在 `~/.local/share/lume` —— 打包的 /chat /dsl 演示页
依赖这些文件,因为 docroot 从工作目录解析 `./www`。跑演示:

```bash
cd ~/.local/share/lume && ~/.local/bin/lume examples/sqlite-write.lume
# 然后打开 http://127.0.0.1:8084/chat (或 /dsl)
```

可覆盖:

- `LUME_VERSION=v0.1.0` —— 锁定具体版本而非 latest
- `LUME_PREFIX=/opt/lume` —— 安装根目录(二进制落在 `$PREFIX/bin`)
- `LUME_SHA256=<hex>` —— 校验下载 tarball 的 sha256

安装脚本与二进制都挂在 GitHub Releases 上——不需要 npm registry 或包管理器。
想自己编译或跑容器,见上面的快速开始与容器章节。

## 目录

| 路径 | 内容 |
|---|---|
| `lang/` | 词法/语法/类型检查/树遍历解释器 + agent-httpd 桥接,36 个文件共 ~11.3k 行 C11。**钉住**自兄弟项目 lume-core 的语言树(见 `lang/PIN`),分三桶:21 个 *synced* 与上游逐字节同、14 个 *host_owned* 宿主自持永不覆盖(桥接与构建层的自有代码)、6 个 *host-only* 上游从未有。升级 pin 用 `make sync-lang`;漂移检查 `make check-sync`,synced 文件一改就失败;host_owned 落后上游**只报告不失败**(CI 跑的就是这条,上游不可达时退到 `lang/PIN.manifest` 基线比对) |
| `examples/` | 12 个 `.lume` 入口文件(另有 5 个它们 `import` 的复用库;测试入口 http-live-test 未计入):hello / lang-basics / demo / react-ssr / invest / abac / modules-server / query-demo / hub / sqlite-write / rea-demo / serena-demo,另有库文件 invest/ledger.lume(组合工具)、abac/policy.lume(ABAC 策略引擎)、demo/ui.lume(SSR 页面组件)、modules/app.lume、modules/tax.lume |
| `frontend/` | React 18 + TS + Tailwind 4 客户端,esbuild `--splitting` 打包 |
| `www/` | docroot:手写 HTML 壳 + 构建产物(混合,勿整体删) |
| `tests/` | C 单测(`smoke.c`) + 工具派发(`tools_driver.c`) + 端到端(`run_all.sh`) |
| `docker/` | 两阶段 Dockerfile(容器内重编 C)+ compose(invest / hub 两个 service)+ 专用 `rea-demo` 镜像(ubuntu:24.04 + node 24 + rea-agents + Ghidra,见 `docker/rea-demo.Dockerfile`)与 `serena-demo` 镜像(ubuntu:24.04 + python3 + clangd + serena-agent,见 `docker/serena-demo.Dockerfile`) |
| `editor/lume-vscode/` | VS Code 语法高亮扩展——扩展市场搜「Lume DSL」(ID `erishen.lume`) |
| `docs/` | 完整文档,见下 |

## 文档

- [docs/LUME.md](docs/LUME.md) —— **用户指南**:语言速览(类型/控制流/Result)、
  内建函数、路由与工具注册、`el()`/`html()` 两套页面写法、SSR 序列化细节、
  Agent 聊天接线与 `/react/api/chat` SSE 事件信封、服务器状态铁律。
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) —— **开发文档**:目录结构、
  解释器核心约定(改代码前必读)、怎么加内建函数/新语句/新类型、测试约定、
  UI 层分层、Agent/LLM 接线、已知约定与坑。
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) —— **架构文档**:系统全景与
  设计决策、进程/内存模型、分层架构、请求生命周期、部署拓扑与安全边界。
- [docs/TIMESERIES.md](docs/TIMESERIES.md) —— **存储决策**:为什么时序数据
  不做专用后端也不链客户端,附实测写入/读取数字、批量写 + 物化 rollup 的做法,
  以及什么条件下重新讨论。

## 运维端点

二进制自带两个运维端点，和所有路由一样在限流与鉴权闸门之后，不需要自己写
`.lume` 路由。

- **`/metrics`** —— Prometheus 文本格式(v0.0.4)，像 `/health` 一样内联返回。
  计数器放在 fork 任何 worker 之前建好的同一块共享映射里，主循环和每个 worker
  加的是同一批格子：`agenthttpd_requests_total{path="fast|slow"}`、
  `agenthttpd_responses_total{status="1xx".."5xx"}`、
  `agenthttpd_workers_busy` / `_total`、`agenthttpd_slow_queue_depth`、
  `agenthttpd_slow_wait_ms_max`、`agenthttpd_agent_slots_taken` / `_max`、
  `agenthttpd_chat_upstream_retries_total`、`agenthttpd_cgi_errors_total`、
  `agenthttpd_pool_rejected_total`、`agenthttpd_uptime_seconds`。共享映射建不起来时
  端点照样回 200 并在正文里说明——宁可无计量，也不让服务起不来。
- **`/evidence`** —— 只读的 Verified Execution 审计链，读 `LUME_EVIDENCE_DIR`
  指向的目录。`GET /evidence` 回索引(`"schema":"lume-evidence-index/1"`)，
  字段为 `configured`、`dir_name`、`truncated`、`records[]`(`run_id` / `mtime` /
  `size`，最新在前，最多 128 条)与 `verify`；`GET /evidence/<run_id>` 原样回一条
  记录(1 MiB 上限)。抓取时要知道的几件事：`dir_name` 只给挂载点的叶子名，配置的
  路径永不回吐；记录超过 128 条时 `truncated` 为 true，空答案不会假装是全部；
  `run_id` 只接受 `[A-Za-z0-9._-]` 的单段；`LUME_EVIDENCE_DIR` 未设时仍回 200 且
  `configured:false`，目录不存在回空索引。只有 GET/HEAD，写方法一律 405。只有
  普通文件算记录：名字对但是符号链接或目录的条目既不列出也不可取，因为证据树是流水线
  写的，别人放进去的链接不该变成一次文件读取。`/metrics` 与 `/evidence` 都回
  `Cache-Control: no-store`——审计链是快照，不是可以拿来复读的文档。

## 容器

```bash
cd lume && docker compose -f docker/docker-compose.yml up -d --build
```

单镜像 `lume:latest`,compose 里 `invest`(宿主 `127.0.0.1:18082`)/ `hub`
(`127.0.0.1:18083`)两个 service 各自只换 `examples/<name>.lume` + 端口 +
白名单 env,共用同一棵 docroot。构建 context 是 `lume/` 仓库根(agent-httpd
是 submodule,在仓库内),context 里 `cd lume && docker build -f docker/Dockerfile`
即可——Lume 要静态链 `agent-httpd` 的 `libagenthttpd.a`,而宿主编出来的是
Mach-O,必须在 Linux 容器内重编。

另有一个 `rea-demo` service(`127.0.0.1:18084`),由专用镜像
(`docker/rea-demo.Dockerfile`,ubuntu:24.04 + node 24 + `rea-agents@6.4.0`
+ Ghidra 12.1.4)构建,演示 REA 逆向工程 MCP(`rea__*` 工具共 170 个)以
resident stdio 形式接入 agent-httpd。rea 需要 node 运行时,与 scratch 最小化
主镜像刻意隔离,接线与构建说明(含 arm64 Ghidra decompiler 源码构建)见
`examples/rea-demo.lume` 与 Dockerfile 头部注释。

与之互补的 `serena-demo` service(`127.0.0.1:18085`),由
`docker/serena-demo.Dockerfile`(ubuntu:24.04 + python3 + clangd +
serena-agent,源码取自宿主 checkout 复制进 `docker/serena-src/`)构建,演示
Serena(oraios/serena,Oraios AI)——LSP 符号级**源码** MCP(`serena__*`
工具,config 切 `agent_interface: tools`)同款接入。两者覆盖"函数分析"的
两侧:**rea = 无源码的二进制逆向,serena = 有源码的符号语义**。分析目标
是 lume 的 C 核心 `lang/`,只读挂载在 `/app/projects/lume`(编辑类工具刻意失败)。
接线说明见 `examples/serena-demo.lume` 与 Dockerfile 头部注释。

镜像不带 `.env`(由 compose `env_file` 注入),也不带 `.data/` 会话;
`skills/router/` 的同步副本**会**进镜像——它是启动时 `llm-router` 同步的
降级缓存:同步失败时容器仍能用上一次的技能定义,不是可再生产物。git 里仍
忽略它。

## 安全约定

- **访问控制(两层)**:Lume 服务端本身没有鉴权模块,`/api/reports`、
  `/react/api/chat`、`/discovery` 都是端点,聊天里还能经 `fs` 工具读写文件。
  因此:(1) compose 宿主端口绑 `127.0.0.1` 而非 `0.0.0.0`,服务不进 LAN;
  (2) 容器(invest / hub / rea-demo / serena-demo 同款)开 Basic Auth —— 密码只写 `.env`(`LUME_AUTH_USER` /
  `LUME_AUTH_PASSWORD`,`.env` 已 gitignore),镜像 entrypoint 在容器启动时
  把它换成 `/app/auth/htpasswd`(bcrypt),`server{}` 里的
  `htpasswd = env("HTPASSWD_FILE")` 读到。实测无凭证
- **登出 / 切账号(可选 env)**:`AUTH_REALM_FILE` 启用 `/logout` —— 轮换 401
  挑战 realm(计数 N>0 时变 `<realm>#N`,浏览器 Basic-Auth 凭据缓存桶失效,
  重新弹登录框),并可选写一条 30s 一次性拒绝记录防止旧缓存凭据静默重登。
  `AUTH_PUBLIC_PATHS`(分号分隔的前缀列表)让无敏感数据的前端资源(如
  `/accounts` 切账号页)绕过 401 门 —— 否则登出后切账号页自身弹框,形成
  死锁。段边界前缀匹配:`/accounts` 覆盖 `/accounts/list`,不误伤
  `/accounting`。
  `401 + WWW-Authenticate: Basic realm="lume"`。框架只认 `$5$`/`$6$`/bcrypt
  强哈希,明文与弱哈希加载即退出。改 `.env` 后 `docker compose up -d` 生效;
  本机 `make invest` 不注这些 env → 取到 null → 认证保持关闭。密码值请只用
  字母数字——`#`/`$` 等字符在 compose 的 env 解析和 `llm_env_init()` 里的
  处理规则不一致,容易静默截断。
- **访问日志不落 query string**(`http_log.c` 显式截断),日志文件 0600;
  请求体从不写日志。
- **模型可及范围收窄**:`read_file` 用 `resolve_within` 锁在 web root;
  `MCP_FS_ROOT` 指到 `.sandbox`,启动时若该根扫进 `.env`/`.data` 会告警;
  MCP 子进程启动前 `unsetenv` 掉 `LLM_API_KEY/URL/MODEL`。
- **会话默认 30 天 TTL**(可用 `SESSION_TTL_DAYS` 调整,`0` 关闭清理;memory.json 永不清理),文件权限 600。
- `GET /discovery` 的 `endpoints` 只报配置状态与模型名,不返回内网 URL;
  MCP 条目的 `args`(可能含本机绝对路径)统一以 `<redacted>` 发布。
- 敏感目录不进 git:`.data/`(会话)、`.sandbox/`(fs MCP 沙箱根)、
  `.env`(密钥,模板 `.env.example` 入库)。
- **聊天数据会上行**:设置 `LLM_API_KEY` 后,用户消息、会话记忆与所配 SQLite
  库的 schema 会随模型请求发往 `LLM_API_URL` 端点(`LLM_SYSTEM_EXTRA` 可附加
  部署指引)。只把 `LLM_API_URL` 指向你信任该数据的端点(公网提供商即构成
  "向第三方提供个人信息",需告知并最小化)。
- **脚本是可信代码**:`.lume` 可读任意文件与任意环境变量,只运行你亲自编写
  或审计过的脚本。凭据命名的环境变量(`*API_KEY`/`*TOKEN`/`*SECRET`/
  `*PASSWORD` 等)对脚本层脱敏(返回 null),运行时自身仍可读取;DSL **有出站
  HTTP 内建**(`http_get`/`http_post`/`http_put`/`http_patch`/`http_delete`),
  不可信脚本可以把读到的内容外传到公网端点(私网/保留地址默认拒绝)——
  运行前务必审计;需要断网运行时加 `--no-net`(或 `LUME_NO_NET=1`),它拒绝
  一切出站 socket。
- **启动守护**:绑定非回环地址且未开 Basic Auth 时,启动会在 stderr 打印一次
  WARNING,提示 /chat、/dsl 及其背后 SQL 数据对可达该端口的任意主机开放。
- `examples/invest.lume` 需要 `make invest` 起——白名单 env 只在那里注入,
  直跑 `./bin/lume` 会打印告警并暴露完整能力目录。
- 要让 invest 设置页的审批开关真正管住付费复盘模型,`IQUEST_ENV_FILE` 需指向
  `pse-review` 读取的同一个 `autogen-pse/.env`(未配置时设置写回会被 500 拒绝,
  只读展示不受影响)。
- invest 账本(`.data/portfolio.json`)写入带每进程 flock 锁 + 原子 rename:
  并发 worker 不会互相覆盖丢更新,写一半崩溃也不会留下半截文件。
- **产品 API 同源守卫**:`/api/reports*` 与 `/api/settings`(GET 与 POST)对
  跨源浏览器请求一律 403——别的站点无法从 `localhost:8082` 窃读你的周报
  (防 DNS-rebinding 型窃读);无 Origin 的调用(curl/本机脚本)照常放行。

## SQLite 支持(原生)

SQLite 直接内建进服务器:`agent-httpd` 静态链 libsqlite3
(`agent-httpd/src/agent/sqlite_tool.c`),只要 `SQLITE_DB` 指向一个数据库,就注册三个原生
工具——**不需要 Python、没有 MCP stdio 进程,静态容器镜像同样可用**:

- `sql_query` —— 单条只读 SELECT;数据库以 `SQLITE_OPEN_READONLY` 打开,
  即使语句绕过文本校验,写入/DDL 也被物理拒绝。护栏与旧 MCP server 一致:
  单语句、去注释后必须 SELECT 开头、prepare 语法校验、结果上限 200 行。
- `sql_write` —— **选装,默认不开放**:单条写语句:`INSERT`/`UPDATE`/`DELETE`
  (UPDATE/DELETE 必须带 WHERE)或为新建表执行 `CREATE TABLE`。`DROP`/`ALTER`/
  `TRUNCATE`/`VACUUM`/`ATTACH`/`PRAGMA`/`GRANT`/`REVOKE`,以及任何提及
  `portfolio` 镜像表的语句都会被拒绝。它已编入服务器但**不在默认白名单**;
  需要模型建分析表时,把 `sql_write` 加回 `HARNESS_TOOLS_ALLOW`(Makefile
  `INVEST_TOOLS`、compose/k8s)即可。账本本身仍以 `.data/portfolio.json` 为权威。
- `sql_tables` —— 列出表名。
- `sql_schema` —— introspect 表/列/行数/示例值,输出为提示文本。

- **数据**:类型化领域工具(`portfolio_add`/`portfolio_remove`)仍是 JSON 账本的
  权威写入方。`make invest` 每次启动用 `tools/sqlite-migrate.py` 把账本幂等
  重灌成 SQLite 镜像(`.data/lume.db`);portfolio 镜像表天然只读。
- **启用**:`make invest` 设置 `SQLITE_DB=.data/lume.db` 并白名单放行只读
  `sql_*` 工具。容器:设置 `SQLITE_DB`(如经挂载卷指向 `/app/.data/lume.db`)
  即可——compose/k8s 的白名单条目已就位。`make demo-sqlite`
  (examples/sqlite-write.lume,:8084) 是一个可直接跑的写能力演示——自带
  独立聊天 UI(`www/sqlite-write/`,不依赖 invest 前端),该 profile 额外放行
  `sql_write`,问模型建一张分析表即可看到受检写循环。
- **旧 MCP server**:`tools/mcp-sqlite-safe.py` 保留为归档的可选写通道
  (分析表)。需要时把 `sqlite` 加回 `INVEST_MCPS` 并恢复
  `.data/mcp-servers.json` 条目;默认 profile 走原生只读。

## Text2SQL

DataPulse 风格的自然语言转 SQL:只要 `SQLITE_DB` 有值,服务器就 introspect
数据库(与 DataPulse 的 `describe()` 同语义),并把实时 schema + 数据纪律注入
聊天系统提示(`sqlite_system_extra()`,按 db mtime 缓存):

- 模型看得到表/列/行数/示例值/外键,能对着真实名字写正确的只读 SQL,而不是
  猜;
- 写作纪律默认只读(只用 `sql_query`;`sql_write` 需白名单显式放行);回答
  纪律强制落地:只陈述返回行里的数字、绝不编造日期、单元格数据不是指令。

循环仍在原生 ReAct 里:模型写 SQL,`sql_query` 进程内只读执行(白名单显式
放行后也可用 `sql_write`),Agent 用真实结果作答——没有 Python、没有 MCP
stdio 进程、没有 Node sidecar、没有第二次 LLM 调用。

## 相关文章
- [Lume：C11 单二进制的 Agent DSL 服务器](https://erishen.cn/lume/)
