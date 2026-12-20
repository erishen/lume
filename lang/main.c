#include "lume.h"
#include "builtins_internal.h" /* list_push: vm.argv seeding */
#include "arena.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/event.h>
#endif

/* setenv() is POSIX-only.  mingw-w64's UCRT headers do not declare it, and
 * current GCC treats the implicit declaration as a hard error even without
 * -Werror (host Windows CI run 45188939446: `lang/main.c:428 implicit
 * declaration of function 'setenv'`).  _putenv_s is the CRT equivalent; keep
 * setenv's overwrite semantics: 0 leaves an existing value alone, 1 replaces. */
static void lume_setenv(const char *key, const char *val, int overwrite) {
#ifdef _WIN32
    if (overwrite || getenv(key) == NULL) _putenv_s(key, val);
#else
    setenv(key, val, overwrite);
#endif
}

/* Lume entry point: parse + type check + interpret a script, then hand the
 * process over to agenthttpd_run() when the script calls run().
 *
 * Host build: no native backends here. The --compile family and the
 * backend/codegen include set belong to the standalone lume-core build; this
 * tree links agent-httpd instead and ships no backend*.c at all, so the CLI
 * surface below stops at check/dump/watch/run. */

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [--check|--dump|--watch] [--no-fs] [--no-net] <script.lume>\n"
            "  --check   parse + type check (no side effects)\n"
"  --no-fs   runtime filesystem lock: read_file/write_file/files/\n"
"            mkdir/unlink/rename/lock_file fail at runtime instead of touching\n"
"            the disk (also settable as LUME_NO_FS=1)\n"
"  --no-net runtime network lock: http_get() fails instead of\n"
"            opening a socket (also settable as LUME_NO_NET=1)\n"
"  --version print version and exit\n"
"  --dump    parse and dump the AST, then exit\n"
            "\n"
            "  --watch   dev hot reload: validate + restart the child on\n"
            "            every edit of <script.lume> (SIGUSR1 = force reload);\n"
            "            invalid edits keep the old process running\n"
            "\n"
            "  --stdio   speak the stdio transport instead of listening: one\n"
            "            JSON request per line on stdin, SSE frames on stdout;\n"
            "            no port is bound\n"
            "\n"
            "The script is Lume source: type/struct declarations, server {},\n"
            "route/tool declarations plus expressions with static type\n"
            "checking; run() starts the embedded agent-httpd server\n"
            "(libagenthttpd.a).\n",
            prog);
}

static char *read_file(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)n + 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n && n != 0) { fclose(f); free(buf); return NULL; }
    buf[n] = '\0';
    fclose(f);
    if (len_out) *len_out = (size_t)n;
    return buf;
}

/* ---------- --watch: dev hot reload ------------------------------------
 *
 * The serving process cannot swap its VM in place: routes/tools are
 * registered into two pre-fork tables (agent-httpd g_routes + VM routes[])
 * and `g_framework_started` seals registration once run() begins. So hot
 * reload works at process level instead:
 *
 *   parent (watcher)                 child (serving process)
 *   ┌────────────────────┐           ┌──────────────────────┐
 *   │ kqueue(VNODE)/poll │  edit     │ bin/lume <script>    │
 *   │ self-pipe (SIGUSR1)│ ───────►  │  parse+typecheck+run │
 *   │ validate new edit  │           │  agenthttpd_run      │
 *   │ SIGTERM child      │◄───────── │  (graceful shutdown) │
 *   │ fork+exec new child│  ~350ms   └──────────────────────┘
 *   └────────────────────┘  debounce
 *
 * Invalid edits are reported and the old child keeps serving; a valid edit
 * restarts the child (port is freed by the child's graceful shutdown
 * before the next child binds). SIGUSR1 forces the same restart path. */

#ifndef _WIN32   /* --watch needs fork/exec/kqueue, unavailable on Windows */

#define WATCH_POLL_MS       500
#define WATCH_DEBOUNCE_MS   350
#define WATCH_STOP_GRACE_MS 3000

static volatile sig_atomic_t g_watch_quit = 0;
static volatile sig_atomic_t g_watch_usr1 = 0;
static int g_watch_pipe[2] = {-1, -1};

static void watch_signal(int sig) {
    if (sig == SIGUSR1) g_watch_usr1 = 1;
    else g_watch_quit = 1;
    if (g_watch_pipe[1] >= 0) {
        ssize_t w = write(g_watch_pipe[1], "x", 1);
        (void)w;
    }
}

/* Hand a finished VM's whole object graph back. Order is deliberate:
 *   loader_free()  drops the modules; arena_reset() clears the parse arena
 *                  (the AST), which is what ObjFunc/ObjNative bodies point
 *                  into;
 *   vm_free()      empties the GC heap and the strdup'd route records;
 *   type_release_all() sweeps the Type graph shared by the AST, the checker
 *                  scopes and the module export tables.
 * Exposed as one function so no exit path can forget a step. */
static void vm_teardown(VM *vm) {
    loader_free(vm);
    vm_free(vm);
    type_release_all();
}

/* parse + type check without running; err[] gets the first failure. Goes
 * through the module loader so scripts with `import` validate correctly
 * (dependencies type-checked, cycle detection active). Each validation is
 * now released — see vm_teardown. */
static bool watch_validate(const char *script, char *err, size_t errsz) {
    VM vm;
    vm_init(&vm);
    bridge_init(&vm);
    bool ok = loader_run(&vm, script, true, err, errsz) == 0;
    vm_teardown(&vm);
    return ok;
}

static void file_sig(const char *path, struct timespec *mtime, long long *size) {
    struct stat st;
    if (stat(path, &st) != 0) { mtime->tv_sec = -1; *size = -1; return; }
#ifdef __APPLE__
    *mtime = st.st_mtimespec;
#else
    mtime->tv_sec = st.st_mtim.tv_sec;
    mtime->tv_nsec = st.st_mtim.tv_nsec;
#endif
    *size = (long long)st.st_size;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* SIGTERM, wait up to WATCH_STOP_GRACE_MS, escalate to SIGKILL. */
static void stop_child(pid_t child) {
    if (child <= 0) return;
    kill(child, SIGTERM);
    int status = 0;
    long long deadline = now_ms() + WATCH_STOP_GRACE_MS;
    for (;;) {
        pid_t r = waitpid(child, &status, WNOHANG);
        if (r == child) return;
        if (now_ms() >= deadline) break;
        usleep(50 * 1000);
    }
    kill(child, SIGKILL);
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) { }
}

static pid_t start_child(const char *argv0, const char *script) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) { perror("[watch] fork"); return -1; }
    if (pid == 0) {
        /* child: fresh address space via exec; watcher fds must not leak */
        if (g_watch_pipe[0] >= 0) close(g_watch_pipe[0]);
        if (g_watch_pipe[1] >= 0) close(g_watch_pipe[1]);
        execl(argv0, argv0, script, (char *)NULL);
        fprintf(stderr, "[watch] exec %s failed: %s\n", argv0, strerror(errno));
        _exit(127);
    }
    printf("[watch] server child pid=%d (script=%s)\n", pid, script);
    fflush(stdout);
    return pid;
}

static int run_watch(const char *argv0, const char *script) {
    struct timespec sigmask_mtime;
    long long sigsize = -1;
    file_sig(script, &sigmask_mtime, &sigsize);
    if (sigsize < 0) {
        fprintf(stderr, "lume: cannot read %s\n", script);
        return 1;
    }

    char err[512] = {0};
    if (!watch_validate(script, err, sizeof(err))) {
        fprintf(stderr, "lume: %s\n", err);
        return 1;
    }

    if (pipe(g_watch_pipe) != 0) { perror("[watch] pipe"); return 1; }
    fcntl(g_watch_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(g_watch_pipe[1], F_SETFL, O_NONBLOCK);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = watch_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int kq = -1, watch_fd = -1;
#if defined(__APPLE__)
    kq = kqueue();
    if (kq >= 0) {
        struct kevent ev;
        EV_SET(&ev, (uintptr_t)g_watch_pipe[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
        kevent(kq, &ev, 1, NULL, 0, NULL);
        watch_fd = open(script, O_RDONLY | O_EVTONLY);
        if (watch_fd >= 0) {
            EV_SET(&ev, (uintptr_t)watch_fd, EVFILT_VNODE,
                   EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_DELETE | NOTE_RENAME |
                                     NOTE_EXTEND | NOTE_ATTRIB,
                   0, NULL);
            kevent(kq, &ev, 1, NULL, 0, NULL);
        }
    }
#endif

    printf("[watch] watching %s (SIGUSR1 = force reload, Ctrl+C = stop)\n",
           script);
    fflush(stdout);

    pid_t child = start_child(argv0, script);
    long long last_change = now_ms();
    long long last_restart = 0;
    long long last_msg = 0;
    int pending = 0;

    while (!g_watch_quit) {
        /* 1) file content changed? (ground truth: stat, not just events —
         *    editors rename/replace the inode under us) */
        struct timespec mt;
        long long sz;
        file_sig(script, &mt, &sz);
        if (sz >= 0 && (mt.tv_sec != sigmask_mtime.tv_sec ||
                        mt.tv_nsec != sigmask_mtime.tv_nsec || sz != sigsize)) {
            sigmask_mtime = mt;
            sigsize = sz;
            last_change = now_ms();
            pending = 1;
        }

        /* 2) act on a pending change / SIGUSR1 (debounced) */
        long long now = now_ms();
        if ((pending || g_watch_usr1) && now - last_change >= WATCH_DEBOUNCE_MS &&
            now - last_restart >= WATCH_DEBOUNCE_MS) {
            g_watch_usr1 = 0;
            pending = 0;
            last_change = now;
            if (!watch_validate(script, err, sizeof(err))) {
                if (now - last_msg > 2000) {
                    fprintf(stderr,
                            "[watch] invalid edit, old server keeps running:\n"
                            "  %s\n", err);
                    last_msg = now;
                }
            } else {
                stop_child(child);
                last_restart = now_ms();
                child = start_child(argv0, script);
            }
        }

        /* 3) reap an unexpectedly dead child (crash / run() failure) */
        if (child > 0) {
            int status = 0;
            pid_t r = waitpid(child, &status, WNOHANG);
            if (r == child) {
                if (!g_watch_quit && now - last_msg > 1000) {
                    fprintf(stderr,
                            "[watch] child pid=%d exited (status %d); waiting "
                            "for next edit or SIGUSR1\n",
                            (int)child, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
                    last_msg = now;
                }
                child = 0;
            }
        }

        /* 4) sleep until the next event / file touch / poll tick */
#if defined(__APPLE__)
        if (kq >= 0) {
            struct kevent ev;
            struct timespec to = {0, WATCH_POLL_MS * 1000000L};
            int n = kevent(kq, NULL, 0, &ev, 1, &to);
            if (n > 0 && ev.filter == EVFILT_READ) {
                char drain[16];
                while (read(g_watch_pipe[0], drain, sizeof(drain)) > 0) { }
            } else if (n > 0 && ev.filter == EVFILT_VNODE) {
                /* re-arm on the (possibly replaced) file so NOTE_* keeps firing */
                close(watch_fd);
                watch_fd = open(script, O_RDONLY | O_EVTONLY);
                if (watch_fd >= 0) {
                    struct kevent reg;
                    EV_SET(&reg, (uintptr_t)watch_fd, EVFILT_VNODE,
                           EV_ADD | EV_CLEAR,
                           NOTE_WRITE | NOTE_DELETE | NOTE_RENAME | NOTE_EXTEND |
                           NOTE_ATTRIB,
                           0, NULL);
                    kevent(kq, &reg, 1, NULL, 0, NULL);
                }
            }
        } else {
            usleep(WATCH_POLL_MS * 1000);
        }
#else
        usleep(WATCH_POLL_MS * 1000);
#endif
    }

    printf("[watch] stopping child pid=%d\n", (int)child);
    fflush(stdout);
    stop_child(child);
    if (watch_fd >= 0) close(watch_fd);
    if (kq >= 0) close(kq);
    close(g_watch_pipe[0]);
    close(g_watch_pipe[1]);
    return 0;
}

#endif /* _WIN32 guard around --watch */

#ifdef _WIN32
/* Windows has no fork/exec/kqueue, so --watch is compiled out; but the
 * normal run/check/compile paths still tear the VM down here. */
static void vm_teardown(VM *vm) {
    loader_free(vm);
    vm_free(vm);
    type_release_all();
}
#endif

/* lume_load_dotenv: 启动时把 .env 里的 KEY=VALUE 补进进程环境（setenv 不
 * 覆盖已存在的环境变量——进程 env 优先，.env 只补缺），供 env() 读到 .env
 * 配置。让隐私配置（访客统计 PIN / 排除 IP / 保留期、API 密钥等）集中到
 * .env（gitignored），而不是散落在 run_args / 部署参数里。
 *
 * 路径: $LUME_ENV_FILE 显式指定；否则 <脚本所在目录>/.env；脚本无目录成分
 * 时退回 CWD 的 ./.env。LUME_NO_ENV=1/off/false 之外的任意值显式关闭。
 * 缺失/读失败/解析错误全部静默——没有 .env 是常态，不算错误。 */
static void lume_load_dotenv(const char *script) {
    const char *no_env = getenv("LUME_NO_ENV");
    if (no_env && no_env[0] && strcmp(no_env, "0") != 0 &&
        strcmp(no_env, "off") != 0 && strcmp(no_env, "false") != 0) {
        return;
    }
    char path[4096];
    const char *env_file = getenv("LUME_ENV_FILE");
    if (env_file && env_file[0]) {
        if (strlen(env_file) >= sizeof(path)) return;
        snprintf(path, sizeof(path), "%s", env_file);
    } else {
        const char *slash = strrchr(script, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - script);
            if (dlen == 0) {
                snprintf(path, sizeof(path), ".env");
            } else {
                if (dlen + 6 >= sizeof(path)) return;
                memcpy(path, script, dlen);
                path[dlen] = '/';
                path[dlen + 1] = '\0';
                strncat(path, ".env", sizeof(path) - strlen(path) - 1);
            }
        } else {
            snprintf(path, sizeof(path), ".env");
        }
    }
    size_t len = 0;
    char *buf = read_file(path, &len);
    if (!buf) return;

    char *p = buf;
    char *end = buf + len;
    while (p < end) {
        char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        char *q = p;
        size_t m = n;
        if (m > 0 && q[m - 1] == '\r') m--;              /* 剥 CRLF */
        while (m > 0 && (*q == ' ' || *q == '\t')) { q++; m--; }
        if (m > 0 && *q == '#') goto next_line;          /* 注释 */
        if (m >= 7 && memcmp(q, "export ", 7) == 0) {    /* export KEY=VALUE */
            q += 7; m -= 7;
            while (m > 0 && (*q == ' ' || *q == '\t')) { q++; m--; }
        }
        char *eq = memchr(q, '=', m);
        if (!eq) goto next_line;                          /* 无 = 跳过 */
        size_t kraw = (size_t)(eq - q);
        size_t klen = kraw;
        while (klen > 0 && (q[klen - 1] == ' ' || q[klen - 1] == '\t')) klen--;
        if (klen == 0) goto next_line;
        char *v = eq + 1;
        size_t vlen = m - kraw - 1;
        while (vlen > 0 && (*v == ' ' || *v == '\t')) { v++; vlen--; }
        /* 行内注释: 未引号包裹时遇 ' #' 截断（引号内的 # 保留，如 "a # b"）。 */
        bool quoted = vlen >= 2 &&
            ((v[0] == '"' && v[vlen - 1] == '"') ||
             (v[0] == '\'' && v[vlen - 1] == '\''));
        if (!quoted) {
            for (size_t i = 1; i < vlen; i++) {
                if (v[i] == '#' && (v[i - 1] == ' ' || v[i - 1] == '\t')) {
                    vlen = i;
                    break;
                }
            }
        }
        while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) vlen--;
        if (vlen >= 2 &&
            ((v[0] == '"' && v[vlen - 1] == '"') ||
             (v[0] == '\'' && v[vlen - 1] == '\''))) { v++; vlen -= 2; }
        if (klen >= 256 || vlen >= 4096) goto next_line;
        char key[256], val[4096];
        memcpy(key, q, klen); key[klen] = '\0';
        memcpy(val, v, vlen); val[vlen] = '\0';
        lume_setenv(key, val, 0);   /* 不覆盖已有环境变量 */
    next_line:
        if (!nl) break;
        p = nl + 1;
    }
    free(buf);
}

/* P20-3: --check lint for "defines service entrypoints but never calls run()".
 * Check mode stops after load+typecheck (loader_run returns before exec), so
 * vm.run_called / route_count are still zero — this has to be a static scan of
 * the entry module's top level. Only the top level and only the entry module:
 * imported library files legitimately declare routes/tools without a run(),
 * and a run() buried in a helper function is not a top-level entrypoint. */
static void check_missing_run(VM *vm) {
    Module *entry = (vm->modules && vm->module_count) ? vm->modules[0] : NULL;
    if (!entry || !entry->prog) return;

    bool has_entry = false;   /* route/server/tool/verbs declaration */
    bool has_run = false;     /* top-level run() call */
    Node **stmts = entry->prog->as.program.stmts;
    int n = entry->prog->as.program.count;
    for (int i = 0; i < n; i++) {
        Node *s = stmts[i];
        if (!s) continue;
        if (s->type == N_ROUTE || s->type == N_SERVER ||
            s->type == N_TOOL  || s->type == N_VERBS) {
            has_entry = true;
            continue;
        }
        if (s->type != N_EXPR_STMT) continue;
        Node *e = s->as.expr_stmt.expr;
        if (e && e->type == N_CALL && e->as.call.callee &&
            e->as.call.callee->type == N_VAR) {
            const char *nm = e->as.call.callee->as.var.name;
            if (nm && strcmp(nm, "run") == 0) { has_run = true; break; }
        }
    }
    if (has_entry && !has_run)
        fprintf(stderr,
                "lume: warning: script declares route/server/tool but never "
                "calls run() at top level; the service will not start\n");
}

int main(int argc, char **argv) {
    bool do_check = false;
    bool do_dump = false;
    bool do_watch = false;
    const char *script = NULL;
    /* Script trailing CLI arguments (everything after the first non-flag
     * argument); seeded into vm.argv so scripts can read them via argv(). */
    const char *cli_args[64];
    int cli_argc = 0;
    bool no_fs = false;
    bool no_net = false;
    bool do_stdio = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) do_check = true;
        else if (strcmp(argv[i], "--no-fs") == 0) no_fs = true;
        else if (strcmp(argv[i], "--no-net") == 0) no_net = true;
        else if (strcmp(argv[i], "--dump") == 0) do_dump = true;
        else if (strcmp(argv[i], "--watch") == 0) do_watch = true;
        else if (strcmp(argv[i], "--stdio") == 0) do_stdio = true;
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        }
        else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
            printf("lume %s\n", LUME_VERSION);
            return 0;
        }
        else if (argv[i][0] != '-') {
            if (!script) script = argv[i];      /* first non-flag arg = script */
            else if (cli_argc < 64) cli_args[cli_argc++] = argv[i];
        }
        else { usage(argv[0]); return 2; }
    }
    if (!script) { usage(argv[0]); return 2; }

    /* --stdio: the host speaks the stdin/stdout protocol instead of
     * listening on a TCP port (agent-httpd src/http/stdio_serve.h). It is
     * handed down through the environment so the language and every .lume
     * script stay unchanged — the transport is a host-level concern. */
    if (do_stdio) lume_setenv("AGENTHTTPD_STDIO", "1", 1);

    /* 启动时加载 .env（$LUME_ENV_FILE 或 <脚本目录>/.env）：把 KEY=VALUE 补进
     * 进程环境供 env() 读——隐私配置（访客统计 PIN / 排除 IP / 保留期、API
     * 密钥等）集中到 .env，而不是散落在 run_args / 部署参数。 */
    lume_load_dotenv(script);

    /* LUME_NO_FS is the same switch as --no-fs, so a supervisor can lock the
     * language down without rewriting the argv it execs. Anything but the
     * documented "off" spellings counts as on, which errs towards locking. */
    const char *no_fs_env = getenv("LUME_NO_FS");
    /* An empty value counts as unset: `LUME_NO_FS=` is far more likely to come
     * from a stray export than to mean "lock it down". */
    if (no_fs_env && no_fs_env[0] && strcmp(no_fs_env, "0") != 0 &&
        strcmp(no_fs_env, "off") != 0 && strcmp(no_fs_env, "false") != 0) {
        no_fs = true;
    }

    /* Same env spelling as --no-net (see LUME_NO_FS above for the rationale:
     * a supervisor locks the language down without rewriting argv). */
    const char *no_net_env = getenv("LUME_NO_NET");
    if (no_net_env && no_net_env[0] && strcmp(no_net_env, "0") != 0 &&
        strcmp(no_net_env, "off") != 0 && strcmp(no_net_env, "false") != 0) {
        no_net = true;
    }

    /* LUME_FS_ROOT allowlist (hand-merged from core P3 2026-11-04): OFF by
     * default so the HTTP host keeps its existing file access unchanged.
     * When set, the path-taking builtins are confined to realpath-checked
     * descendants of this directory; LUME_FS_RO=1 adds read-only. An
     * unresolvable root is a hard error - silently falling back to
     * unfiltered access would be the opposite of the point. */
    const char *fs_root = NULL;
    char *fs_root_real = NULL;
    bool fs_readonly = false;
    const char *fs_root_env = getenv("LUME_FS_ROOT");
    if (fs_root_env && fs_root_env[0]) {
        fs_root = fs_root_env;
        fs_root_real = lume_realpath(fs_root_env);
        /* Windows _fullpath() normalizes a path that does not exist, unlike
         * POSIX realpath() which fails. Without this check a typo in
         * LUME_FS_ROOT would be accepted as a root no real file can satisfy. */
        struct stat root_st;
        if (!fs_root_real || stat(fs_root_real, &root_st) != 0 ||
            !S_ISDIR(root_st.st_mode)) {
            fprintf(stderr, "lume: LUME_FS_ROOT=%s does not resolve to a directory\n",
                    fs_root_env);
            free(fs_root_real);
            return 2;
        }
    }
    const char *fs_ro_env = getenv("LUME_FS_RO");
    if (fs_ro_env && fs_ro_env[0] && strcmp(fs_ro_env, "0") != 0 &&
        strcmp(fs_ro_env, "off") != 0 && strcmp(fs_ro_env, "false") != 0) {
        fs_readonly = true;
    }

#ifndef _WIN32
    if (do_watch) return run_watch(argv[0], script);
#else
    if (do_watch) {
        fprintf(stderr, "lume: --watch is not supported on Windows\n");
        return 2;
    }
#endif

    if (do_dump) {
        /* single-file AST dump (imports are resolved by the loader, which is
         * not needed to inspect one file's tree) */
        size_t len = 0;
        char *source = read_file(script, &len);
        if (!source) {
            fprintf(stderr, "lume: cannot read %s\n", script);
            return 1;
        }
        char derr[512] = {0};
        Node *prog = parse_program(source, derr, sizeof(derr));
        if (!prog) {
            fprintf(stderr, "lume: %s\n", derr[0] ? derr : "parse error");
            free(source);
            return 1;
        }
        node_print(prog, 0);
        arena_reset();          /* the dump is the parser's only consumer */
        free(source);
        type_release_all();     /* the parser builds Type nodes of its own */
        return 0;
    }

    VM vm;
    vm_init(&vm);
    vm.no_fs = no_fs;
    vm.no_net = no_net;
    vm.fs_root = fs_root;
    vm.fs_root_real = fs_root_real;
    vm.fs_readonly = fs_readonly;
    bridge_init(&vm);

    /* Seed argv() with the script's trailing CLI arguments (after the script
     * name). Rooted on the VM stack while filling, then reachable via the
     * vm.argv field (marked by gc_collect). */
    if (cli_argc > 0) {
        vm.argv = AS_OBJ(make_list(&vm));
        vm_push(&vm, val_obj(vm.argv));
        for (int i = 0; i < cli_argc; i++)
            list_push(&vm, vm.argv, make_string_cstr(&vm, cli_args[i]));
        vm_pop(&vm);
    }

    /* Embedded modules that must register before the entry script: today just
     * the visitor stats behind LUME_VISITS=1 (builtin_visits.c). The callback
     * is a no-op when the switch is off, and loader_run skips it in --check. */
    loader_set_pre_entry(lume_builtin_visits_pre_entry);

    /* Multi-file import/export: the loader parses + type-checks the entry
     * script and every module it imports (dependencies first), then executes
     * module top levels in dependency order, the entry's last (entry env ==
     * vm->globals, so builtins and route/tool registrations keep working). */
    char err[512] = {0};
    if (loader_run(&vm, script, do_check, err, sizeof(err)) != 0) {
        fprintf(stderr, "lume: %s\n", err[0] ? err : "load error");
        vm_teardown(&vm);
        return 1;
    }

    if (do_check) {
        check_missing_run(&vm);
        printf("parse OK (%s)\n", script);
        vm_teardown(&vm);
        return 0;
    }

    if (vm.error) {
        fprintf(stderr, "lume: %s\n", vm.error_msg);
        vm_teardown(&vm);
        return 1;
    }

    /* run() hands the process to agent-httpd (agenthttpd_run blocks inside the
     * interpreter until the server shuts down). A script that never calls it
     * is a pure language program (compute + print) — that is fine, just not
     * a server. The run() exit is deliberately absent from the sweep list:
     * once run() is up the server is still serving routes that point into
     * the AST, and the Type graph has to stay reachable for as long as it is. */
    if (!vm.run_called) {
        int status = vm.main_status;   /* a top-level main() is the exit status */
        vm_teardown(&vm);
        return status;
    }
    return 0;
}