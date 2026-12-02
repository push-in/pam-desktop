/* Rust `format!` output for the numbers the stage 5d controllers print:
 * `{}` and `{:.N}` of an f32 (shortest round-trip digits, never an exponent;
 * exact decimal rounded half to even), and media.rs `format_clock`.
 * Independent of the C locale. */
#ifndef PD_RUST_FMT_H
#define PD_RUST_FMT_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `format!("{value}")` for an f32. */
void pd_rust_fmt_f32(pd_string *out, float value);
/* `format!("{value:.precision$}")` for an f32. */
void pd_rust_fmt_f32_precision(pd_string *out, float value, unsigned precision);
/* ASSUMED from stage 5f: media.rs `format_clock` (`m:ss` or `h:mm:ss`).
 * To reconcile with the media port at merge time. */
void pd_media_format_clock(pd_string *out, double seconds);

#ifdef __cplusplus
}
#endif

#endif
