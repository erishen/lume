# Time-series storage — decision (2026-12-13)

**Status: decided — no TSDB backend, no client library, no new builtin.** The
filed gap in `TODO.md` ("2026-11-22 — time-series storage") is closed by this
document. Sampled numerics stay in relational tables; a real TSDB stays an
external service the app talks to, never something the framework links.

## 1. What was actually open

The relational side of the stack is covered: DSL builtins are SQLite-only
(`builtins_sql.c`), the server's `db_layer.c` has a SQLite default plus
optional libpq / libmysqlclient backends (`WITH_PG=1` / `WITH_MYSQL=1`, cap-8
pools, live `ubuntu-db` CI). What had no first-class answer is high-frequency
sampled numerics — timestamp, tag, value at sub-second to few-second cadence:
range scans and downsampling are awkward on a table built for rows-as-records,
and one statement per sample looked write-amplifying.

The question on the table was whether to add a `db_layer` backend for
InfluxDB / TDengine / TimescaleDB.

## 2. The decision

**Nothing is added.** Three facts decide it:

1. **The strongest option needs no code.** TimescaleDB is a PostgreSQL
   extension. `db_layer.c` already reaches it through the existing libpq
   backend: hypertables, `time_bucket()`, continuous aggregates and retention
   policies all run server-side. A "TimescaleDB backend" would be the PG
   backend plus a `CREATE EXTENSION`, which is a deployment step, not a
   shipped capability.
2. **The other two are HTTP-first anyway.** InfluxDB (line protocol) and
   TDengine both expose an HTTP write/query API. An app can post to them with
   the primitives that already exist; what a *client library* would add is a
   dependency, not a capability.
3. **Linked clients are the worst dependency per byte of value.** Every
   backend compiled into a shipped service spends part of the ~12 MB image
   budget (today's `bin/agent-httpd` is 287 KB, `bin/lume` 597 KB dynamic) and
   adds CVE surface we would have to track on the vendor's cadence instead of
   ours.

So the shape is: **SQLite (default) or PostgreSQL/TimescaleDB (existing
backend) for storage; an HTTP client at the app layer for anything else.**

## 3. The write amplification was per-statement, not per-row

The "write-amplifying" worry was real but mis-attributed: it is not SQLite's
storage model, it is one commit per sample. The DSL cannot tune its way out —
`sql_write` rejects `PRAGMA`, so `journal_mode=WAL` and `synchronous=NORMAL`
are unreachable, and batching in the statement is the only lever. It is enough.
Measured on an M3 / APFS, SQLite default journal mode, driven through the DSL:

| Shape | Rows | Wall | Rate |
|---|---|---|---|
| one `INSERT` per sample | 2,000 | 1.77 s (sys 0.80 s) | ~1,130 rows/s |
| 40 statements × 50 rows (`VALUES (?,?,?),(?,?,?),…`) | 2,000 | 0.07 s | ~28,600 rows/s |
| 1,000 statements × 100 rows | 100,000 | 3.06 s | ~32,700 rows/s |
| 10,000 statements × 100 rows | 1,000,000 | 47.0 s | ~21,000 rows/s |

`sys` collapsing from 0.80 s to 0.02 s at equal row count is the fsync count,
which is the whole story: ~25× fewer commits, ~25× the throughput.

The read side at 1M rows / 7 series (`.timer on` inside `sqlite3`, so this is
query time and not process startup):

| Query | no index | index `(sym, ts)` |
|---|---|---|
| 60 s-bucket rollup over the whole table | 4.85 s | 5.21 s |
| 60 s window, one series | 136 ms | 2 ms |
| latest 100 points, one series | 265 ms | <1 ms |

That table is the useful part: the index is worth ~70×/~250× on the two
dashboard-shaped reads and worth **nothing** on a whole-window rollup, which
is scan-bound at ~5 µs/row. Downsampling therefore has to be **materialized
incrementally** (a `samples_1m` table), not recomputed over the retention
window on every request.

## 4. The recipe this decision implies

Writing — one statement per batch, never per sample (`$DB` must already
exist: `sql_write` opens `SQLITE_OPEN_READWRITE` and never creates a file):

```lume
let ph = ""; let vals = [];
let k = 0;
while (k < 100) {
  if (k > 0) { ph = ph + ","; }
  ph = ph + "(?,?,?)";
  vals = push(vals, ts + k); vals = push(vals, 1); vals = push(vals, 1.5);
  k = k + 1;
}
sql_write(db, "insert into samples values " + ph, vals);
```

Reading — point-shaped reads go through the index, window rollups read the
rollup table:

```sql
create index if not exists samples_sym_ts on samples (sym, ts);      -- provisioning
create table if not exists samples_1m (sym text, bucket integer, n integer,
                                       avg_v real, max_v real, primary key (sym, bucket));
```

Two constraints the guard imposes, and both are fine: `sql_write` accepts only
`INSERT` / `UPDATE` / `DELETE` / `CREATE TABLE`, so **the index belongs to the
project's init script** (`CREATE INDEX` is rejected: "only CREATE TABLE DDL is
allowed (new tables only)"), and nothing at the DSL layer can change journal
mode. Retention is external cron plus a one-shot CLI — the same conclusion
agent-httpd reached on 2026-12-07 for application data ("Retention cleanup has a
pattern but no generic hook"); the framework gets no background writer.

If the ingest volume outgrows this, the next step is PostgreSQL/TimescaleDB
through `WITH_PG=1`, where `time_bucket`, continuous aggregates and retention
policies replace all of the above with zero application code.

## 5. When to revisit

Reopen only on evidence, and start from the cheapest rung:

- sustained ingest beyond ~10k samples/s per instance (batched SQLite measured
  21–33k/s on a laptop; server hardware has more headroom), or
- downsampling that no longer fits a per-request budget even when reading a
  materialized rollup (the 1M-row scan baseline above is the point of
  comparison), or
- multi-node ingest, where the answer is TimescaleDB through the PG backend.

Cross-refs: `TODO.md` (2026-11-22 section, now closed) and agent-httpd
`TODO.md` "Retention cleanup has a pattern but no generic hook" (the 2026-12-07
decision: external cron + one-shot CLI, no background writer).