/* Forced include (-include) of every ssh module source and of the adapter:
 * the module API that stage 7b wrote against (its assumed/pam_module_assumed.h
 * and assumed/pam_wiremap_assumed.h) under names of its own, so that the ssh
 * module links into the host next to the host's own `pam_wiremap_*` and
 * `pam_reply_*` (same names, other signatures). ssh_core_adapter.c
 * implements the renamed API on the host's WireMap and the core's pd_reply.
 *
 * pam_uuid is not renamed: the host's (util.h) has the same signature and
 * meaning. The terminal hub (pam_terminal_hub_*) is the core's
 * (core/include/pam_terminal_hub.h, the same declarations). */
#ifndef PAM_SSH_NAMES_H
#define PAM_SSH_NAMES_H

#define pam_wiremap pam_sshapi_wiremap
#define pam_wiremap_new pam_sshapi_wiremap_new
#define pam_wiremap_free pam_sshapi_wiremap_free
#define pam_wiremap_decode pam_sshapi_wiremap_decode
#define pam_wiremap_encode pam_sshapi_wiremap_encode
#define pam_wiremap_has pam_sshapi_wiremap_has
#define pam_wiremap_text pam_sshapi_wiremap_text
#define pam_wiremap_integer pam_sshapi_wiremap_integer
#define pam_wiremap_boolean pam_sshapi_wiremap_boolean
#define pam_wiremap_bytes pam_sshapi_wiremap_bytes
#define pam_wiremap_insert_text pam_sshapi_wiremap_insert_text
#define pam_wiremap_insert_integer pam_sshapi_wiremap_insert_integer
#define pam_wiremap_insert_boolean pam_sshapi_wiremap_insert_boolean
#define pam_wiremap_insert_bytes pam_sshapi_wiremap_insert_bytes
#define pam_wiremap_insert_float pam_sshapi_wiremap_insert_float

#define pam_reply pam_sshapi_reply
#define pam_reply_success pam_sshapi_reply_success
#define pam_reply_done pam_sshapi_reply_done
#define pam_reply_map pam_sshapi_reply_map
#define pam_reply_failure pam_sshapi_reply_failure
#define pam_reply_drop pam_sshapi_reply_drop

#define pam_module pam_sshapi_module
#define pam_request_map pam_sshapi_request_map

#endif
