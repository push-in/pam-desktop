/* The libcurl functions http_client.c uses, implemented for Windows in
 * curl_windows.c (same signatures and constants as libcurl's). */
#ifndef PAM_HOST_CURL_WINDOWS_H
#define PAM_HOST_CURL_WINDOWS_H
#ifdef _WIN32
#include <stddef.h>

struct curl_slist;

typedef struct pam_curl_message {
    int msg;
    void *easy_handle;
    union {
        void *whatever;
        int result;
    } data;
} pam_curl_message;

int pam_curl_global_init(long flags);
void *pam_curl_easy_init(void);
int pam_curl_easy_setopt(void *easy, int option, ...);
int pam_curl_easy_getinfo(void *easy, int info, ...);
int pam_curl_easy_pause(void *easy, int bitmask);
void pam_curl_easy_cleanup(void *easy);
const char *pam_curl_easy_strerror(int code);
struct curl_slist *pam_curl_slist_append(struct curl_slist *list, const char *text);
void pam_curl_slist_free_all(struct curl_slist *list);
void *pam_curl_multi_init(void);
int pam_curl_multi_add_handle(void *multi, void *easy);
int pam_curl_multi_remove_handle(void *multi, void *easy);
int pam_curl_multi_perform(void *multi, int *running);
int pam_curl_multi_wait(void *multi, void *extra, unsigned extra_count, int timeout_ms, int *ready);
pam_curl_message *pam_curl_multi_info_read(void *multi, int *queued);
int pam_curl_multi_cleanup(void *multi);
#endif
#endif
