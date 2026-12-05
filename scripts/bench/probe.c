/* Runs one host process and measures it (scripts/bench/compare.py drives it):
 *
 *   probe <timeout-seconds> -- <command> [args...]
 *
 * prints one JSON object on stdout:
 *   first_frame_ms  spawn to the first on-screen window of the process wider
 *                   than 200 px (polled every 2 ms; -1 when none showed up)
 *   exit_ms         spawn to exit
 *   passed_ms       spawn to the host's "pam-desktop script: passed" line in
 *                   $PROBE_LOG (-1 when it did not print one)
 *   status          exit status (-1 when killed by the timeout or a signal)
 *   cpu_host_s      CPU time of the host process alone (last sample, taken
 *                   every 2 ms; Linux: the threads' schedstat nanoseconds);
 *                   cpu_host_sys_s: the system part (Linux: 10 ms ticks)
 *   wakeups         the host's wake-ups (macOS: idle + interrupt wake-ups;
 *                   Linux: context switches), last sample
 *   cpu_total_s     user + system time of the host and every descendant it
 *                   waited for (getrusage RUSAGE_CHILDREN)
 *   spawn_clock     wall-clock ms modulo 100 s at the spawn (the clock of the
 *                   hosts' PAM_DESKTOP_PROFILE and _TIMELINE lines)
 *   rss             [[ms, host bytes, host + descendants bytes], ...] every
 *                   100 ms
 *
 * The command's stdout and stderr go to $PROBE_LOG (default /dev/null); its
 * pid to $PROBE_PID_FILE when set.
 *
 * macOS: CoreGraphics window list and libproc. Linux: Xlib on $DISPLAY
 * (top-level windows with _NET_WM_PID) and /proc. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <ApplicationServices/ApplicationServices.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <sys/proc_info.h>
#else
#include <dirent.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#endif

extern char **environ;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

#define MAX_PIDS 256

#if defined(__APPLE__)
static int children_of(pid_t parent, pid_t *out, int room)
{
    int bytes = proc_listpids(PROC_PPID_ONLY, (uint32_t)parent, out, room * (int)sizeof(pid_t));
    return bytes <= 0 ? 0 : bytes / (int)sizeof(pid_t);
}

static uint64_t rss_of(pid_t pid)
{
    struct proc_taskinfo info;
    if (proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &info, sizeof info) != (int)sizeof info) {
        return 0;
    }
    return info.pti_resident_size;
}

/* User + system seconds of one process; *wakeups: its idle and interrupt
   wake-ups so far. */
static double cpu_of(pid_t pid, double *system, uint64_t *wakeups)
{
    static mach_timebase_info_data_t base;
    if (base.denom == 0) {
        mach_timebase_info(&base);
    }
    struct rusage_info_v2 info;
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&info) != 0) {
        return -1;
    }
    *system = (double)info.ri_system_time * base.numer / base.denom / 1e9;
    *wakeups = info.ri_pkg_idle_wkups + info.ri_interrupt_wkups;
    double ticks = (double)(info.ri_user_time + info.ri_system_time);
    return ticks * base.numer / base.denom / 1e9;
}

static int has_window(pid_t pid)
{
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    if (list == NULL) {
        return 0;
    }
    int found = 0;
    for (CFIndex i = 0; i < CFArrayGetCount(list) && !found; i++) {
        CFDictionaryRef window = CFArrayGetValueAtIndex(list, i);
        CFNumberRef owner = CFDictionaryGetValue(window, kCGWindowOwnerPID);
        int owner_pid = 0;
        if (owner == NULL || !CFNumberGetValue(owner, kCFNumberIntType, &owner_pid) || owner_pid != pid) {
            continue;
        }
        CFDictionaryRef bounds = CFDictionaryGetValue(window, kCGWindowBounds);
        CGRect rect;
        if (bounds != NULL && CGRectMakeWithDictionaryRepresentation(bounds, &rect) && rect.size.width > 200) {
            found = 1;
        }
    }
    CFRelease(list);
    return found;
}
#else
static int children_of(pid_t parent, pid_t *out, int room)
{
    int count = 0;
    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        return 0;
    }
    struct dirent *entry;
    while ((entry = readdir(proc)) != NULL && count < room) {
        char *end;
        long pid = strtol(entry->d_name, &end, 10);
        if (*end != '\0' || pid <= 0) {
            continue;
        }
        char path[64], line[512];
        snprintf(path, sizeof path, "/proc/%ld/stat", pid);
        FILE *file = fopen(path, "r");
        if (file == NULL) {
            continue;
        }
        if (fgets(line, sizeof line, file) != NULL) {
            char *close = strrchr(line, ')');
            int ppid = 0;
            if (close != NULL && sscanf(close + 2, "%*c %d", &ppid) == 1 && ppid == parent) {
                out[count++] = (pid_t)pid;
            }
        }
        fclose(file);
    }
    closedir(proc);
    return count;
}

static uint64_t rss_of(pid_t pid)
{
    char path[64], line[256];
    snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        return 0;
    }
    uint64_t kb = 0;
    while (fgets(line, sizeof line, file) != NULL) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            kb = strtoull(line + 6, NULL, 10);
            break;
        }
    }
    fclose(file);
    return kb * 1024;
}

/* *wakeups: context switches (voluntary + involuntary) so far. */
/* Nanoseconds on the CPU of every thread the host ever had
   (/proc/<pid>/task/<tid>/schedstat): finer than the 10 ms ticks of
   /proc/<pid>/stat, and a thread keeps counting after it ended. -1 when the
   kernel has no schedstat. */
#define MAX_THREADS 4096
static pid_t thread_ids[MAX_THREADS];
static uint64_t thread_ns[MAX_THREADS];
static int thread_count;

static double scheduled_s(pid_t pid)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/task", (int)pid);
    DIR *tasks = opendir(path);
    if (tasks == NULL) {
        return -1;
    }
    struct dirent *entry;
    int read_any = 0;
    while ((entry = readdir(tasks)) != NULL) {
        pid_t tid = (pid_t)strtol(entry->d_name, NULL, 10);
        if (tid <= 0) {
            continue;
        }
        char stat_path[96];
        snprintf(stat_path, sizeof stat_path, "/proc/%d/task/%d/schedstat", (int)pid, (int)tid);
        FILE *file = fopen(stat_path, "r");
        unsigned long long ns = 0;
        int ok = file != NULL && fscanf(file, "%llu", &ns) == 1;
        if (file != NULL) {
            fclose(file);
        }
        if (!ok) {
            continue;
        }
        read_any = 1;
        int i = 0;
        while (i < thread_count && thread_ids[i] != tid) {
            i++;
        }
        if (i == thread_count && thread_count < MAX_THREADS) {
            thread_ids[thread_count++] = tid;
        }
        if (i < thread_count && ns > thread_ns[i]) {
            thread_ns[i] = ns;
        }
    }
    closedir(tasks);
    if (!read_any) {
        return -1;
    }
    uint64_t total = 0;
    for (int i = 0; i < thread_count; i++) {
        total += thread_ns[i];
    }
    return (double)total / 1e9;
}

static double cpu_of(pid_t pid, double *system_s, uint64_t *wakeups)
{
    char path[64], line[1024];
    snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
    FILE *status = fopen(path, "r");
    if (status != NULL) {
        uint64_t total = 0;
        while (fgets(line, sizeof line, status) != NULL) {
            if (strncmp(line, "voluntary_ctxt_switches:", 24) == 0 || strncmp(line, "nonvoluntary_ctxt_switches:", 27) == 0) {
                total += strtoull(strchr(line, ':') + 1, NULL, 10);
            }
        }
        fclose(status);
        *wakeups = total;
    }
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        return -1;
    }
    double seconds = -1;
    if (fgets(line, sizeof line, file) != NULL) {
        char *close = strrchr(line, ')');
        unsigned long user = 0, system = 0;
        if (close != NULL &&
            sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &user, &system) == 2) {
            seconds = (double)(user + system) / (double)sysconf(_SC_CLK_TCK);
            *system_s = (double)system / (double)sysconf(_SC_CLK_TCK);
        }
    }
    fclose(file);
    if (seconds >= 0) {
        double scheduled = scheduled_s(pid);
        if (scheduled >= 0) {
            seconds = scheduled;
        }
    }
    return seconds;
}

static Display *display;
static Atom wm_pid;

static int has_window(pid_t pid)
{
    if (display == NULL) {
        return 0;
    }
    Window root, parent, *children = NULL;
    unsigned int count = 0;
    if (!XQueryTree(display, DefaultRootWindow(display), &root, &parent, &children, &count)) {
        return 0;
    }
    int found = 0;
    for (unsigned int i = 0; i < count && !found; i++) {
        XWindowAttributes attributes;
        if (!XGetWindowAttributes(display, children[i], &attributes) || attributes.map_state != IsViewable ||
            attributes.width <= 200) {
            continue;
        }
        Atom type;
        int format;
        unsigned long items, after;
        unsigned char *data = NULL;
        if (XGetWindowProperty(display, children[i], wm_pid, 0, 1, False, XA_CARDINAL, &type, &format, &items, &after,
                               &data) == Success &&
            data != NULL && items == 1 && format == 32) {
            found = (pid_t)(*(unsigned long *)data) == pid;
        }
        if (data != NULL) {
            XFree(data);
        }
    }
    if (children != NULL) {
        XFree(children);
    }
    return found;
}

static int ignore_x_errors(Display *d, XErrorEvent *e)
{
    (void)d;
    (void)e;
    return 0;
}
#endif

/* The host and every process under it. */
static int tree_of(pid_t root, pid_t *out, int room)
{
    int count = 0;
    out[count++] = root;
    for (int i = 0; i < count && count < room; i++) {
        count += children_of(out[i], out + count, room - count);
    }
    return count;
}

int main(int argc, char **argv)
{
    if (argc < 4 || strcmp(argv[2], "--") != 0) {
        fprintf(stderr, "usage: probe <timeout-seconds> -- <command> [args...]\n");
        return 2;
    }
    double timeout_ms = atof(argv[1]) * 1e3;
#if !defined(__APPLE__)
    display = XOpenDisplay(NULL);
    if (display != NULL) {
        XSetErrorHandler(ignore_x_errors);
        wm_pid = XInternAtom(display, "_NET_WM_PID", False);
    }
#endif
    struct rusage before;
    getrusage(RUSAGE_CHILDREN, &before);
    pid_t pid;
    double start = now_ms();
    struct timespec wall;
    clock_gettime(CLOCK_REALTIME, &wall);
    unsigned long long spawn_clock = ((unsigned long long)wall.tv_sec * 1000ULL + (unsigned long long)wall.tv_nsec / 1000000ULL) % 100000ULL;
    const char *log = getenv("PROBE_LOG");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 1, log ? log : "/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
    int failed = posix_spawn(&pid, argv[3], &actions, NULL, argv + 3, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (failed != 0) {
        fprintf(stderr, "probe: cannot start %s: %s\n", argv[3], strerror(failed));
        return 2;
    }
    /* $PROBE_PID_FILE: the host's pid, for a tool that watches it too. */
    const char *pid_file = getenv("PROBE_PID_FILE");
    if (pid_file && *pid_file) {
        FILE *f = fopen(pid_file, "w");
        if (f) {
            fprintf(f, "%ld\n", (long)pid);
            fclose(f);
        }
    }
    /* The log is read as it grows, for the moment the script passed. */
    static const char marker[] = "pam-desktop script: passed";
    int reader = log ? open(log, O_RDONLY) : -1;
    char seen[4096 + sizeof marker];
    size_t kept = 0;
    double passed = -1;
    double first_frame = -1, cpu_host = 0, cpu_host_sys = 0, next_sample = start;
    uint64_t wakeups = 0;
    size_t samples = 0, room = 1024;
    double (*rss)[3] = malloc(room * sizeof *rss);
    int status = 0, killed = 0;
    for (;;) {
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) {
            break;
        }
        double t = now_ms();
        if (t - start > timeout_ms && !killed) {
            kill(pid, SIGKILL);
            killed = 1;
        }
        double system = 0;
        uint64_t woken = wakeups;
        double cpu = cpu_of(pid, &system, &woken);
        if (cpu >= 0) {
            cpu_host = cpu;
            cpu_host_sys = system;
            wakeups = woken;
        }
        if (first_frame < 0 && has_window(pid)) {
            first_frame = now_ms() - start;
        }
        while (passed < 0 && reader >= 0) {
            ssize_t got = read(reader, seen + kept, sizeof seen - 1 - kept);
            if (got <= 0) {
                break;
            }
            kept += (size_t)got;
            seen[kept] = 0;
            if (memmem(seen, kept, marker, sizeof marker - 1) != NULL) {
                passed = now_ms() - start;
                break;
            }
            /* Keep the tail a marker could start in. */
            size_t tail = kept < sizeof marker ? kept : sizeof marker - 1;
            memmove(seen, seen + kept - tail, tail);
            kept = tail;
        }
        if (t >= next_sample) {
            pid_t tree[MAX_PIDS];
            int count = tree_of(pid, tree, MAX_PIDS);
            uint64_t host = rss_of(pid), total = host;
            for (int i = 1; i < count; i++) {
                total += rss_of(tree[i]);
            }
            if (samples == room) {
                room *= 2;
                rss = realloc(rss, room * sizeof *rss);
            }
            rss[samples][0] = t - start;
            rss[samples][1] = (double)host;
            rss[samples][2] = (double)total;
            samples++;
            next_sample = t + 100;
        }
        usleep(2000);
    }
    double end = now_ms();
    struct rusage after;
    getrusage(RUSAGE_CHILDREN, &after);
    double cpu_total = (after.ru_utime.tv_sec - before.ru_utime.tv_sec) + (after.ru_stime.tv_sec - before.ru_stime.tv_sec) +
                       ((after.ru_utime.tv_usec - before.ru_utime.tv_usec) + (after.ru_stime.tv_usec - before.ru_stime.tv_usec)) / 1e6;
    int code = (!killed && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
    if (reader >= 0) {
        close(reader);
    }
    printf("{\"first_frame_ms\":%.2f,\"exit_ms\":%.2f,\"passed_ms\":%.2f,\"status\":%d,\"cpu_host_s\":%.4f,\"cpu_host_sys_s\":%.4f,"
           "\"wakeups\":%llu,\"cpu_total_s\":%.4f,\"spawn_clock\":%llu,\"rss\":[",
           first_frame, end - start, passed, code, cpu_host, cpu_host_sys, (unsigned long long)wakeups, cpu_total, spawn_clock);
    for (size_t i = 0; i < samples; i++) {
        printf("%s[%.0f,%.0f,%.0f]", i ? "," : "", rss[i][0], rss[i][1], rss[i][2]);
    }
    printf("]}\n");
    free(rss);
    return 0;
}
