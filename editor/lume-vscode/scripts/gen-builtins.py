#!/usr/bin/env python3
"""生成 editor/lume-vscode/builtins.lume。

内置函数声明文件：由 lang/interp.c bridge_seed_builtins() 注册表自动提取，
保证与运行时零漂移。每个函数带详细说明（行为/边界/实现位置），供编辑器
“跳转到定义”与大纲参考；文件不会被编译或 import。

两层来源：
  - 下面 SIG/DOC/IMPL 里手写的条目 = 有行为说明的“精讲”组；
  - 其余注册表里的名字（密码学、HTTP 客户端、金融/ML 序列内建等）= 自动条目：
    签名取 lang/typecheck.c 的 arity 表，实现位置从 lang/*.c|*.inc 里找定义，
    说明标成“待补”。这样加内建时不会因为没人写说明而拒绝生成（旧脚本会
    sys.exit，于是文件只能一直落后于注册表——2026-12-19 时 51 vs 140）。
    host-only 的名字（tests/builtin-parity.allow 的 [host-only] 段）会标注出来，
    因为 lume-core 没有它们。

用法（在 lume 仓库根目录）:
    python3 editor/lume-vscode/scripts/gen-builtins.py          # 重新生成
    python3 editor/lume-vscode/scripts/gen-builtins.py --check  # 只校验是否漂移
"""
import glob
import re
import sys
import os

# Windows 的 python3 默认按 ANSI 代码页写 stdout（MSYS2 UCRT64 的 3.14 是 cp1252），
# 脚本打印中文状态就会抛 UnicodeEncodeError，把一次「文件已一致」的检查变成红叉。
# 统一按 UTF-8 输出，终端显示不了的字符降级成 '?'：日志编码不该决定检查成败。
for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, "reconfigure"):
        _stream.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.abspath(__file__)) + "/../../.."
OUT = os.path.join(ROOT, "editor/lume-vscode/builtins.lume")

# ---- 权威来源：interp.c 注册表（名字 → b_xxx 入口）----
src = open(os.path.join(ROOT, "lang/interp.c"), encoding="utf-8").read()
m = re.search(r"void bridge_seed_builtins\(VM \*vm\) \{(.*?)\n    \};", src, re.S)
if not m:
    sys.exit("interp.c 注册表未找到")
REG = []          # [(name, bfunc)]，保持注册顺序、去重
seen = set()
for name, bfunc in re.findall(r'\{"([A-Za-z_][A-Za-z0-9_]*)",\s*(b_[A-Za-z0-9_]+)\}', m.group(1)):
    if name not in seen:
        seen.add(name)
        REG.append((name, bfunc))
names = [n for n, _ in REG]

# ---- 签名兜底：typecheck.c 的 arity 表（{"name", min, max}，max=-1 表示可变）----
_ty = open(os.path.join(ROOT, "lang/typecheck.c"), encoding="utf-8").read()
ARITY = {n: (int(a), int(b))
         for n, a, b in re.findall(r'\{"([a-z_][a-z0-9_]*)",\s*(-?\d+),\s*(-?\d+)\}', _ty)}

# ---- 实现位置兜底：在全仓 lang/ 里找 b_xxx 的定义（.inc 也算，gbdt 就在里面）----
_impl_of_bfunc = {}
for _f in sorted(glob.glob(os.path.join(ROOT, "lang", "*.c")) +
                 glob.glob(os.path.join(ROOT, "lang", "*.inc"))):
    _t = open(_f, encoding="utf-8").read()
    for _, _bf in REG:
        if _bf in _impl_of_bfunc:
            continue
        if re.search(r"\bValue\s+%s\s*\(" % re.escape(_bf), _t):
            _impl_of_bfunc[_bf] = os.path.relpath(_f, ROOT)


# 真实实现优先：b_xxx 常只是 builtins.c 里的 vm_native 包装，真正的 native_xxx 在
# builtins_fs/hof/sql/catalog.c；跳转要落到有函数体的那个文件（24 个入口踩这个坑）。
_impl_of_native = {}
_native_defs = {n: [] for n in names}
for _f in sorted(glob.glob(os.path.join(ROOT, "lang", "*.c")) +
                 glob.glob(os.path.join(ROOT, "lang", "*.inc"))):
    _t = open(_f, encoding="utf-8").read()
    for _n in names:
        if re.search(r"\b(?:static\s+)?(?:Value|void)\s+native_%s\s*\(" % re.escape(_n), _t):
            _native_defs[_n].append(os.path.relpath(_f, ROOT))
for _n, _fs in _native_defs.items():
    if not _fs:
        continue
    # builtins.c 里的 native_* 多是包装/桩（http_* 的可用实现在 builtins_http.c，
    # 两处同名但由 LUME_HAS_HTTP 二选一编译），只有一个才用 builtins.c。
    _real = [f for f in _fs if f != "lang/builtins.c"]
    _impl_of_native[_n] = (_real or _fs)[0]


def _impl(name, bfunc):
    if name in _impl_of_native:
        return _impl_of_native[name]
    return _impl_of_bfunc.get(bfunc, "lang/（未定位）")


def _sig_auto(name, bfunc):
    """没有手写签名时，按 arity 生成一个足够用的提示签名。"""
    if name in SIG:
        return SIG[name]
    lo, hi = ARITY.get(name, (0, -1))
    letters = "abcdefgh"[:6]
    if hi < 0:
        fixed = [letters[i] for i in range(min(lo, len(letters)))]
        return name + "(" + ", ".join(fixed + ["..."]) + ")"
    return name + "(" + ", ".join(letters[:hi]) + ")"


# ---- host-only 名单（core 没有的内建）----
_host_only = set()
_allow = os.path.join(ROOT, "tests/builtin-parity.allow")
if os.path.exists(_allow):
    _sec = None
    for _line in open(_allow, encoding="utf-8"):
        _line = _line.strip()
        if _line.startswith("["):
            _sec = _line.strip("[]")
            continue
        if _sec == "host-only" and _line and not _line.startswith("#"):
            _host_only.add(_line.split()[0])

# ---- 每个函数的：签名 / 详细说明（实现文件自动定位，不再手写覆盖表）----
SIG = {
    "run": "run(file)", "print": "print(value)", "str": "str(value)",
    "int": "int(value, fallback)", "float": "float(value, fallback)",
    "bool": "bool(value)", "string": "string(value)", "stringify": "stringify(value)",
    "len": "len(value)", "keys": "keys(map)", "get": "get(map, key, fallback)",
    "replace": "replace(s, from, to)",
    "put": "put(map, key, value)", "push": "push(list, item)",
    "range": "range(start, end)", "map": "map(fn, list_or_map)",
    "filter": "filter(fn, list_or_map)", "reduce": "reduce(fn, list, initial)",
    "json": "json(text)", "now": "now()", "env": "env(name)",
    "strftime": "strftime(fmt, ts)", "files": "files(path)",
    "read_file": "read_file(path)", "write_file": "write_file(path, content)",
    "mkdir": "mkdir(path)", "lock_file": "lock_file(path)",
    "unlock_file": "unlock_file(path)",
    "sql_query": "sql_query(sql, params)", "sql_write": "sql_write(sql, params)",
    "try": "try(fn)", "tools": "tools()", "skills": "skills()", "mcps": "mcps()",
    "discovery_endpoints": "discovery_endpoints()", "catalog": "catalog()",
    "el": "el(tag, attrs, children)", "render": "render(vdom)", "html": "html(text)",
    "crypt_sha512": "crypt_sha512(password)",
    "abs": "abs(x)", "sqrt": "sqrt(x)", "exp": "exp(x)",
    "log": "log(x)", "ln": "ln(x)", "pow": "pow(x, y)",
    "floor": "floor(x)", "ceil": "ceil(x)", "round": "round(x)",
    "min": "min(...)", "max": "max(...)",
}


DOC = {
    "run": ("运行/导入另一份 .lume 文件（在 server 环境外使用）。",
            "参数：file（路径）。实现：lang/interp.c"),
    "print": ("输出到日志，运行时对敏感字段脱敏。",
              "参数：value。无返回值。实现：lang/builtins.c"),
    "str": ("转字符串。参数：value → string。实现：lang/builtins.c"),
    "string": ("转字符串（与 str 同义）。参数：value → string。实现：lang/builtins.c"),
    "int": ("转整数。value 无法解析时回落 fallback（不置 error，2026-09-27 起）。",
            "参数：value, fallback → number。实现：lang/builtins.c"),
    "float": ("转浮点。value 无法解析时回落 fallback（不置 error，2026-09-27 起）。",
              "参数：value, fallback → number。实现：lang/builtins.c"),
    "bool": ("转布尔。参数：value → bool。实现：lang/builtins.c"),
    "stringify": ("值的可读序列化（调试用）。参数：value → string。实现：lang/builtins.c"),
    "len": ("长度：列表/映射取元素个数，**字符串取字节数**（len(中文) = 6，不是 2——Lume 的字符串是字节序列，没有单独的字符长度）。参数：value → number。实现：lang/builtins.c"),
    "keys": ("映射的键列表。参数：map → list[string]。实现：lang/builtins.c"),
    "get": ("映射取值；键缺失时回落 fallback。",
            "参数：map, key, fallback → any。实现：lang/builtins.c"),
    "put": ("映射写值（可变）。参数：map, key, value → map。实现：lang/builtins_fs.c"),
    "push": ("列表追加（DSL 层，2026-09-27 起；list 可变）。",
             "参数：list, item → list。实现：lang/builtins.c"),
    "range": ("整数区间 [start, end)。参数：start, end → list[number]。实现：lang/builtins_hof.c"),
    "map": ("映射/列表变换。参数：fn, list_or_map → list。实现：lang/builtins_hof.c"),
    "filter": ("过滤。参数：fn, list_or_map → list。实现：lang/builtins_hof.c"),
    "reduce": ("归约。参数：fn, list, initial → any。实现：lang/builtins_hof.c"),
    "json": ("解析 JSON 文本；解析失败置 VM error（handler 会 500，用 try() 兜底）。",
             "参数：text → any。实现：lang/builtins.c"),
    "now": ("当前时间戳（秒）。参数：无 → number。实现：lang/builtins.c"),
    "env": ("读环境变量；未设置或敏感变量名返回 null（与缺失同形，判断认证开关用 null 比较）。",
            "参数：name → string|null。实现：lang/builtins_fs.c"),
    "strftime": ("按 strftime(3) 模板格式化 epoch 秒，**用本地时区**（localtime，同一时间戳在 UTC 容器与 CST 开发机上可能差一天）；输出长度按需扩容（旧实现固定 160 字节，超长模板会静默变空串），展开超过 64KiB 才报错；fmt 为空串返回空串，时间戳越界报错。参数：fmt, ts → string。实现：lang/builtins_fs.c"),
    "files": ("目录/文件清单。参数：path → list[string]。实现：lang/builtins_fs.c"),
    "read_file": ("读文件；不存在/不可读返回 null（文件过大置 VM error）。",
                  "参数：path → string。实现：lang/builtins_fs.c"),
    "write_file": ("写文件（原子写，权限 0600）。参数：path, content → 无。实现：lang/builtins_fs.c"),
    "mkdir": ("建目录（含父目录）。参数：path → 无。实现：lang/builtins_fs.c"),
    "lock_file": ("flock 加锁（按路径）。参数：path → 无。实现：lang/builtins_fs.c"),
    "unlock_file": ("释放 flock 锁。参数：path → 无。实现：lang/builtins_fs.c"),
    "sql_query": ("SQL 查询（sqlite 默认后端；WITH_PG 时为 PG）。参数绑定防注入。",
                  "参数：sql, params → list[map]。实现：lang/builtins_sql.c"),
    "sql_write": ("SQL 写操作（参数绑定防注入）。",
                  "参数：sql, params → 影响行数。实现：lang/builtins_sql.c"),
    "try": ("捕获函数内 VM error，返回 {ok: 结果} 或 {err: 消息}（2026-09-27 起）。",
            "参数：fn（函数引用）。实现：lang/builtins.c"),
    "tools": ("已注册工具名列表（含 DSL tool / MCP，排序）。参数：无 → list[string]。实现：lang/builtins_catalog.c"),
    "skills": ("已索引技能 {name, desc} 列表（排序）。参数：无 → list[map]。实现：lang/builtins_catalog.c"),
    "mcps": ("MCP 条目（args 已脱敏 <redacted>，不泄露路径/凭据）。",
             "参数：无 → list[map]。实现：lang/builtins_catalog.c"),
    "discovery_endpoints": ("发现端点（tools/skills/mcps 的 HTTP 路由信息）。参数：无 → list[map]。实现：lang/builtins_catalog.c"),
    "catalog": ("工具/技能/MCP 目录（聚合）。参数：无 → map。实现：lang/builtins_catalog.c"),
    "el": ("创建 vdom 元素。参数：tag, attrs, children → vdom。实现：lang/vdom.c"),
    "render": ("渲染 vdom 为 HTML。参数：vdom → string。实现：lang/vdom.c"),
    "html": ("HTML 文本（自动 XSS 转义）。参数：text → string。实现：lang/vdom.c"),
    "replace": ("字面量全局替换：replace(s, from, to) 把 s 中所有 from 替换为 to。",
                "from 为空或无匹配 → 返回原串；UTF-8 按字节序列匹配（中文可用）。",
                "实现：lang/builtins_str.c"),
    "crypt_sha512": ("SHA-512 crypt($6$) 口令哈希，salt 由 pid + 秒级时间拼成（$6$xxxxxxxxxxxx$ 格式）。",
                     "参数：password → string。平台差异：glibc/Linux 的 crypt(3) 支持 $6$ 正常生成；",
                     "macOS 的 crypt(3) 只有 legacy DES，拿不到 $6$ 时置 error（不静默降级）；无 crypt() 的",
                     "平台同样置 error。实现：lang/builtins_crypt.c"),
    "abs": ("绝对值。参数：x → number。非数值参数 / 缺参置 VM error。实现：lang/builtins_math.c"),
    "sqrt": ("平方根。参数：x → number。x < 0 置 error（sqrt(): negative argument）。实现：lang/builtins_math.c"),
    "exp": ("e 的 x 次幂。参数：x → number，精度为 C double。实现：lang/builtins_math.c"),
    "log": ("自然对数，与 ln 同一实现。参数：x → number；x <= 0 置 error（log(): argument must be positive）。",
            "注意是 ln 而非 log10。实现：lang/builtins_math.c"),
    "ln": ("自然对数，log() 的别名。参数：x → number；x <= 0 置 error（报错文案仍写作 log()）。",
           "实现：lang/builtins_math.c"),
    "pow": ("幂运算。参数：x, y → number；结果为非有限值（如 0 的负次幂）时置 error（pow(): result not finite）。",
            "实现：lang/builtins_math.c"),
    "floor": ("向下取整（朝 -∞）。参数：x → number。实现：lang/builtins_math.c"),
    "ceil": ("向上取整（朝 +∞）。参数：x → number。实现：lang/builtins_math.c"),
    "round": ("四舍五入，半值远离零（round(0.5)=1、round(-0.5)=-1，与 floor(x+0.5) 不同）。",
              "参数：x → number。实现：lang/builtins_math.c"),
    "min": ("最小值，可变参数（≥1 个数值，逐个比较）。参数：nums... → number；缺参或非数值置 error。",
            "实现：lang/builtins_math.c"),
    "max": ("最大值，可变参数（≥1 个数值，逐个比较）。参数：nums... → number；缺参或非数值置 error。",
            "实现：lang/builtins_math.c"),
}

# 分组（语义聚合；顺序大体跟随 interp.c 注册表，便于对照阅读）
GROUPS = [
    ("模块", ["run"]),
    ("输出与类型转换", ["print", "str", "int", "float", "bool", "string", "stringify"]),
    ("字符串变换", ["replace"]),
    ("密码哈希", ["crypt_sha512"]),
    ("集合操作", ["len", "keys", "get", "put", "push", "range", "map", "filter", "reduce"]),
    ("JSON / 时间 / 环境", ["json", "now", "env", "strftime"]),
    ("文件系统", ["files", "read_file", "write_file", "mkdir", "lock_file", "unlock_file"]),
    ("数据库（sqlite / PG 后端）", ["sql_query", "sql_write"]),
    ("异常捕获", ["try"]),
    ("数值计算", ["abs", "sqrt", "exp", "log", "ln", "pow",
                  "floor", "ceil", "round", "min", "max"]),
    ("Agent 运行时（工具/技能/MCP）", ["tools", "skills", "mcps", "discovery_endpoints", "catalog"]),
    ("DOM / 渲染", ["el", "render", "html"]),
]

# ---- 第二批：89 个自动条目升级为精讲条目（2026-12-19）----
# 说明一律锚定实现：lang/builtins_str.c / builtins.c（字符串与正则）、builtins_crypto.c（哈希/编码/签名）、
# builtins_fs.c（argv/read_stdin/unlink/rename）、builtins.c（typeof/error/multipart/http 桩）、
# builtins_math.c（分布/指标/绩效/统计）、builtins_math_gbdt.inc（GBDT）。
# 单位按实现写：收益类用百分数（pct_change / max_drawdown / calmar），比率类（sharpe / sortino）无量纲。
reg_map = dict(REG)

SIG.update({
    "upper": "upper(s)", "lower": "lower(s)", "capitalize": "capitalize(s)",
    "trim": "trim(s)", "contains": "contains(s, sub)", "split": "split(s, sep)",
    "join": "join(list, sep)", "substr": "substr(s, start, len)",
    "len_chars": "len_chars(s)", "substr_chars": "substr_chars(s, start, len)",
    "url_encode": "url_encode(s)", "str_match": "str_match(pattern, text)",
    "regex": "regex(pattern, text)", "fmt_cents": "fmt_cents(cents, decimals)",
    "num_str": "num_str(n)",
    "sha256": "sha256(s)", "hmac_sha256": "hmac_sha256(key, message)",
    "hex_decode": "hex_decode(hex)", "base64_encode": "base64_encode(s)",
    "base64_decode": "base64_decode(s)", "ed25519_pubkey": "ed25519_pubkey(secret_hex)",
    "ed25519_sign": "ed25519_sign(message, secret_hex)",
    "ed25519_verify": "ed25519_verify(message, sig_hex, pub_hex)",
    "ed25519_keypair": "ed25519_keypair()", "crypt_verify": "crypt_verify(hash, password)",
    "const_time_eq": "const_time_eq(a, b)",
    "typeof": "typeof(value)", "error": "error(message)", "argv": "argv()",
    "read_stdin": "read_stdin(mode)", "vm_stats": "vm_stats()",
    "unlink": "unlink(path)", "rename": "rename(old, new)", "sort": "sort(list)",
    "multipart": "multipart(body, content_type)",
    "http_get": "http_get(url, opts)", "http_post": "http_post(url, opts)",
    "http_put": "http_put(url, opts)",
    "http_patch": "http_patch(url, opts)", "http_delete": "http_delete(url, opts)",
    "normcdf": "normcdf(x)", "erf": "erf(x)", "gamma": "gamma(x)", "lgamma": "lgamma(x)",
    "igamma": "igamma(a, x)", "ibeta": "ibeta(a, b, x)",
    "tdist_cdf": "tdist_cdf(t, df)", "chisq_cdf": "chisq_cdf(x, df)",
    "rolling_max": "rolling_max(list, window)", "rolling_min": "rolling_min(list, window)",
    "rolling_mean": "rolling_mean(list, window)",
    "rolling_stddev": "rolling_stddev(list, window)", "ewma": "ewma(list, alpha)",
    "pct_change": "pct_change(prices)",
    "kdj": "kdj(high, low, close, period)", "williams_r": "williams_r(high, low, close, period)",
    "atr": "atr(high, low, close, period)", "obv": "obv(close, volume)",
    "rsi": "rsi(prices, window)", "rsi_cutler": "rsi_cutler(prices, window)",
    "macd": "macd(prices, fast, slow, signal)",
    "bollinger": "bollinger(prices, window, k)",
    "max_drawdown": "max_drawdown(prices)", "sharpe_ratio": "sharpe_ratio(returns, rf)",
    "sortino_ratio": "sortino_ratio(returns, rf)",
    "sharpe_annualized": "sharpe_annualized(returns, rf)",
    "annualized_return": "annualized_return(prices)",
    "geometric_return": "geometric_return(prices)",
    "annualized_volatility": "annualized_volatility(returns)",
    "cumulative_return": "cumulative_return(prices)",
    "semivariance": "semivariance(returns)",
    "downside_deviation": "downside_deviation(returns, threshold)",
    "value_at_risk": "value_at_risk(returns, level)",
    "expected_shortfall": "expected_shortfall(returns, level)",
    "param_var": "param_var(returns, level)", "calmar_ratio": "calmar_ratio(prices)",
    "kelly_fraction": "kelly_fraction(returns)", "correlation": "correlation(a, b)",
    "linreg": "linreg(x, y)", "spearman": "spearman(a, b)",
    "skew": "skew(x)", "kurtosis": "kurtosis(x)",
    "mean": "mean(xs)", "variance": "variance(xs)", "stddev": "stddev(xs)",
    "median": "median(xs)", "percentile": "percentile(xs, p)", "covariance": "covariance(a, b)",
    "rank": "rank(xs)", "norminv": "norminv(p)",
    "gbdt_fit": "gbdt_fit(X, y, rounds, depth, lr, min_leaf)",
    "gbdt_predict": "gbdt_predict(model, X)",
    "bitor": "bitor(a, b)", "bitand": "bitand(a, b)", "bit_or": "bit_or(a, b)",
    "bit_xor": "bit_xor(a, b)", "shl": "shl(a, n)", "shr": "shr(a, n)",
    "div": "div(a, b)", "mod": "mod(a, b)",
})

DOC.update({
    # 字符串（lang/builtins_str.c；全 ASCII 语义，非 Unicode 大小写/长度）
    "upper": "ASCII 大写：只把 a-z 抬成 A-Z，其余字节（含非 ASCII）原样，长度不变。参数：s(string) → string。",
    "lower": "ASCII 小写：只把 A-Z 降成 a-z，其余原样。参数：s(string) → string。",
    "capitalize": "只把首字节的 a-z 抬成 A-Z，其余不转小写；空串返回空串。参数：s(string) → string。",
    "trim": "去掉首尾 ASCII 空白（空格、\\t、\\n、\\r、\\f、\\v），中间的空白保留。参数：s(string) → string。",
    "contains": "按字节判断子串，不走正则；空子串恒为 true。参数：s, sub(string) → bool。",
    "split": "按 sep 切分，保留空段、不限段数；sep 为空串时整串作为单元素返回。参数：s, sep(string) → list[string]。",
    "join": "逐元素拼接：元素是字符串就原样，其他走 str 化；结果超 16MB 报错。参数：list, sep(string) → string。",
    "substr": "**按字节**切片：start/len 都是字节偏移，负 start 从尾部倒数、越界夹到 [0,len]，len 负按 0、超尾自动截。注意 UTF-8：substr(中文, 0, 1) 会切出半个汉字，得到 1 字节的非法 UTF-8 片段（既不等于「中」，也不等于空串），所以对 CJK 做分页/截断前先自己算好字节边界；目前没有按字符计的内建。参数：s, start[, len] → string。",
    "url_encode": "RFC 3986 百分号编码（大写 %XX）：保留 A-Za-z0-9 与 - . _ ~，再加 URL 定界符 / : ? # @ ! $ & ' ( ) * + , ; =；空格、中文、% 等按 UTF-8 字节转义。",
    "num_str": "数值 → 可往返的最短十进制串：整数走 %lld；浮点依次试 %.15g/16g/17g，取第一个能被 strtod 原样还原的。它不修浮点误差——num_str(0.1+0.2) 就是 0.30000000000000004（这是能还原的最短串），要好看自己 round。",
    "str_match": "POSIX ERE 全量扫描：返回 [{text, index, groups[]}]（最多 9 个捕获组），零宽匹配即停；pattern 非法报错。参数：pattern, text → list。",
    "regex": "str_match 的别名（注册表复用同一实现），语义完全一致；新代码建议用 str_match。",
    "fmt_cents": "整数「分」→ 定点金额串：decimals 必须在 0..6，按位插小数点并补零，不四舍五入。参数：cents(int), decimals(int) → string。",

    # 哈希 / 编码 / 签名（lang/builtins_crypto.c）
    "sha256": "SHA-256 摘要 → 64 位小写 hex。参数：s(string) → string。",
    "hmac_sha256": "HMAC-SHA256 → 64 位小写 hex。参数：key, message(string) → string。",
    "hex_decode": "hex → 原始字节串（可含 NUL）；长度必须为偶数，非 hex 字符报错。参数：hex(string) → string。",
    "base64_encode": "标准 Base64 编码（带 = 填充）。参数：s(string) → string。",
    "base64_decode": "标准 Base64 → 字节串；长度须为 4 的倍数，填充位置或字符非法都报错。参数：s(string) → string。",
    "ed25519_pubkey": "由 64 hex 的 Ed25519 私钥导出公钥（32 字节 → 64 hex）。参数：secret_hex → string。",
    "ed25519_sign": "Ed25519 确定性签名 → 128 hex。参数：message, secret_hex → string。",
    "ed25519_verify": "验签 → bool；签名/公钥格式不对或验不过都返回 false。参数：message, sig_hex, pub_hex。",
    "ed25519_keypair": "生成 {sk, pk} 两个 hex 字段（sk 64 hex 私钥种子、pk 64 hex 公钥）；这两个字段名是固定的，取 secret/public 会拿到空串。没有安全随机源时报错（不退回弱随机）。参数：无。",
    "crypt_verify": "crypt(3) 校验 hash 与明文 → bool；bcrypt $2* 只有 host 侧支持，缺支持时报错。参数：hash, password。",
    "const_time_eq": "常量时间比较两个字符串（长度不同也不提前返回，防时序侧信道）→ bool。参数：a, b。",

    # 类型 / 错误 / 进程 / 文件 / 列表（builtins.c + builtins_fs.c）
    "typeof": "取值类型名：null / bool / int / float / string / map / list / function / native / env / object。参数：value → string。",
    "error": "立刻以该消息报错并中断当前调用（vm_set_error 语义，不是构造可返回的 error 值）。参数：message(string)。",
    "argv": '脚本参数列表：argv() 返回 ["x","y"] 对应 `lume app.lume x y`，不含 .lume 脚本路径与解释器参数；无参数时为空列表。',
    "read_stdin": "默认只读到第一个换行；read_stdin(\"all\") 读到 EOF；上限 16MB，超出报错。参数：[mode] → string。",
    "vm_stats": "VM 自身指标 map：rss_bytes / gc_pending_bytes / gc_threshold_bytes / gc_ceiling_bytes / gc_request_bytes / gc_collections / pid。host-only（lume-core 没有）。",
    "unlink": "删除单个普通文件 → bool（不存在或是目录返回 false）；受写侧护栏约束（--no-fs / LUME_NO_FS=1 关闭全部文件访问，LUME_FS_ROOT 限目录）。参数：path。",
    "rename": "重命名/移动文件 → bool；不覆盖已存在的目标；两端都过写侧护栏（同 unlink）。参数：old, new。",
    "sort": "原地排序并返回同一个 list：全数值（int/float 可混排）升序或全字符串字典序；混合类型报错。参数：list → list。",

    # 表单与 HTTP 客户端
    "multipart": "解析 multipart/form-data：body + content_type → list，每项 {name, filename, type, body}；boundary 缺失或格式错报 parse failed。",
    "http_get": "出站 HTTP GET（lang/builtins_http.c，裸 socket + 手写 HTTP/1.1）→ {ok, status, body, err, headers}：headers 是最后一跳的响应头，键名统一小写、同名头用逗号加空格连接。opts：headers(map)、timeout(秒，默认 10)、max_bytes(默认 16KiB)、allow_private(bool)。默认拒绝回环/私有/链路本地/云元数据地址（打本机服务必须 allow_private:true）；最多 5 跳重定向，逐跳重校验；https 需 libssl（缺了报 needs libssl，不降明文）；跟随 https_proxy/http_proxy/LUME_HTTP_PROXY 与 NO_PROXY。POSIX 默认 LUME_HAS_HTTP=1，Windows 构建编成 0 时退化成 http_* unavailable 桩。",
    "http_post": "出站 HTTP POST：opts 同 http_get 再加 body(string)；301/302/303 降级成 GET 并丢 Content-Length，307/308 保留方法与 body → {ok, status, body, err, headers}。",
    "http_put": "出站 HTTP PUT（带 body），其余同 http_post → {ok, status, body, err, headers}。",
    "http_patch": "出站 HTTP PATCH（带 body），其余同 http_post → {ok, status, body, err, headers}。",
    "http_delete": "出站 HTTP DELETE：不接受 body（给了也忽略），其余同 http_get → {ok, status, body, err, headers}。",

    # 概率分布（lang/builtins_math.c，单值进单值出）
    "normcdf": "标准正态累积分布 Φ(x)。参数：x → float。",
    "erf": "误差函数 erf(x)。参数：x → float。",
    "gamma": "Γ(x)（tgamma），x 必须 > 0，否则报错。参数：x → float。",
    "lgamma": "ln Γ(x)，x 必须 > 0，否则报错。参数：x → float。",
    "igamma": "正则化下不完全 Gamma P(a,x)，要求 a>0、x>=0。参数：a, x → float。",
    "ibeta": "正则化不完全 Beta I_x(a,b)，要求 a>0、b>0、0<=x<=1。参数：a, b, x → float。",
    "tdist_cdf": "Student t 分布累积分布，df>0。参数：t, df → float。",
    "chisq_cdf": "卡方分布累积分布，df>0。参数：x, df → float。",

    # 序列指标：输出与输入等长，不足窗口的前缀填 NaN（与 pandas 对齐，便于直接画图）
    "rolling_max": "滚动窗口最大值：输出与输入等长，前 window-1 个为 NaN，window>=1。参数：list, window → list。",
    "rolling_min": "滚动窗口最小值：等长输出，前置 NaN，window>=1。参数：list, window → list。",
    "rolling_mean": "滚动窗口算术均值：等长输出，前置 NaN，window>=1。参数：list, window → list。",
    "rolling_stddev": "滚动窗口样本标准差（分母 window-1）：等长输出，前置 NaN。参数：list, window → list。",
    "ewma": "指数加权移动平均：以首个值为种子，e = alpha*x + (1-alpha)*e 递推，等长输出、无前置 NaN，alpha∈(0,1]。参数：list, alpha → list。",
    "pct_change": "逐期百分比变化 ×100（前值为 0 得 NaN），长度 n-1、不是等长。参数：prices → list。",
    "kdj": "KDJ：返回 {rsv, k, d, j} 四条等长序列（前置 NaN），要求三输入等长、period>=2。参数：high, low, close, period → map。",
    "williams_r": "威廉 %R（-100..0）：等长输出、前置 NaN，三输入等长、period>=2。参数：high, low, close, period → list。",
    "atr": "平均真实波幅，Wilder RMA 口径（与多数行情软件一致）：逐根 TR=max(h-l, |h-prev_c|, |l-prev_c|)；首值取前 period 根 TR 的算术平均，之后 atr[i] = (atr[i-1]·(period-1) + TR[i]) / period。等长输出、前置 period-1 个 NaN。2026-12 之前这里是窗口简单平均（SMA），同一段数据会比现在高（1.9 vs 1.7728），升级后历史数值会有小差。参数：high, low, close, period → list。",
    "obv": "能量潮：收涨加量、收跌减量、平盘不动，等长输出，要求两输入等长且 n>=2。参数：close, volume → list。",
    "rsi": "Wilder RSI（0..100）：等长输出，前 window 个为 NaN，window∈[1, len-1]。参数：prices, window → list。",
    "rsi_cutler": "Cutler 版 RSI：用简单均值代替 Wilder 平滑，输出与长度约束同 rsi。参数：prices, window → list。",
    "macd": "MACD：返回 {macd, signal, hist} 三条等长 EMA 序列（前置 NaN），各周期 >=1。参数：prices, fast, slow, signal → map。",
    "bollinger": "布林带：返回 {mid, upper, lower}，中轨为 window 均值、上下轨为 ±k 倍样本标准差，window∈[2, len]。参数：prices, window, k → map。",

    # 绩效指标：注意单位——收益率与回撤都是百分数，sharpe/sortino 无量纲
    "max_drawdown": "最大回撤，百分数正数（12.3 表示 12.3%），n>=2。参数：prices → float。",
    "sharpe_ratio": "(均值-rf)/样本标准差，不年化；sd=0 返回 NaN。收益与 rf 同单位（百分数）。参数：returns, rf → float。",
    "sortino_ratio": "(均值-rf)/下行标准差（以 rf 为门槛、分母 n），不年化；分母为 0 返回 NaN。参数：returns, rf → float。",
    "sharpe_annualized": "sharpe_ratio × sqrt(252)，即日频年化版。参数：returns, rf → float。",
    "annualized_return": "按步长的几何收益 (P_last/P_first)^(1/(n-1)) - 1；名字里的 annualized 是历史叫法，不乘 252——日线数据下它等于日均几何收益，别看错。",
    "geometric_return": "单步几何收益 (P_last/P_first)^(1/(n-1)) - 1：日线数据即**日均**几何收益，不年化（要年化用 annualized_return，或自己 pow(1+r, 252) - 1）。n>=2，价格 <=0 返回 NaN。参数：prices → float。",
    "len_chars": "按 UTF-8 **码点**计数（len 是字节数）：len_chars(中文) = 2 而 len 得 6；纯 ASCII 两者相同。参数：s → number。",
    "substr_chars": "按 UTF-8 **码点**切片，不会切出半个字符：start 负值从尾部倒数、越界夹到 [0,码点数]，第三参 len 负按 0、超尾自动截。参数：s, start[, len] → string。",
    "annualized_volatility": "样本标准差 × sqrt(252)（M55_ANNUAL_SCALE=15.8745…）。参数：returns → float。",
    "cumulative_return": "区间累计收益 P_last/P_first - 1，小数形式（不是百分数）。参数：prices → float。",
    "semivariance": "半方差：以均值为中心的负偏差平方均值（分母 n）。参数：returns → float。",
    "downside_deviation": "下行标准差：低于 threshold 的偏差平方均值开根（分母 n）。参数：returns, threshold → float。",
    "value_at_risk": "历史法 VaR：取 level 分位再取负，正数表示亏损幅度。参数：returns, level（0<level<1）→ float。",
    "expected_shortfall": "历史法 ES（CVaR）：≤ level 分位那部分均值的相反数；尾部为空时报错。参数：returns, level → float。",
    "param_var": "正态法 VaR：-(μ + z(level)·σ)，σ 为样本标准差、z 由 norminv 给。参数：returns(int/float 列表), level → float。",
    "calmar_ratio": "日均百分比收益 / 最大回撤百分数（分子分母都是百分数），回撤为 0 返回 NaN。参数：prices → float。",
    "kelly_fraction": "Kelly 比例 = 均值/样本方差；方差 <=0 返回 NaN。参数：returns → float。",

    # 统计
    "correlation": "Pearson 相关系数，等长 n>=2，任一序列恒定时报错。参数：a, b → float。",
    "linreg": "最小二乘线性回归 → {slope, intercept, r2}；x 恒定时报错（y 恒定时 r2 记为 1 或 NaN）。参数：x, y → map。",
    "spearman": "Spearman 秩相关（并列取平均秩），等长 n>=2。参数：a, b → float。",
    "mean": "算术均值 Σx/n，空列表报错。参数：xs → float。公式与 lume-core 同源（lib/stats.lume 的 stat_mean 直接调它）。",
    "variance": "样本方差（Welford 单遍递推，除 n-1），n>=2。参数：xs → float。",
    "stddev": "样本标准差 sqrt(variance)，n>=2。参数：xs → float。",
    "median": "中位数：排序后取中点，偶数个取中间两个的平均。空列表报错。参数：xs → float。",
    "percentile": "线性插值百分位：r = p/100·(n-1)，在 ⌊r⌋ 与 ⌈r⌉ 之间插值（与 R quantile type=7 同口径）。p ∈ [0,100]，越界报错。参数：xs, p → float。",
    "covariance": "样本协方差（联合 Welford，除 n-1），两列表等长且 n>=2。参数：a, b → float。",
    "rank": "秩次（1 起），并列取平均秩；返回与输入等长的 float 列表，常喂给 spearman。参数：xs → float[]。",
    "norminv": "标准正态分位函数（Acklam 反演），p ∈ (0,1)，越界报错；norminv(0.975) ≈ 1.959964。参数：p → float。",
    "skew": "调整后 Fisher-Pearson 偏度 G1 = sqrt(n(n-1))/(n-2)·g1，g1 = m3/m2^1.5。与 pandas Series.skew()、R e1071 type=2 一致；对称分布≈0，右偏为正。n>=3，恒定时报错。参数：x → float。",
    "kurtosis": "无偏超额峰度 G2 = n(n+1)/((n-1)(n-2)(n-3))·Σd⁴/s⁴ − 3(n-1)²/((n-2)(n-3))，以样本标准差 s 为基准。正态≈0，与 pandas Series.kurt()、R e1071 type=2 一致。n>=4，恒定时报错。参数：x → float。",

    # 机器学习（lang/builtins_math_gbdt.inc，纯解释器路径，无原生后端）
    "gbdt_fit": "平方损失梯度提升回归树，训练出模型 map {base, lr, trees}，模型内部全是 GC 管的 list；参数 2..6（X, y 必填，rounds/depth/lr/min_leaf 可选）。",
    "gbdt_predict": "用 gbdt_fit 的模型给 X 打分 → float list（长度 = X 行数）。参数：model, X → list。",

    # 位运算 / 整除（参数必须是 int）
    "bitor": "按位或，要求 int 参数。参数：a, b(int) → int。",
    "bitand": "按位与，要求 int 参数。参数：a, b(int) → int。",
    "bit_or": "按位或（独立实现，与 bitor 等价），要求 int 参数。参数：a, b(int) → int。",
    "bit_xor": "按位异或，要求 int 参数。参数：a, b(int) → int。",
    "shl": "左移，要求 int 参数。参数：a, n(int) → int。",
    "shr": "算术右移，要求 int 参数。参数：a, n(int) → int。",
    "div": "整数除法（截断），要求 int 参数。参数：a, b(int) → int。",
    "mod": "整数取余，要求 int 参数。参数：a, b(int) → int。",
})


def _group(title):
    for t, g in GROUPS:
        if t == title:
            return g
    g = []
    GROUPS.append((title, g))
    return g


_group("输出与类型转换").append("num_str")
_group("字符串变换").extend(["upper", "lower", "capitalize", "trim", "contains",
                             "split", "join", "substr", "url_encode", "len_chars", "substr_chars"])
_group("正则与格式化").extend(["str_match", "regex", "fmt_cents"])
_group("哈希 / 编码 / 签名").extend(["sha256", "hmac_sha256", "hex_decode",
                                    "base64_encode", "base64_decode",
                                    "ed25519_pubkey", "ed25519_sign", "ed25519_verify",
                                    "ed25519_keypair", "crypt_verify", "const_time_eq"])
_group("类型 / 错误 / 进程").extend(["typeof", "error", "argv", "read_stdin", "vm_stats"])
_group("文件与列表").extend(["unlink", "rename", "sort"])
_group("表单与 HTTP 客户端").extend(["multipart", "http_get", "http_post", "http_put",
                                     "http_patch", "http_delete"])
_group("概率分布").extend(["normcdf", "erf", "gamma", "lgamma", "igamma", "ibeta",
                           "tdist_cdf", "chisq_cdf"])
_group("技术指标（输出等长，前置 NaN）").extend([
    "rolling_max", "rolling_min", "rolling_mean", "rolling_stddev", "ewma", "pct_change",
    "kdj", "williams_r", "atr", "obv", "rsi", "rsi_cutler", "macd", "bollinger"])
_group("组合绩效（收益/回撤为百分数）").extend([
    "max_drawdown", "sharpe_ratio", "sortino_ratio", "sharpe_annualized",
    "annualized_return", "annualized_volatility", "cumulative_return", "semivariance",
    "downside_deviation", "value_at_risk", "expected_shortfall", "param_var",
    "calmar_ratio", "kelly_fraction"])
_group("统计").extend(["correlation", "linreg", "spearman", "skew", "kurtosis", "geometric_return",
                         "mean", "variance", "stddev", "median", "percentile", "covariance", "rank", "norminv"])
_group("机器学习（GBDT）").extend(["gbdt_fit", "gbdt_predict"])
_group("位运算").extend(["bitor", "bitand", "bit_or", "bit_xor", "shl", "shr", "div", "mod"])

curated = set(DOC)
stale = sorted(n for n in DOC if n not in names)
if stale:
    sys.exit(f"手写说明里有注册表已没有的名字: {stale}（删掉对应条目再生成）")
no_arity = sorted(n for n in names if n not in ARITY and n not in SIG)
if no_arity:
    sys.exit(f"typecheck.c 的 arity 表缺这些名字，签名无从生成: {no_arity}")
curated_groups = {n for _, g in GROUPS for n in g}
ungrouped = sorted(curated - curated_groups)
if ungrouped:
    sys.exit(f"有手写说明但没放进 GROUPS: {ungrouped}")
auto = [n for n in names if n not in curated]

lines = [
    "// Lume 内置函数声明 —— 由 C 运行时提供，非 .lume 源码定义。",
    "// 本文件仅供编辑器“跳转到定义 / 大纲”参考（Ctrl+Click 内置函数跳到这里），",
    "// 不会被编译或 import。每个函数附行为说明与实现位置。",
    f"// 生成来源：interp.c bridge_seed_builtins() 注册表（{len(names)} 个；"
    f"{len(curated)} 个有手写说明，{len(auto)} 个是自动条目）。",
    "// 生成脚本：editor/lume-vscode/scripts/gen-builtins.py（lume 加内置后重跑即可，",
    "//          `--check` 只校验漂移，接在 `make check` 的 builtins-doc-gate 里）。",
    "",
]
for title, group in GROUPS:
    lines.append(f"// ── {title} ──")
    for n in group:
        doc = DOC[n]
        if isinstance(doc, tuple):
            body = "\n//   ".join(doc)
        else:
            body = doc
        lines.append(f"// {body}")
        lines.append(f"func {SIG[n]} {{}}  // 实现: {_impl(n, reg_map[n])}")
        lines.append("")

if auto:
    lines.append("// ── 其他内建（自动条目：签名取自 typecheck.c 的 arity，说明待补）──")
    lines.append("//")
    lines.append("// 这一组是机械生成的：能跳到定义、能看到参数个数与实现文件，但没有行为/边界/报错文案。")
    lines.append("// 要升级成精讲条目，就在本脚本的 SIG/DOC/IMPL 里补上并加进 GROUPS 再重跑；")
    lines.append("// docs/LUME.md 的内建表是写说明的现成底稿。")
    lines.append("")
    reg_map = dict(REG)
    for n in sorted(auto):
        bf = reg_map[n]
        lo, hi = ARITY.get(n, (0, -1))
        notes = []
        if n in _host_only:
            notes.append("host-only（lume-core 没有）")
        if bf != "b_" + n:
            notes.append(f"注册表复用 {bf}（别名）")
        comment = f"参数 {lo}..{'任意' if hi < 0 else hi}"
        if notes:
            comment += "；" + "；".join(notes)
        comment += "。行为说明待补"
        lines.append(f"// {comment}")
        lines.append(f"func {_sig_auto(n, bf)} {{}}  // 实现: {_impl(n, bf)}")
        lines.append("")

body = "\n".join(lines).rstrip() + "\n"
declared = re.findall(r"(?m)^func ([a-z_][a-z0-9_]*)\(", body)
if sorted(declared) != sorted(names):
    sys.exit(f"生成结果与注册表不一致（多={sorted(set(declared) - set(names))}，"
             f"少={sorted(set(names) - set(declared))}）")

if "--check" in sys.argv:
    old = open(OUT, encoding="utf-8").read() if os.path.exists(OUT) else ""
    if old != body:
        print(f"{OUT} 与注册表漂移：重跑 python3 editor/lume-vscode/scripts/gen-builtins.py",
              file=sys.stderr)
        sys.exit(1)
    print(f"builtins.lume 与注册表一致（{len(names)} 个内置，{len(auto)} 个自动条目）")
    sys.exit(0)

open(OUT, "w", encoding="utf-8").write(body)
print(f"builtins.lume 已生成：{len(names)} 个内置函数"
      f"（手写 {len(curated)} / 自动 {len(auto)}；{OUT}）")

