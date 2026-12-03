/*
 * Link-only stand-ins: pd_backend_helpers.h's web view helpers live in stage
 * 5f's webview.c, whose runtime half (never called by the backend) refers to
 * these stage 5b context services. The backend never reaches them; each one
 * aborts if it ever does. Drop with the runtime of stage 5b.
 */
#include "pd_context_assumed.h"

#include <stdio.h>
#include <stdlib.h>

static void unreachable(const char *name)
{
    fprintf(stderr, "pam-desktop-gtk: %s is a stage 5b service, not linked here\n", name);
    abort();
}

void pd_timers_schedule(pd_timers *timers, pd_timer timer, uint64_t at_ms) { unreachable("pd_timers_schedule"); }

bool pd_timers_cancel(pd_timers *timers, pd_timer timer)
{
    unreachable("pd_timers_cancel");
    return false;
}

void pd_host_commands_push(pd_host_commands *commands, const pd_host_command *command)
{
    unreachable("pd_host_commands_push");
}

bool pd_ctx_emit_if(pd_ctx *ctx, uint64_t node, uint16_t marker, uint16_t kind, const uint8_t *payload, size_t len)
{
    unreachable("pd_ctx_emit_if");
    return false;
}
