/* CPU time per thread of a running process, by thread name (macOS; bench
 * diagnostics):
 *
 *     threads <pid>
 *
 * Polls the process's threads every 5 ms until it exits, then prints one
 * line per thread name: "<name>\t<user+system ms>\t<threads>". The main
 * thread is "main"; threads without a name are "(unnamed)". Up to 5 ms of
 * each thread's last slice is not seen, alike for every process. */
#include <libproc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <unistd.h>

#define MAX_THREADS 4096

typedef struct {
    uint64_t id;
    char name[MAXTHREADNAMESIZE];
    uint64_t ns;
} seen;

static seen THREADS[MAX_THREADS];
static int COUNT;

int main(int argc, char **argv)
{
    if (argc != 2)
        return 64;
    pid_t pid = (pid_t)atoi(argv[1]);
    static uint64_t ids[MAX_THREADS];
    uint64_t main_id = 0;
    for (;;) {
        int bytes = proc_pidinfo(pid, PROC_PIDLISTTHREADS, 0, ids, sizeof ids);
        if (bytes <= 0)
            break;
        int listed = bytes / (int)sizeof ids[0];
        for (int i = 0; i < listed; i++) {
            struct proc_threadinfo info;
            if (proc_pidinfo(pid, PROC_PIDTHREADINFO, ids[i], &info, sizeof info) != (int)sizeof info)
                continue;
            if (!main_id)
                main_id = ids[0];
            int at = 0;
            while (at < COUNT && THREADS[at].id != ids[i])
                at++;
            if (at == COUNT) {
                if (COUNT == MAX_THREADS)
                    continue;
                COUNT++;
                THREADS[at].id = ids[i];
            }
            if (ids[i] == main_id)
                strcpy(THREADS[at].name, "main");
            else if (info.pth_name[0])
                snprintf(THREADS[at].name, sizeof THREADS[at].name, "%s", info.pth_name);
            else if (!THREADS[at].name[0])
                strcpy(THREADS[at].name, "(unnamed)");
            THREADS[at].ns = info.pth_user_time + info.pth_system_time;
        }
        usleep(5000);
    }
    for (int i = 0; i < COUNT; i++) {
        if (!THREADS[i].name[0])
            continue;
        uint64_t ns = 0;
        int threads = 0;
        for (int j = i; j < COUNT; j++)
            if (!strcmp(THREADS[j].name, THREADS[i].name)) {
                ns += THREADS[j].ns;
                threads++;
                if (j != i)
                    THREADS[j].name[0] = 0;
            }
        printf("%s\t%.1f\t%d\n", THREADS[i].name, ns / 1e6, threads);
    }
    return 0;
}
