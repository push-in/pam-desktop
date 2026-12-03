/* The Terminals controller as the stage 5b runtime makes it
 * (`Terminals::new(TerminalHub::shared(), notify)` in runtime.rs): news
 * from a terminal becomes an Inbound::Terminal posted to the runtime's
 * inbox, which wakes the UI thread. Built only together with the stage 5b
 * runtime (it needs pd_runtime.h and pd_controllers_assumed.h). */
#include "pd_controllers_assumed.h"
#include "pd_runtime.h"
#include "pd_terminals.h"

static void post_terminal(void *context, uint64_t id) {
    if (!context)
        return;
    pd_inbound *item = pd_inbound_new(PD_INBOUND_TERMINAL);
    item->node = id;
    pd_inbox_post(context, item);
}

pd_controller *pd_terminals_new(const pd_controller_env *env) {
    return pd_terminals_create(pam_terminal_hub_shared(), post_terminal, env ? env->inbox : NULL);
}
