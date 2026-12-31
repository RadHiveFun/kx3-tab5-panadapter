#pragma once
/* Which CAT replies from an identified QDX the parser may act on
 * (QDX port, milestone M4). Pure and host-tested:
 * test/cat_rx_policy_harness.c
 *
 * The answer mirrors the M3 send allowlist (cat_transport_policy.c): a
 * reply is admitted only if it answers a command a QDX is allowed to send,
 * plus AG, whose QDX whole-dB scaling already exists in cat.c. Every other
 * prefix - including TB, KY, MM, PC, SW, TM, GP, UI - is dropped, so a
 * QDX can never drive a QMX-only code path.
 *
 * Admission only: each reply's own parser in cat.c still validates its
 * length and digits before using it.
 */
#include <stdbool.h>
#include <stddef.h>

bool cat_rx_policy_qdx_admits(const char *msg, size_t len);
