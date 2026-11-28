// Compile-time selector for the background's traced-visibility correction.
// Default 1 makes the production background reader apply per-tap transmittance
// from probe_visibility_trace.slang. Set 0 in a staged copy to restore the
// untraced reader for A/B; this is a compile-time selector, never a runtime
// toggle. The terrain reader is always untraced and does not read this switch;
// only PPR_PROBE_ORDER_DIAGNOSTIC_MODE >= 5 traces on the terrain path.
#ifndef PPR_PROBE_VISIBILITY_ENABLED
#define PPR_PROBE_VISIBILITY_ENABLED 1
#endif

// Diagnostic output selector. 0 keeps the production output path; 1..4 are the
// archived probe-order modes and 5..10 the visibility-trace diagnostics.
#ifndef PPR_PROBE_ORDER_DIAGNOSTIC_MODE
#define PPR_PROBE_ORDER_DIAGNOSTIC_MODE 0
#endif
