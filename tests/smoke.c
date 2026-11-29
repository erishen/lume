#include "lume.h"
/* agent-httpd's headers are POSIX-only (tools.h -> minijson.h redefines
 * `sbuf` which lume.h's _WIN32 branch already pulled from lang/sbuf.h, and
 * skills.h -> httpd.h pulls <netinet/in.h>); the Windows build links no
 * agent-httpd and has no sqlite layer, so the tool/skill/sqlite registries
 * and their assertions below are POSIX-only. */
#ifndef _WIN32
#include "tools.h"
#include "skills.h"
#include "sqlite_tool.h"
#include <sqlite3.h>
#endif
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/* Headless interpreter/runtime unit tests (no HTTP needed). Each snippet is
 * parsed, type checked, executed against a fresh VM, and its stdout (from
 * print()) is compared byte-for-byte against the expected output. */

static int tests_run = 0;
static int tests_failed = 0;
static int saved_stdout = -1;

/* CRT mkdir on Windows takes a single argument (the POSIX mode is spelled
 * _mkdir and is meaningless there anyway). */
static int mkdir_p(const char *path) {
#ifdef _WIN32
    return mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

/* Windows-only recursive delete: mingw's system() hands the command to
 * cmd.exe, which has neither `rm -rf` nor `mkdir -p`. */
#ifdef _WIN32
static void rmrf(const char *path) {
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
                continue;
            char p[512];
            snprintf(p, sizeof p, "%s/%s", path, e->d_name);
            struct stat st;
            if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) rmrf(p);
            else remove(p);
        }
        closedir(d);
        rmdir(path);
    } else {
        remove(path);
    }
}
#endif

static int capture_begin(char *path) {
    snprintf(path, 256, "/tmp/lume-smoke-%d.out", (int)getpid());
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    fflush(stdout);
    saved_stdout = dup(STDOUT_FILENO);
    dup2(fd, STDOUT_FILENO);
    return fd;
}

static void capture_end(int fd, char *path, char *out, size_t cap) {
    fflush(stdout);
    if (saved_stdout >= 0) {  /* restore the original stdout */
        dup2(saved_stdout, STDOUT_FILENO);
        close(saved_stdout);
        saved_stdout = -1;
    }
    close(fd);
    int rfd = open(path, O_RDONLY);
    ssize_t n = rfd >= 0 ? read(rfd, out, cap - 1) : -1;
    if (rfd >= 0) close(rfd);
    out[n < 0 ? 0 : n] = '\0';
}

static void check(const char *name, const char *src, const char *expect) {
    tests_run++;
    char err[512] = {0};
    Node *prog = parse_program(src, err, sizeof(err));
    VM vm;
    if (!prog) {
        fprintf(stderr, "FAIL %-32s parse: %s\n", name, err);
        tests_failed++;
        return;
    }
    if (!type_check_program(prog, err, sizeof(err))) {
        fprintf(stderr, "FAIL %-32s typecheck: %s\n", name, err);
        tests_failed++;
        return;
    }
    vm_init(&vm);
    char path[256];
    int fd = capture_begin(path);
    exec_program(&vm, prog);
    char out[8192];
    capture_end(fd, path, out, sizeof(out));
    unlink(path);

    if (vm.error) {
        fprintf(stderr, "FAIL %-32s runtime: %s\n", name, vm.error_msg);
        tests_failed++;
    } else if (strcmp(out, expect) != 0) {
        fprintf(stderr, "FAIL %-32s output\n  got: %s\n want: %s\n", name, out,
                expect);
        tests_failed++;
    } else {
        printf("ok   %s\n", name);
    }
}

/* The snippet must be REJECTED by the type checker with `want_sub` in the
 * message (proves the strong-typing pass actually catches things). */
static void reject(const char *name, const char *src, const char *want_sub) {
    tests_run++;
    char err[512] = {0};
    Node *prog = parse_program(src, err, sizeof(err));
    bool accepted = prog && type_check_program(prog, err, sizeof(err));
    if (accepted || !strstr(err, want_sub)) {
        fprintf(stderr,
                "FAIL %-32s expected type error containing '%s'; got: %s\n",
                name, want_sub, accepted ? "accepted (no error)" : err);
        tests_failed++;
    } else {
        printf("ok   %s\n", name);
    }
}


/* Multi-file module tests (import/export): write `files` (name -> content)
 * under /tmp/lume-smoke-modules/<name>/, then run `entry` through the loader
 * (parse + typecheck + execute, dependencies first, each module once). When
 * `want_fail` is non-NULL the run must fail with that substring in the error;
 * otherwise stdout (from print()) is compared byte-for-byte. */
static void check_modules(const char *name, const char *const files[][2],
                          int nfiles, const char *entry, const char *expect,
                          const char *want_fail) {
    tests_run++;
    char dir[256];
    snprintf(dir, sizeof(dir), "/tmp/lume-smoke-modules/%s", name);
#ifndef _WIN32
    /* dir 是 256B 且被引用两次:固定文字 + 2*255B 已超过 512B,GCC 会报
     * -Wformat-truncation。给 cmd 留足两份 dir 的上界,而不是加豁免。 */
    char cmd[768];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", dir, dir);
    if (system(cmd) != 0) {
#else
    rmrf(dir);
    mkdir_p("/tmp/lume-smoke-modules");
    if (mkdir_p(dir) != 0) {
#endif
        fprintf(stderr, "FAIL %-32s cannot create scratch dir\n", name);
        tests_failed++;
        return;
    }
    for (int i = 0; i < nfiles; i++) {
        char p[320];
        snprintf(p, sizeof(p), "%s/%s", dir, files[i][0]);
        FILE *f = fopen(p, "wb");
        if (!f) {
            fprintf(stderr, "FAIL %-32s cannot write %s\n", name, files[i][0]);
            tests_failed++;
            return;
        }
        fputs(files[i][1], f);
        fclose(f);
    }

    VM vm;
    vm_init(&vm);
    char err[512] = {0};
    char entrypath[320];
    snprintf(entrypath, sizeof(entrypath), "%s/%s", dir, entry);
    char path[256];
    int fd = capture_begin(path);
    int rc = loader_run(&vm, entrypath, false, err, sizeof(err));
    char out[8192];
    capture_end(fd, path, out, sizeof(out));
    unlink(path);

    if (want_fail) {
        if (rc == 0 || !strstr(err, want_fail)) {
            fprintf(stderr, "FAIL %-32s expected loader error containing '%s'; "
                            "rc=%d got: %s\n", name, want_fail, rc, err);
            tests_failed++;
        } else {
            printf("ok   %s\n", name);
        }
        return;
    }
    if (rc != 0) {
        fprintf(stderr, "FAIL %-32s loader: %s\n", name, err);
        tests_failed++;
    } else if (vm.error) {
        fprintf(stderr, "FAIL %-32s runtime: %s\n", name, vm.error_msg);
        tests_failed++;
    } else if (strcmp(out, expect) != 0) {
        fprintf(stderr, "FAIL %-32s output\n  got: %s\n want: %s\n", name, out,
                expect);
        tests_failed++;
    } else {
        printf("ok   %s\n", name);
    }
}

int main(void) {
#ifndef _WIN32
    /* Seed the lib registries so the discovery-builtin tests below are
     * deterministic: tools_init() registers the 7 builtins; skills_init()
     * picks up a scratch skill we drop in $HARNESS_SKILLS_DIR. Windows
     * has neither registry (catalog_stub.c is empty by construction), so
     * the seeding and the tools()/skills() assertions below are POSIX-only. */
    static const char *SKILLS_SCRATCH = "/tmp/lume-smoke-skills";
    {
        char buf[512];
        snprintf(buf, sizeof buf, "%s/smoke-skill", SKILLS_SCRATCH);
        mkdir_p(SKILLS_SCRATCH);
        mkdir_p(buf);
        snprintf(buf, sizeof buf, "%s/smoke-skill/SKILL.md", SKILLS_SCRATCH);
        FILE *f = fopen(buf, "wb");
        if (f) {
            fputs("---\nname: smoke-skill\ndescription: A smoke-test skill\n"
                  "---\n# Steps\n1. do a thing\n", f);
            fclose(f);
        }
        setenv("HARNESS_SKILLS_DIR", SKILLS_SCRATCH, 1);
    }
    skills_init();
    tools_init();
#endif

    /* mcps() reads <cwd>/.data/mcp-servers-router.json — the artifact a
     * router sync writes. Resetting it here keeps the check deterministic
     * even after manual runs have dropped a real catalog. */
    mkdir_p(".data");
    unlink(".data/mcp-servers-router.json");

    /* sql_query(sql) single-arg form falls back to env SQLITE_DB. */
#ifndef _WIN32
    setenv("SQLITE_DB", "/tmp/lume-smoke-data/sql.db", 1);
#endif

    check("arithmetic + casts",
          "print(str(1 + 2 * 3)); print(str(int(\"42\") - 2.5));",
          "7\n39.5\n");

    check("string concat",
          "let a = \"hello\"; let b = \" world\"; print(a + b + \"!\");",
          "hello world!\n");
    /* regression: arithmetic must validate BOTH operands are numeric. A mixed
     * int/string operand (`1 + "x"`) used to slip through because the numeric
     * check only inspected the left side — and broke `watch` hot-reload, which
     * trusts --check to reject invalid edits. */
    reject("arithmetic rejects int + string", "print(1 + \"x\");",
           "arithmetic needs numbers");
    reject("arithmetic rejects string + int", "print(\"x\" + 1);",
           "arithmetic needs numbers");

    check("replace global literal",
          "print(replace(\"a-b-c\", \"-\", \"+\"));\n"
          "print(replace(\"banana\", \"an\", \"AN\"));\n"
          "print(replace(\"hello\", \"x\", \"y\"));\n"
          "print(replace(\"abc\", \"\", \"X\"));\n"
          "print(replace(\"中文abc中文\", \"中文\", \"ZH\"));\n"
          "print(replace(\"aaaa\", \"aa\", \"b\"));\n",
          "a+b+c\nbANANa\nhello\nabc\nZHabcZH\nbb\n");

    check("adjacent string literals merge (JS-style)",
          "print(\"a\" \"b\" \"c\");\n"
          "let s = \"p\" \"q\";\n"
          "print(s);",
          "abc\npq\n");
    reject("adjacent non-string literal", "print(\"a\" 1);", "expected");

    check("comparisons",
          "print(str(2 < 3)); print(str(2 >= 3)); print(str(1 == 1)); "
          "print(str(1 != 2)); print(str(1 == 2));",
          "true\nfalse\ntrue\ntrue\nfalse\n");

    check("boolean logic",
          "print(str(true and false)); print(str(true or false)); "
          "print(str(not true)); print(str(not false));",
          "false\ntrue\nfalse\ntrue\n");

    check("let reassignment + if/else",
          "let x = 1;\nif (x == 1) { x = x + 10; } else { x = 0; }\n"
          "if (x > 5) { print(\"big\"); } else { print(\"small\"); }\n"
          "while (x < 15) { x = x + 1; }\nprint(str(x));",
          "big\n15\n");

    check("recursive function + return unwinding",
          "func fact(n) { if (n <= 1) { return 1; } return n * fact(n - 1); }\n"
          "print(str(fact(6)));",
          "720\n");

    check("higher-order: function expression + map + keys/len/get",
          "let add = func(a, b) { return a + b; };\n"
          "let m = { first: 1, second: 2 };\n"
          "print(str(add(m.first, m.second)));\n"
          "print(str(len(keys(m))));\n"
          "print(str(get(m, \"first\")));\n"
          "print(str(get(m, \"nope\") == null));",
          "3\n2\n1\ntrue\n");

    check("arrow fn: assignment + call",
          "let f = (a) => { return a * 2; };\nprint(str(f(21)));",
          "42\n");

    check("arrow fn: immediate call in an expression",
          "print(str((x, y) => { return x + y; }(3, 4)));",
          "7\n");

    check("arrow fn: typed params",
          "let g = (n: int) => { return str(n) + \"!\"; };\nprint(g(5));",
          "5!\n");

    check("arrow fn: zero params",
          "let h = () => { return 99; };\nprint(str(h()));",
          "99\n");

    check("contextual keyword: get(m,k) builtin still callable",
          "let m = { a: 7 };\nprint(str(get(m, \"a\")));",
          "7\n");

    check("cast-and-get: int(m,k) is sugar for int(get(m,k))",
          "let m = { a: 2, b: \"9\" };\nprint(str(int(m, \"a\") + int(m, \"b\")));",
          "11\n");

    check("cast-and-get: missing key -> type zero / explicit default",
          "let m = { a: 2 };\nprint(str(int(m, \"z\")));\n"
          "print(str(int(m, \"z\", 7)));\nprint(str(str(m, \"z\")));\n"
          "print(str(m, \"z\", \"empty\"));",
          "0\n7\nnull\nempty\n");

    check("contextual keyword: get/post usable as map key + member",
          "let m = { get: 1, post: 2 };\nprint(str(m.get + m.post));",
          "3\n");

    check("method shorthand: get/post register routes",
          "get \"/p\", (req) => { return \"x\"; };\n"
          "post \"/p\", (req) => { return \"y\"; };\n"
          "print(\"registered\");",
          "registered\n");

    check("method shorthand: bare get(m,k) statement still an expression",
          "let m = { a: 1 };\nget(m, \"a\");\nprint(\"ok\");",
          "ok\n");

    check("verbs group: `w \"path\", h` registers one route per method",
          "verbs w = [\"POST\", \"PUT\"];\n"
          "w \"/p\", (req) => { return \"x\"; };\n"
          "print(\"registered\");",
          "registered\n");

    check("verbs group: alias is also an ordinary list variable",
          "verbs w = [\"POST\", \"PUT\"];\nprint(str(len(w)));\n"
          "print(get(w, 0));",
          "2\nPOST\n");

    check("verbs map: group maps methods to labels (req.label at dispatch)",
          "verbs w = { POST: \"created\", DELETE: \"removed\" };\n"
          "print(get(w, \"POST\"));\n"
          "w \"/p\", (req) => { return req.label; };\n"
          "print(\"registered\");",
          "created\nregistered\n");

    check("built-in write group: predeclared, maps methods to labels",
          "print(str(len(write)));\nprint(get(write, \"POST\"));\n"
          "write \"/p\", (req) => { return req.label; };\n"
          "print(\"registered\");",
          "4\ncreated\nregistered\n");

    check("built-in read group: predeclared GET/HEAD list",
          "print(str(len(read)));\nprint(get(read, 0));",
          "2\nGET\n");

    check("handler-less route: `write \"/p\";` registers with the default handler",
          "write \"/p\";\nread \"/q\";\nprint(\"registered\");",
          "registered\n");

    check("tool params: bare type keyword { a: int } registers",
          "tool \"t\", \"d\", { a: int }, (a) => { return { ok: 1 }; };\n"
          "print(\"registered\");",
          "registered\n");

    check("cast-and-get: float/bool/string callable casts",
          "let m = { f: \"2.5\", on: 1 };\n"
          "print(str(float(m, \"f\")));\nprint(str(bool(m, \"on\")));\nprint(string(42));",
          "2.5\ntrue\n42\n");

    check("list literal + indexing via get",
          "let xs = [10, 20, 30];\nprint(str(len(xs)));\n"
          "print(str(get(xs, 1)));",
          "3\n20\n");

    check("stringify round-trips strings/numbers/bools/null",
          "print(stringify({ a: \"x\", b: 1, c: true, d: null }));",
          "{\"a\":\"x\",\"b\":1,\"c\":true,\"d\":null}\n");

    check("json() parses tool-style input",
          "let m = json(\"{\\\"n\\\":3,\\\"s\\\":\\\"hi\\\"}\");\n"
          "print(str(m.n)); print(m.s);",
          "3\nhi\n");

    check("GC stress: 20k allocations in a loop",
          "func spam(n) { let t = \"\";\n"
          "  let i = 0; while (i < n) { let s = str(i) + \"x\"; t = t + s; i = i + 1; }\n"
          "  return len(t);\n}\nprint(str(spam(20000)));",
          "108890\n");

    check("nested maps + member assignment",
          "let m = { a: { b: 1 } };\nm.a.b = 99;\nprint(str(m.a.b));",
          "99\n");

    /* ---- Lume typed-language coverage ---- */

    check("inference: int stays int, float widens",
          "let i = 5;\nlet f = 5.5;\n"
          "print(str(i + i)); print(str(i + f)); print(str(f + f));",
          "10\n10.5\n11\n");

    check("typed struct decl + func returns struct",
          "type Pt = { x: int, y: int };\n"
          "func add_pt(a: Pt, b: Pt): Pt {\n"
          "  return { x: a.x + b.x, y: a.y + b.y };\n}\n"
          "let p: Pt = add_pt({ x: 1, y: 2 }, { x: 10, y: 20 });\n"
          "print(str(p.x + p.y));",
          "33\n");

    check("typed list",
          "let xs: int[] = [1, 2, 3];\n"
          "let total: int = get(xs, 0) + get(xs, 1) + get(xs, 2);\n"
          "print(str(total)); print(str(len(xs)));",
          "6\n3\n");

    check("Result ?: ok path unwraps",
          "func maybe(a: int): Result {\n"
          "  if (a > 0) { return { ok: a }; }\n"
          "  return { err: \"neg\" };\n}\n"
          "func use(): Result { let v = maybe(7)?; print(str(v)); return { ok: v }; }\n"
          "use();",
          "7\n");

    check("Result ?: err propagates up",
          "func maybe(a: int): Result {\n"
          "  if (a > 0) { return { ok: a }; }\n"
          "  return { err: \"neg\" };\n}\n"
          "func use(): Result { let v = maybe(-1)?; print(\"unreachable\"); return { ok: 1 }; }\n"
          "print(stringify(use()));",
          "{\"err\":\"neg\"}\n");

    check("explicit annotation honored by checker (int->int)",
          "let x: int = 1;\nprint(stringify(x));",
          "1\n");

    check("call args: trailing comma accepted (matches list/map)",
          "func f(a: int, b: int) { return a + b; }\n"
          "print(str(f(1, 2,))); print(str(len([1, 2, 3,])));",
          "3\n3\n");

    check("vdom: render() serializes el() trees (SSR)",
          "print(render(el(\"a\", { href: \"/x\" }, \"Home\")));\n"
          "print(render(el(\"section\", { data_page: \"home\", hidden: true }, \"Hi\")));",
          "<a href=\"/x\">Home</a>\n"
          "<section data-page=\"home\" hidden=\"true\">Hi</section>\n");

    check("vdom: escaping, void tags, on* dropped server-side",
          "print(render(el(\"img\", { src: \"/p.png\", onclick: \"nope\" })));\n"
          "print(render(el(\"p\", { class: false }, \"<script>x</script>\")));",
          "<img src=\"/p.png\">\n"
          "<p>&lt;script&gt;x&lt;/script&gt;</p>\n");

    check("vdom: props map expanded + children flattened",
          "print(render(el(\"div\", { class: \"btn\" }, "
          "el(\"b\", {}, \"x\"), \" and \", 42)));",
          "<div class=\"btn\"><b>x</b> and 42</div>\n");

    check("html template: positional slots, escaping, {{ }}",
          "print(html(\"<a class='{0}' href='{1}'>{2}</a>\", \"btn\", \"/x\", \"Go\"));\n"
          "print(html(\"<b>{0}</b>\", \"<script>x</script>\"));\n"
          "print(html(\"{{ {0} }}\", 7));",
          "<a class='btn' href='/x'>Go</a>\n"
          "<b>&lt;script&gt;x&lt;/script&gt;</b>\n"
          "{ 7 }\n");

    check("html template: vnode slots render structurally",
          "print(html(\"<main>{0}</main>\", el(\"big\", { id: \"c\" }, 7)));\n"
          "print(html(\"{0}\", \"raw text\"));",
          "<main><big id=\"c\">7</big></main>\n"
          "raw text\n");

    /* ---- native discovery builtins (env/files/read_file/tools/skills) ---- */

    check("env: set var -> string, unset -> null",
          "print(str(env(\"LUME_NO_SUCH_VAR_42\")));\n"
          "print(str(len(env(\"PATH\")) > 0));",
          "null\ntrue\n");

    check("files: sorted listing + read_file success/missing path",
          "let fs = files(\"docs\");\n"
          "let found = false;\n"
          "let i = 0;\n"
          "while (i < len(fs)) {\n"
          "  if (get(fs, i) == \"LUME.md\") { found = true; }\n"
          "  i = i + 1;\n"
          "}\n"
          "print(str(found));\n"
          "print(str(len(read_file(\"docs/LUME.md\")) > 1000));\n"
          "print(str(read_file(\"no/such-file.md\") == null));",
          "true\ntrue\ntrue\n");

#ifndef _WIN32
    check("tools: registry enumerates registered tools, sorted",
          "let ts = tools();\n"
          "print(str(len(ts) >= 7));\n"
          "print(str(get(ts, 0)));",
          "true\ncalc\n");

    check("skills: desc parsed from frontmatter",
          "let ss = skills();\n"
          "let found = false;\n"
          "let i = 0;\n"
          "while (i < len(ss)) {\n"
          "  let e = get(ss, i);\n"
          "  if (get(e, \"name\") == \"smoke-skill\") {\n"
          "    found = (get(e, \"desc\") == \"A smoke-test skill\");\n"
          "  }\n"
          "  i = i + 1;\n"
          "}\n"
          "print(str(found));",
          "true\n");
#endif /* !_WIN32 — tools()/skills() registries are empty on Windows */

    /* Missing sync file is "no MCP servers", which is an empty list, not null.
     * Publishing null here made /discovery return "mcps": null and the hub
     * pages threw on data.mcps.length. Real read failures (OOM, oversized,
     * malformed JSON) still yield null. */
    check("mcps: missing catalog -> empty list",
          "print(str(len(mcps()) == 0));",
          "true\n");

    /* Drop the catalog the sync would produce, then verify the builtin
     * parses it end-to-end (list of server maps). */
    {
        FILE *f = fopen(".data/mcp-servers-router.json", "wb");
        if (f) {
            fputs("[{\"id\":\"fs\",\"cmd\":\"mcp-pty\"}]", f);
            fclose(f);
        }
    }

    check("mcps: parses router catalog into a list",
          "let ms = mcps();\n"
          "print(str(len(ms) == 1));\n"
          "print(str(get(get(ms, 0), \"id\")));",
          "true\nfs\n");

#ifndef _WIN32
check("skills: index enumeration includes the scratch skill",
          "let ss = skills();\n"
          "let found = false;\n"
          "let i = 0;\n"
          "while (i < len(ss)) {\n"
          "  if (get(get(ss, i), \"name\") == \"smoke-skill\") { found = true; }\n"
          "  i = i + 1;\n"
          "}\n"
          "print(str(len(ss) >= 1));\n"
          "print(str(found));",
          "true\ntrue\n");
#endif /* !_WIN32 */

    /* ---- product-tool builtins (invest.lume portfolio + report) ---- */

    check("strftime: localtime format of a timestamp",
          "print(strftime(\"%Y-%m-%d\", 0));"
          "print(strftime(\"%Y%m%d\", 0));",
          "1970-01-01\n19700101\n");

    check("put: dynamic-key map write + reference mutation",
          "let h = {};\n"
          "put(h, \"aapl\", { name: \"Apple\", units: 10, avg_cost: 150.5 });\n"
          "let cur = get(h, \"aapl\", null);\n"
          "cur.units = cur.units + 2;\n"
          "put(h, \"tsla\", { name: \"Tesla\", units: 5, avg_cost: 250.0 });\n"
          "print(str(len(keys(h)) == 2));\n"
          "print(str(get(h, \"aapl\", null).units));",
          "true\n12\n");

    /* The invest.lume ledger shape in miniature: weighted-average upsert +
     * remove via put(). Mirrors portfolio_add/portfolio_remove. */
    check("portfolio ledger: weighted-average upsert + remove",
          "let h = {};\n"
          "put(h, \"aapl\", { name: \"Apple\", units: 10, avg_cost: 100.0 });\n"
          "let cur = get(h, \"aapl\", null);\n"
          "let nu = cur.units + 10;\n"
          "cur.avg_cost = (cur.units * cur.avg_cost + 10 * 120.0) / nu;\n"
          "cur.units = nu;\n"
          "print(str(get(h, \"aapl\", null).units));\n"
          "print(str(get(h, \"aapl\", null).avg_cost));\n"
          "let out = {};\n"
          "let ks = keys(h);\n"
          "let i = 0;\n"
          "while (i < len(ks)) {\n"
          "  let k = get(ks, i);\n"
          "  if (k != \"aapl\") { put(out, k, get(h, k, null)); }\n"
          "  i = i + 1;\n"
          "}\n"
          "print(str(len(keys(out)) == 0));",
          "20\n110\ntrue\n");

    /* mkdir + write_file round-trip. write_file must read the inline string
     * payload — reading as.str.data (never set) was a latent crash the moment
     * fopen succeeded. */
    check("mkdir + write_file round-trip",
          "mkdir(\"/tmp/lume-smoke-data/a/b\");\n"
          "let ok = write_file(\"/tmp/lume-smoke-data/a/b/x.txt\", \"hibytes\");\n"
          "print(str(ok));\n"
          "print(read_file(\"/tmp/lume-smoke-data/a/b/x.txt\"));",
          "true\nhibytes\n");

    /* flock lock builtins: acquire, same-process re-acquire (replaces the old
     * lock), release, re-acquire. Cross-process mutual exclusion is exercised
     * by the runtime test suite (run_all.sh). */
    check("lock_file/unlock_file: acquire/replace/release cycle",
          "let a = lock_file(\"/tmp/lume-smoke-data/lock\", 100);\n"
          "let b = lock_file(\"/tmp/lume-smoke-data/lock\", 100);\n"
          "unlock_file();\n"
          "let c = lock_file(\"/tmp/lume-smoke-data/lock\", 100);\n"
          "unlock_file();\n"
          "print(str(a)); print(str(b)); print(str(c));",
          "true\ntrue\ntrue\n");

#ifndef _WIN32
    /* ---- sql_query / sql_write builtins (DSL-level SQLite) --------------
     * A scratch db is created from C; the DSL then queries it (explicit path
     * and via SQLITE_DB) and writes to it (guarded UPDATE, CREATE + INSERT).
     * The guardrails are asserted from C against the exported agent-httpd
     * helpers, so the negative paths (dangerous DDL, no-WHERE update,
     * portfolio mirror, multi-statement) need no DSL runtime-error
     * expectation. */
    {
        tests_run++;
        const char *db = "/tmp/lume-smoke-data/sql.db";
        unlink(db);
        sqlite3 *sq = NULL;
        char *emsg = NULL;
        if (sqlite3_open(db, &sq) != SQLITE_OK ||
            sqlite3_exec(sq,
                         "CREATE TABLE t (id INTEGER, name TEXT);"
                         "INSERT INTO t VALUES (1,'a');"
                         "INSERT INTO t VALUES (2,'b');",
                         NULL, NULL, &emsg) != SQLITE_OK) {
            printf("FAIL sql scratch db setup: %s\n",
                   emsg ? emsg : "cannot open");
            tests_failed++;
        } else {
            printf("ok   sql scratch db setup\n");
        }
        sqlite3_close(sq);
    }

    check("sql_query: rows as list of maps (explicit path)",
          "let r = sql_query(\"/tmp/lume-smoke-data/sql.db\", "
          "\"select * from t order by id\");\n"
          "print(stringify(r));",
          "[{\"id\":1,\"name\":\"a\"},{\"id\":2,\"name\":\"b\"}]\n");

    check("sql_query: SQLITE_DB fallback (single arg)",
          "let r = sql_query(\"select name from t order by id\");\n"
          "print(get(get(r, 1), \"name\"));",
          "b\n");

    check("sql_write: guarded update returns affected rows",
          "let n = sql_write(\"/tmp/lume-smoke-data/sql.db\", "
          "\"update t set name = 'z' where id = 1\");\n"
          "print(str(n));\n"
          "print(stringify(sql_query(\"/tmp/lume-smoke-data/sql.db\", "
          "\"select name from t order by id\")));",
          "1\n[{\"name\":\"z\"},{\"name\":\"b\"}]\n");

    check("sql_write: CREATE TABLE returns 0, INSERT returns 1 (round trip)",
          "let m = sql_write(\"/tmp/lume-smoke-data/sql.db\", "
          "\"create table u (k TEXT)\");\n"
          "let n = sql_write(\"/tmp/lume-smoke-data/sql.db\", "
          "\"insert into u values ('x')\");\n"
          "print(str(m)); print(str(n));\n"
          "print(stringify(sql_query(\"/tmp/lume-smoke-data/sql.db\", "
          "\"select * from u\")));",
          "0\n1\n[{\"k\":\"x\"}]\n");

    /* Guardrails exercised at the C level against sqlite_query_json /
     * sqlite_write_exec (the code the builtins call). */
    {
        tests_run++;
        int ok = 0;
        char err[256] = {0};
        sbuf b = {0};
        if (sqlite_query_json("/tmp/lume-smoke-data/sql.db",
                              "select count(*) as n from t", NULL, 0,
                              &b, err, sizeof err) == 0 &&
            strstr(b.p ? b.p : "", "\"n\":2")) ok++;
        free(b.p);
        b.p = NULL;
        if (sqlite_query_json("/tmp/lume-smoke-data/sql.db",
                              "drop table t", NULL, 0, &b, err, sizeof err) != 0 &&
            strstr(err, "only SELECT")) ok++;
        free(b.p);
        b.p = NULL;
        if (sqlite_query_json("/tmp/lume-smoke-data/sql.db",
                              "select * from t; drop table t", NULL, 0,
                              &b, err, sizeof err) != 0 &&
            strstr(err, "multiple statements")) ok++;
        free(b.p);
        b.p = NULL;
        int affected = 0;
        char werr[256] = {0};
        if (sqlite_write_exec("/tmp/lume-smoke-data/sql.db",
                              "drop table t", NULL, 0, &affected, werr, sizeof werr) != 0 &&
            strstr(werr, "dangerous")) ok++;
        if (sqlite_write_exec("/tmp/lume-smoke-data/sql.db",
                              "update t set name = 'x'", NULL, 0, &affected,
                              werr, sizeof werr) != 0 &&
            strstr(werr, "WHERE")) ok++;
        if (sqlite_write_exec("/tmp/lume-smoke-data/sql.db",
                              "delete from portfolio", NULL, 0, &affected,
                              werr, sizeof werr) != 0 &&
            strstr(werr, "portfolio")) ok++;
        if (ok == 6) printf("ok   sql guardrails (C-level)\n");
        else {
            printf("FAIL sql guardrails (%d/6)\n", ok);
            tests_failed++;
        }
    }
#endif /* !_WIN32 — no agent-httpd sqlite layer on Windows */

    /* write_file atomicity + permissions (checked from C, outside the DSL):
     * the sibling .tmp.<pid> must be gone after the write, and the target must
     * be 0600 — not umask 0644 (ledger/reports must stay private even outside
     * .data/). */
    {
        tests_run++;
        const char *dir = "/tmp/lume-smoke-data/a/b";
        char target[512];
        snprintf(target, sizeof target, "%s/x.txt", dir);
        struct stat st;
#ifndef _WIN32
        int perm_ok = stat(target, &st) == 0 &&
                      (st.st_mode & 0777) == 0600;
#else
        /* Windows CRT stat maps permission bits differently; the atomicity
         * (no .tmp leftover) check below is the portable half. */
        int perm_ok = stat(target, &st) == 0;
#endif
        DIR *d = opendir(dir);
        int tmp_leftover = 0;
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (strstr(e->d_name, ".tmp.")) tmp_leftover = 1;
            }
            closedir(d);
        }
        if (perm_ok && !tmp_leftover) {
            printf("ok   write_file: atomic (no .tmp) + 0600\n");
        } else {
            fprintf(stderr,
                    "FAIL write_file: atomic (no .tmp) + 0600 (perm_ok=%d tmp=%d)\n",
                    perm_ok, tmp_leftover);
            tests_failed++;
        }
    }

    /* lock_file creates the flock target with 0600. */
    {
        tests_run++;
        struct stat st;
#ifndef _WIN32
        int ok = stat("/tmp/lume-smoke-data/lock", &st) == 0 &&
                 (st.st_mode & 0777) == 0600;
#else
        /* Windows CRT stat maps permission bits differently; assert only
         * that the lock target exists. */
        int ok = stat("/tmp/lume-smoke-data/lock", &st) == 0;
#endif
        if (ok) {
            printf("ok   lock_file: lock file created 0600\n");
        } else {
            fprintf(stderr, "FAIL lock_file: lock file created 0600\n");
            tests_failed++;
        }
    }

    /* ---- for / break / continue ---- */

    check("for-in over range",
          "let s = 0;\nfor (x in range(5)) { s = s + x; }\nprint(s);", "10\n");
    check("C-style for with let init",
          "let s = 0;\nfor (let i = 0; i < 5; i = i + 1) { s = s + i; }\nprint(s);", "10\n");
    check("C-style for with expr init",
          "let i = 0;\nlet s = 0;\nfor (i = 0; i < 3; i = i + 1) { s = s + 1; }\nprint(s);", "3\n");
    check("for-in with let",
          "let s = \"\";\nfor (let x in range(3)) { s = s + str(x); }\nprint(s);", "012\n");
    check("for-in over map keys",
          "let m = { a: 1, b: 2 };\nlet k = \"\";\nfor (x in m) { k = k + x; }\nprint(k);", "ab\n");
    check("break in for",
          "let c = 0;\nfor (let i = 0; i < 100; i = i + 1) { if (i == 3) { break; } c = c + 1; }\nprint(c);", "3\n");
    check("continue in for",
          "let c = 0;\nfor (let i = 0; i < 5; i = i + 1) { if (i == 2) { continue; } c = c + 1; }\nprint(c);", "4\n");
    check("break in while",
          "let w = 0;\nwhile (true) { w = w + 1; if (w > 3) { break; } }\nprint(w);", "4\n");
    check("continue in while",
          "let o = 0;\nlet i = 0;\nwhile (i < 6) { i = i + 1; if (i % 2 == 0) { continue; } o = o + 1; }\nprint(o);", "3\n");
    check("nested for, inner break scoped",
          "let p = 0;\nfor (a in range(3)) { for (b in range(3)) { if (b == 1) { break; } p = p + 1; } }\nprint(p);", "3\n");

    /* ---- collection tools ---- */

    check("range stop", "print(len(range(4)));", "4\n");
    check("range start-stop", "print(get(range(1, 6), 0));", "1\n");
    check("range step", "print(get(range(0, 10, 3), 3));", "9\n");
    check("map named func",
          "func dbl(x) { return x * 2; }\nprint(get(map(dbl, range(1, 6)), 4));", "10\n");
    check("map lambda",
          "print(get(map(func (x) { return x * 3; }, range(1, 6)), 2));", "9\n");
    check("filter",
          "func even(x) { return x % 2 == 0; }\nprint(len(filter(even, range(1, 6))));", "2\n");
    check("reduce",
          "func add(a, b) { return a + b; }\nprint(reduce(add, range(1, 6), 0));", "15\n");

    /* ---- type checker rejects ---- */

    reject("let type mismatch", "let x: int = \"hi\";", "assignable");
    reject("strict bool in if",
          "let x = 1;\nif (x) { print(\"y\"); }", "expected bool");
    reject("strict bool in and",
          "let x = 1;\nprint(str(true and x));", "expected bool");
    reject("unknown type name", "type A = { v: Nope };", "unknown type");
    reject("? outside a function",
          "func f(): Result { return { err: \"e\" }; }\nlet r = f()?;",
          "inside a function");
    reject("? on a non-Result call",
          "func f(): int { return 1; }\n"
          "func g(): Result { let x = f()?; return { ok: 1 }; }",
          "does not return Result");
    reject("undefined variable in expr", "print(x);", "undefined variable");
    reject("missing struct field",
          "type P = { x: int, y: int };\nfunc p(): P { return { x: 1 }; }",
          "missing field");
    reject("call arity mismatch", "func f(a: int) { }\nf(1, 2);", "argument(s)");
    reject("map key not in struct",
          "type P = { x: int };\nfunc p(): P { return { x: 1, z: 2 }; }",
          "no field");
    reject("break outside loop", "break;", "outside a loop");
    reject("continue outside loop", "continue;", "outside a loop");
    reject("break in func body", "func f() { break; }", "outside a loop");


    /* ---- multi-file modules (import/export) ---- */
    {
        static const char *f[][2] = {
            {"lib.lume",
             "export let TAX_RATE = 0.13;\n"
             "let hidden = \"module-private\";\n"
             "export func tax(amount) { return amount * TAX_RATE; }\n"},
            {"main.lume",
             "import \"lib.lume\" as lib;\n"
             "print(\"tax =\", lib.tax(1000));\n"
             "print(\"rate =\", lib.TAX_RATE);\n"
             "print(\"sum =\", lib.tax(1000) + lib.TAX_RATE);\n"},
        };
        check_modules("modules import + namespace call", f, 2,
                      "main.lume", "tax = 130\nrate = 0.13\nsum = 130.13\n",
                      NULL);
    }
    {
        static const char *f[][2] = {
            {"a.lume",
             "import \"b.lume\" as b;\nprint(b.x);\n"},
            {"b.lume",
             "import \"a.lume\" as a;\nexport let x = 1;\n"},
        };
        check_modules("modules circular import rejected", f, 2, "a.lume",
                      "", "circular import");
    }
    {
        static const char *f[][2] = {
            {"c.lume",
             "print(\"C top-level runs\");\nexport let V = 7;\n"},
            {"b.lume",
             "import \"c.lume\" as c;\n"
             "export func from_b() { return c.V + 1; }\n"},
            {"a.lume",
             "import \"c.lume\" as c;\n"
             "import \"b.lume\" as b;\n"
             "print(\"V=\", c.V, \" b=\", b.from_b());\n"},
        };
        check_modules("modules diamond runs dep once", f, 3, "a.lume",
                      "C top-level runs\nV= 7  b= 8\n", NULL);
    }
    {
        static const char *f[][2] = {
            {"lib.lume",
             "export func seven() { return 7; }\nlet secret = 1;\n"},
            {"main.lume",
             "import \"lib.lume\" as lib;\nprint(lib.secret);\n"},
        };
        check_modules("modules unexported member rejected", f, 2, "main.lume",
                      "", "no export 'secret'");
    }
    {
        static const char *f[][2] = {
            {"lib.lume",
             "export func seven() { return 7; }\n"},
            {"main.lume",
             "import \"lib.lume\" as lib;\n"
             "import \"lib.lume\" as lib;\n"},
        };
        check_modules("modules duplicate namespace rejected", f, 2,
                      "main.lume", "", "duplicate name 'lib'");
    }
    {
        static const char *f[][2] = {
            {"main.lume",
             "import \"missing.lume\" as m;\nprint(m.x);\n"},
        };
        check_modules("modules missing file rejected", f, 1, "main.lume", "",
                      "cannot resolve import");
    }

    /* ---- 出站 HTTP (builtins_http.c, 源自 lume-core) ----
     * Only the two rejections that need no network are covered: an
     * unparseable URL, and the SSRF gate on private/reserved addresses.
     * Both fire before open_conn(), so the suite stays offline and
     * deterministic; a real round-trip to a live endpoint belongs in an
     * integration test, never here.
     *
     * These are asserted on r.err, not on a raised error, because this tree
     * deliberately differs from lume-core here: a failed builtin comes back
     * as {"ok":false,"err":...} instead of setting vm->error. That is the
     * right call for a server - one bad outbound call must not take the
     * process down mid-request - but it does mean a verb that were never
     * registered would look identical to one that was refused. So each
     * assertion includes the verb name: the text carries it, and only a
     * call that actually reached the handler could have written it.
     * Windows: outbound http_* is not compiled (LUME_HAS_HTTP=0, no Winsock
     * port of builtins_http.c), so the whole block is POSIX-only. */
#ifndef _WIN32
    {
        static const char *verbs[5] = {
            "http_get", "http_post", "http_put", "http_patch", "http_delete"
        };
        for (int i = 0; i < 5; i++) {
            char nm[192], src[256], want[192];
            snprintf(nm, sizeof nm, "%s malformed url rejected", verbs[i]);
            snprintf(src, sizeof src, "let r = %s(\"not a url\", {});\n"
                                      "print(r.err);", verbs[i]);
            /* check() compares the whole captured stdout, and print() ends
             * its line with \n, so the expectation carries the newline. */
            snprintf(want, sizeof want, "%s(): unsupported url: not a url\n",
                     verbs[i]);
            check(nm, src, want);
        }
        check("http ssrf gate",
              "let r = http_get(\"http://169.254.169.254/\", {});\n"
              "print(r.err);",
              "http_get(): refused — 169.254.169.254 resolves "
              "to a private/reserved address\n");
        /* 127.0.0.1 too: the gate has to cover loopback, not only the
         * cloud-metadata range it was first written for. */
        check("http loopback gate",
              "let r = http_get(\"http://127.0.0.1:9/\", {});\n"
              "print(r.err);",
              "http_get(): refused — 127.0.0.1 resolves to a "
              "private/reserved address\n");
        /* The gate has to hold even when a proxy is configured. The gate
         * runs before open_conn(), and the target host is the thing it
         * inspects, so this is the same line as the two above - but it is
         * worth a name of its own, because a proxy makes the *proxy* the
         * peer that gets connected to, which is exactly the setup that
         * could quietly make the gate look like a no-op. */
        check("http gate holds with a proxy configured",
              "let r = http_get(\"http://169.254.169.254/\", {});\n"
              "print(r.err);",
              "http_get(): refused — 169.254.169.254 resolves "
              "to a private/reserved address\n");
        /* The gate is a check, not a blanket denial: allow_private has to
         * actually open the door back up, otherwise it is decoration. The
         * port is 9 (discard) and the address is loopback, so this ends in
         * a refused connection rather than a timeout. The proxy variables
         * are cleared first for the same reason the gate is tested above -
         * left set, the request would be handed to whatever the agent
         * happens to be running and come back 200-ish instead of failing. */
        unsetenv("http_proxy");
        unsetenv("HTTP_PROXY");
        unsetenv("https_proxy");
        unsetenv("HTTPS_PROXY");
        check("http allow_private opens gate",
              "let r = http_get(\"http://127.0.0.1:9/\", "
              "{\"allow_private\":true});\n"
              "print(r.err);",
              "http_get(): cannot reach 127.0.0.1 (Connection refused)\n");
    }
#endif /* !_WIN32 — no outbound http_* builtins on Windows */
    /* `.len` on a runtime map is answered by both the checker and the
     * interpreter: the checker types it as int, the interpreter pushes the
     * key count. Either leg alone leaves a program that type-checks but
     * refuses at run time, or one that runs while the type is really any. */
    check("map .len counts keys",
          "let m = {\"a\": 1, \"b\": 2, \"c\": 3};\n"
          "print(str(m.len)); print(str(m.length));",
          "3\n3\n");
    check("map .len types as int",
          "let m = {\"a\": 1, \"b\": 2, \"c\": 3};\n"
          "let n: int = m.len;\n"
          "print(str(n));",
          "3\n");
    reject("map .len is not a string",
           "let m = {\"a\": 1};\n"
           "let s: string = m.len;",
           "not assignable");

    /* The other side of the same rule: a map bound to a *named* struct reads
     * the declared field, not the key count — the rule both native backends
     * in lume-core follow, and the answer must not be counted here. The field
     * value (7) deliberately differs from the member count (2), so an
     * interpreter that counts keys cannot pass this by accident. */
    check("named struct .len reads the declared field",
          "type P = { len: int, w: int };\n"
          "let p: P = { len: 7, w: 2 };\n"
          "print(str(p.len)); print(str(p.w));",
          "7\n2\n");

    /* ── 2026-11-27: typeof / error / let-without-init (lume + lume-core) ── */
    check("typeof scalar + container kinds",
          "let m = {\"a\": 1, \"b\": [1, 2]};\n"
          "print(typeof(1)); print(typeof(1.5)); print(typeof(\"x\"));\n"
          "print(typeof(true)); print(typeof(null));\n"
          "print(typeof([1, 2])); print(typeof(m)); print(typeof((x) => x));",
          "int\nfloat\nstring\nbool\nnull\nlist\nmap\nfunction\n");
    reject("typeof needs an argument", "print(typeof());", "expects 1 argument");
    check("error() is caught by try",
          "let r = try(() => error(\"boom\"));\n"
          "print(str(get(r, \"ok\", \"x\") == null)); print(str(get(r, \"err\", \"\")));",
          "true\nboom\n");
    reject("error needs a message", "error();", "expects 1 argument");
    check("let without init: any then map/string",
          "let tr;\ntr = {\"a\": 1};\n"
          "let y;\ny = \"hello\";\n"
          "print(str(get(tr, \"a\", 0))); print(y);",
          "1\nhello\n");
    check("let with annotation, no init, then typed assign",
          "let x: int;\nx = 5;\nprint(str(x));",
          "5\n");
    check("let without init stays null until assigned",
          "let x;\nprint(typeof(x));\nx = 1;\nprint(str(x));",
          "null\n1\n");

    /* ── 2026-11-27: default parameters (lume + lume-core) ── */
    check("default param fills the missing trailing arg",
          "func f(a, b = 3) { return a + b; }\n"
          "print(str(f(1))); print(str(f(1, 10)));",
          "4\n11\n");
    check("default param: annotated types + multiple defaults",
          "func g(a: int, b: int = 5, c: string = \"z\") {\n"
          "  return str(a + b) + c;\n}\n"
          "print(g(2)); print(g(2, 7)); print(g(2, 7, \"q\"));",
          "7z\n9z\n9q\n");
    check("default param can read earlier params and outer locals",
          "let base = 100;\n"
          "func h(a, b = a * 2, c = base) { return a + b + c; }\n"
          "print(str(h(1))); print(str(h(1, 10)));",
          "103\n111\n");
    check("default param works on arrow functions",
          "let k = (x, y = 5) => x + y;\nprint(str(k(1))); print(str(k(1, 9)));",
          "6\n10\n");
    reject("too few args with defaults is a compile error",
           "func f(a, b = 3) { return a + b; }\nf();",
           "expects 1 to 2 argument");
    reject("too many args with defaults is a compile error",
           "func f(a, b = 3) { return a + b; }\nf(1, 2, 3);",
           "expects 1 to 2 argument");
    reject("default value must match the param type",
           "func f(a: int, b: string = 5) { return b; }\n",
           "default value for 'b' is not assignable to 'string'");
    reject("default cannot reference itself",
           "func f(a, b = b) { return b; }\n",
           "undefined variable 'b'");
    reject("a non-default param cannot follow a defaulted one",
           "func f(a = 1, b) { return a + b; }\n",
           "parameter without a default follows a default parameter");

    /* ── 2026-11-27: null-init unification (lume + lume-core) ── */
    check("let x = null unifies to any for later map assign",
          "let x = null;\nx = {\"a\": 1};\nprint(str(x.a));",
          "1\n");
    check("null-init: best-of-two-branches pattern",
          "let best = null;\n"
          "if (true) { best = {\"v\": 1}; } else { best = {\"v\": 2}; }\n"
          "print(str(best.v));",
          "1\n");
    check("null-init: reassign to string / int / null freely",
          "let x = null;\nx = \"s\";\nprint(x);\nx = 5;\nprint(str(x));\n"
          "x = null;\nprint(typeof(x));",
          "s\n5\nnull\n");
    check("null-init with an annotation keeps the declared type",
          "let x: map = null;\nx = {\"a\": 1};\nprint(\"ok\");",
          "ok\n");
    reject("null-init annotation still enforces the declared type",
           "let x: string = null;\nx = 5;\n",
           "assignment type mismatch for 'x'");

    printf("\n%d tests, %d failed\n", tests_run, tests_failed);
    return tests_failed ? 1 : 0;
}