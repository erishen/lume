#ifndef LUME_BUILTINS_H
#define LUME_BUILTINS_H

#include "lume.h"

/* Function-pointer shape of a native builtin implementation. */
typedef void (*Native2)(VM *, int, Value *, Value *);

/* Shared helper (builtins.c): run a native implementation and return its
 * output value. Used by the b_* wrappers and by the vdom trio (vdom.c). */
Value vm_native(VM *vm, int argc, Value *args, Native2 impl);

/* The b_* wrappers registered by bridge_seed_builtins() in interp.c.
 * Implementations live in builtins.c (general builtins) and vdom.c
 * (el / render / html). */
Value b_run(VM *vm, int argc, Value *args);
Value b_print(VM *vm, int argc, Value *args);
Value b_str(VM *vm, int argc, Value *args);
Value b_int(VM *vm, int argc, Value *args);
Value b_float(VM *vm, int argc, Value *args);
Value b_bool(VM *vm, int argc, Value *args);
Value b_string(VM *vm, int argc, Value *args);
Value b_replace(VM *vm, int argc, Value *args);
Value b_upper(VM *vm, int argc, Value *args);
Value b_lower(VM *vm, int argc, Value *args);
Value b_capitalize(VM *vm, int argc, Value *args);
Value b_trim(VM *vm, int argc, Value *args);
Value b_contains(VM *vm, int argc, Value *args);
Value b_split(VM *vm, int argc, Value *args);
Value b_join(VM *vm, int argc, Value *args);
Value b_substr(VM *vm, int argc, Value *args);
Value b_len_chars(VM *vm, int argc, Value *args);
Value b_substr_chars(VM *vm, int argc, Value *args);
Value b_url_encode(VM *vm, int argc, Value *args);
/* fmt_cents: integer cents -> fixed-decimal string (P20-1, 2026-12-05). */
Value b_fmt_cents(VM *vm, int argc, Value *args);
Value b_crypt_sha512(VM *vm, int argc, Value *args);
/* Hash builtins (builtins_crypt.c; SHA-256 vendored in compat/sha256/). */
Value b_sha256(VM *vm, int argc, Value *args);
Value b_hmac_sha256(VM *vm, int argc, Value *args);
Value b_hex_decode(VM *vm, int argc, Value *args);
/* num_str(x) — full-precision round-trip number formatting (2026-12-03). */
Value b_num_str(VM *vm, int argc, Value *args);
/* Base64 (builtins_crypt.c; RFC 4648, 2026-10-16, PayPal OAuth2 Basic). */
Value b_base64_encode(VM *vm, int argc, Value *args);
Value b_base64_decode(VM *vm, int argc, Value *args);
/* Ed25519 (builtins_crypt.c; RFC 8032 vendored in compat/ed25519/, 2026-10-31).
 * hex in/out: 私钥 32B / 公钥 32B / 签名 64B。 */
Value b_ed25519_pubkey(VM *vm, int argc, Value *args);
Value b_ed25519_sign(VM *vm, int argc, Value *args);
Value b_ed25519_verify(VM *vm, int argc, Value *args);
Value b_ed25519_keypair(VM *vm, int argc, Value *args);
/* crypt_verify / const_time_eq (P3 2026-11-04, mirrored from lume-core;
 * host-owned interp.c/typecheck.c registered by hand after the copy). */
Value b_crypt_verify(VM *vm, int argc, Value *args);
Value b_const_time_eq(VM *vm, int argc, Value *args);
Value b_len(VM *vm, int argc, Value *args);
Value b_keys(VM *vm, int argc, Value *args);
Value b_get(VM *vm, int argc, Value *args);
Value b_range(VM *vm, int argc, Value *args);
Value b_map(VM *vm, int argc, Value *args);
Value b_filter(VM *vm, int argc, Value *args);
Value b_reduce(VM *vm, int argc, Value *args);
/* Host-only builtins: sql_* drives agent-httpd's db layer (lang/builtins_sql.c). */
Value b_sql_query(VM *vm, int argc, Value *args);
Value b_sql_write(VM *vm, int argc, Value *args);
Value b_json(VM *vm, int argc, Value *args);
Value b_stringify(VM *vm, int argc, Value *args);
Value b_typeof(VM *vm, int argc, Value *args);
Value b_error(VM *vm, int argc, Value *args);
Value b_now(VM *vm, int argc, Value *args);
Value b_env(VM *vm, int argc, Value *args);
Value b_vm_stats(VM *vm, int argc, Value *args);
Value b_argv(VM *vm, int argc, Value *args);
Value b_files(VM *vm, int argc, Value *args);
Value b_read_file(VM *vm, int argc, Value *args);
Value b_read_stdin(VM *vm, int argc, Value *args);
Value b_write_file(VM *vm, int argc, Value *args);
Value b_mkdir(VM *vm, int argc, Value *args);
Value b_unlink(VM *vm, int argc, Value *args);
Value b_rename(VM *vm, int argc, Value *args);
Value b_lock_file(VM *vm, int argc, Value *args);
Value b_unlock_file(VM *vm, int argc, Value *args);
Value b_strftime(VM *vm, int argc, Value *args);
Value b_put(VM *vm, int argc, Value *args);
Value b_push(VM *vm, int argc, Value *args);
Value b_try(VM *vm, int argc, Value *args);
Value b_sort(VM *vm, int argc, Value *args);
Value b_str_match(VM *vm, int argc, Value *args);
/* multipart(body, content_type) -> [{name, filename, type, body}] (2026-11-09, P13) */
Value b_multipart(VM *vm, int argc, Value *args);
Value b_tools(VM *vm, int argc, Value *args);
Value b_skills(VM *vm, int argc, Value *args);
Value b_mcps(VM *vm, int argc, Value *args);
Value b_discovery_endpoints(VM *vm, int argc, Value *args);
Value b_catalog(VM *vm, int argc, Value *args);
Value b_http_get(VM *vm, int argc, Value *args);
Value b_http_post(VM *vm, int argc, Value *args);
Value b_http_put(VM *vm, int argc, Value *args);
Value b_http_patch(VM *vm, int argc, Value *args);
Value b_http_delete(VM *vm, int argc, Value *args);
Value b_default_route(VM *vm, int argc, Value *args);
Value b_abs(VM *vm, int argc, Value *args);
Value b_sqrt(VM *vm, int argc, Value *args);
Value b_exp(VM *vm, int argc, Value *args);
Value b_log(VM *vm, int argc, Value *args);
Value b_ln(VM *vm, int argc, Value *args);
Value b_pow(VM *vm, int argc, Value *args);
Value b_floor(VM *vm, int argc, Value *args);
Value b_ceil(VM *vm, int argc, Value *args);
Value b_round(VM *vm, int argc, Value *args);
Value b_min(VM *vm, int argc, Value *args);
Value b_max(VM *vm, int argc, Value *args);
/* Bitwise or (2026-10-28): `|` 保留给 enum variant, 位或用 bitor(a,b)。 */
Value b_bitor(VM *vm, int argc, Value *args);
/* Bitwise builtin group (2026-11-04, 自 core 846c822): 与中缀 `& | ^ << >>`
 * 语义统一。bitand/bit_or/bit_xor 取两整数做位运算；shl/shr 移位掩 0..63,
 * shr 是逻辑右移。 */
Value b_bitand(VM *vm, int argc, Value *args);
Value b_bit_or(VM *vm, int argc, Value *args);
Value b_bit_xor(VM *vm, int argc, Value *args);
Value b_shl(VM *vm, int argc, Value *args);
Value b_shr(VM *vm, int argc, Value *args);
/* Integer div/mod (P0-2, 2026-11-04): 整数除法/求模, 除零返回 0。 */
Value b_div(VM *vm, int argc, Value *args);
Value b_mod(VM *vm, int argc, Value *args);
/* Statistical distribution builtins (P4, 2026-10-20): the interpreter
 * wrappers validate arguments and surface vm_set_error; the same numbers
 * are computed by rt.c's lume_bi_* for the native backends. */
Value b_normcdf(VM *vm, int argc, Value *args);
Value b_erf(VM *vm, int argc, Value *args);
Value b_gamma(VM *vm, int argc, Value *args);
Value b_lgamma(VM *vm, int argc, Value *args);
Value b_igamma(VM *vm, int argc, Value *args);
Value b_ibeta(VM *vm, int argc, Value *args);
Value b_tdist_cdf(VM *vm, int argc, Value *args);
Value b_chisq_cdf(VM *vm, int argc, Value *args);
/* technical-indicator sequence builtins (#54, 2026-10-25) */
Value b_rolling_max(VM *vm, int argc, Value *args);
Value b_rolling_min(VM *vm, int argc, Value *args);
Value b_kdj(VM *vm, int argc, Value *args);
Value b_williams_r(VM *vm, int argc, Value *args);
Value b_atr(VM *vm, int argc, Value *args);
Value b_obv(VM *vm, int argc, Value *args);

/* quant performance/risk builtins (#55, 2026-10-26) */
Value b_rolling_mean(VM *vm, int argc, Value *args);
Value b_rolling_stddev(VM *vm, int argc, Value *args);
Value b_ewma(VM *vm, int argc, Value *args);
Value b_pct_change(VM *vm, int argc, Value *args);
Value b_max_drawdown(VM *vm, int argc, Value *args);
Value b_rsi(VM *vm, int argc, Value *args);
Value b_rsi_cutler(VM *vm, int argc, Value *args);
Value b_macd(VM *vm, int argc, Value *args);
Value b_bollinger(VM *vm, int argc, Value *args);
Value b_sharpe_ratio(VM *vm, int argc, Value *args);
Value b_sortino_ratio(VM *vm, int argc, Value *args);
Value b_annualized_return(VM *vm, int argc, Value *args);
Value b_geometric_return(VM *vm, int argc, Value *args);
Value b_annualized_volatility(VM *vm, int argc, Value *args);
Value b_sharpe_annualized(VM *vm, int argc, Value *args);
Value b_cumulative_return(VM *vm, int argc, Value *args);
Value b_semivariance(VM *vm, int argc, Value *args);
Value b_downside_deviation(VM *vm, int argc, Value *args);
Value b_value_at_risk(VM *vm, int argc, Value *args);
Value b_expected_shortfall(VM *vm, int argc, Value *args);
Value b_param_var(VM *vm, int argc, Value *args);
Value b_calmar_ratio(VM *vm, int argc, Value *args);
/* 相关/回归/分布形态 (#57, 2026-10-27, builtins_math.c) */
Value b_correlation(VM *vm, int argc, Value *args);
Value b_linreg(VM *vm, int argc, Value *args);
Value b_skew(VM *vm, int argc, Value *args);
Value b_kurtosis(VM *vm, int argc, Value *args);
Value b_spearman(VM *vm, int argc, Value *args);
Value b_kelly_fraction(VM *vm, int argc, Value *args);
/* §6.7 描述统计与正态反函数 (2026-12-20, builtins_math.c): 与 core 同名同口径 */
Value b_mean(VM *vm, int argc, Value *args);
Value b_variance(VM *vm, int argc, Value *args);
Value b_stddev(VM *vm, int argc, Value *args);
Value b_median(VM *vm, int argc, Value *args);
Value b_percentile(VM *vm, int argc, Value *args);
Value b_covariance(VM *vm, int argc, Value *args);
Value b_rank(VM *vm, int argc, Value *args);
Value b_norminv(VM *vm, int argc, Value *args);
Value b_el(VM *vm, int argc, Value *args);
Value b_render(VM *vm, int argc, Value *args);
Value b_html(VM *vm, int argc, Value *args);

/* GBDT regression (builtins_math_gbdt.inc) */
Value b_gbdt_fit(VM *vm, int argc, Value *args);
Value b_gbdt_predict(VM *vm, int argc, Value *args);

#endif /* LUME_BUILTINS_H */
