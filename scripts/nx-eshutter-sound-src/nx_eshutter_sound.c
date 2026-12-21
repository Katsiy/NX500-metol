#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DCIM_ROOT_PRIMARY "/mnt/mmc/DCIM"
#define DCIM_ROOT_FALLBACK "/opt/storage/sdcard/DCIM"
#define CUSTOM_OGG "/mnt/mmc/nx-ks/shutter.ogg"
#define CUSTOM_WAV "/mnt/mmc/nx-ks/shutter.wav"
#define DEFAULT_SOUND "/usr/share/feedback/sound/operation/shutter.ogg"
#define PAPLAY_BIN "/usr/bin/paplay"
#define LOG_PATH "/tmp/nx-eshutter.log"
#define MAX_WATCHES 32

static volatile sig_atomic_t g_stop = 0;
static char g_dcim_root[128] = DCIM_ROOT_PRIMARY;

static void on_term(int sig) {
    (void)sig;
    g_stop = 1;
}

static void logf_line(const char *fmt, ...) {
    FILE *fp = fopen(LOG_PATH, "a");
    if (!fp) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    fprintf(fp, "[%ld] ", (long)ts.tv_sec);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fputc('\n', fp);
    fclose(fp);
}

static uint64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool is_photo_file(const char *name) {
    if (!name || name[0] == '.') return false;
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) return false;
    return strcasecmp(dot, ".jpg") == 0 ||
           strcasecmp(dot, ".jpeg") == 0 ||
           strcasecmp(dot, ".srw") == 0 ||
           strcasecmp(dot, ".dng") == 0;
}

static void extract_stem(const char *name, char *out, size_t out_sz) {
    const char *dot = strrchr(name, '.');
    size_t len = dot ? (size_t)(dot - name) : strlen(name);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, name, len);
    out[len] = '\0';
}

static const char *pick_sound_path(void) {
    if (access(CUSTOM_OGG, R_OK) == 0) return CUSTOM_OGG;
    if (access(CUSTOM_WAV, R_OK) == 0) return CUSTOM_WAV;
    return DEFAULT_SOUND;
}

static void play_shutter_async(const char *reason) {
    const char *sound = pick_sound_path();
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        for (int fd = 3; fd < 64; fd++) {
            close(fd);
        }
        execl(PAPLAY_BIN, "paplay", sound, (char *)NULL);
        _exit(127);
    }
    logf_line("PLAY reason=%s sound=%s pid=%d errno=%d", reason, sound, (int)pid, pid < 0 ? errno : 0);
}

typedef struct {
    int wd;
    char path[256];
} WatchEntry;

static WatchEntry g_watches[MAX_WATCHES];
static int g_watch_count = 0;

static void add_watch_dir(int inotify_fd, const char *path) {
    for (int i = 0; i < g_watch_count; i++) {
        if (strcmp(g_watches[i].path, path) == 0) return;
    }
    if (g_watch_count >= MAX_WATCHES) return;
    int wd = inotify_add_watch(inotify_fd, path, IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_TO);
    if (wd < 0) {
        logf_line("WATCH_FAIL path=%s errno=%d(%s)", path, errno, strerror(errno));
        return;
    }
    g_watches[g_watch_count].wd = wd;
    snprintf(g_watches[g_watch_count].path, sizeof(g_watches[g_watch_count].path), "%s", path);
    g_watch_count++;
    logf_line("WATCH_OK wd=%d path=%s", wd, path);
}

static void scan_dcim_subdirs(int inotify_fd) {
    add_watch_dir(inotify_fd, g_dcim_root);
    DIR *d = opendir(g_dcim_root);
    if (!d) {
        logf_line("OPENDIR_FAIL path=%s errno=%d(%s)", g_dcim_root, errno, strerror(errno));
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        char full[256];
        snprintf(full, sizeof(full), "%s/%s", g_dcim_root, ent->d_name);
        DIR *sub = opendir(full);
        if (sub) {
            closedir(sub);
            add_watch_dir(inotify_fd, full);
        }
    }
    closedir(d);
}

int main(void) {
    signal(SIGCHLD, SIG_IGN);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);

    unlink(LOG_PATH);
    logf_line("START pid=%d", (int)getpid());

    int ifd = inotify_init();
    if (ifd < 0) {
        logf_line("INOTIFY_INIT_FAIL errno=%d(%s)", errno, strerror(errno));
        return 1;
    }

    while (!g_stop) {
        if (access(DCIM_ROOT_PRIMARY, R_OK) == 0) {
            snprintf(g_dcim_root, sizeof(g_dcim_root), "%s", DCIM_ROOT_PRIMARY);
            break;
        }
        if (access(DCIM_ROOT_FALLBACK, R_OK) == 0) {
            snprintf(g_dcim_root, sizeof(g_dcim_root), "%s", DCIM_ROOT_FALLBACK);
            break;
        }
        usleep(500000);
    }
    if (g_stop) {
        close(ifd);
        return 0;
    }

    scan_dcim_subdirs(ifd);

    char last_stem[128] = {0};
    uint64_t last_play_ms = 0;
    char buf[4096] __attribute__((aligned(8)));
    struct pollfd pfd = { .fd = ifd, .events = POLLIN, .revents = 0 };

    while (!g_stop) {
        int r = poll(&pfd, 1, 1000);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) continue;

        ssize_t n = read(ifd, buf, sizeof(buf));
        if (n <= 0) {
            if (errno == EINTR) continue;
            break;
        }

        ssize_t off = 0;
        while (off < n) {
            struct inotify_event *ev = (struct inotify_event *)(buf + off);
            off += (ssize_t)(sizeof(struct inotify_event) + ev->len);
            if (ev->len == 0) continue;

            if (ev->mask & IN_ISDIR) {
                if (ev->name[0] != '.') {
                    char sub[256];
                    snprintf(sub, sizeof(sub), "%s/%s", g_dcim_root, ev->name);
                    add_watch_dir(ifd, sub);
                }
                continue;
            }

            if (!is_photo_file(ev->name)) continue;

            char stem[128];
            extract_stem(ev->name, stem, sizeof(stem));
            uint64_t t = now_ms();

            /* RAW+JPG / CREATE+CLOSE_WRITE 同前缀去重（1.5s 内只响一次）；连拍 100ms 节流 */
            if (last_stem[0] != '\0' && strcmp(stem, last_stem) == 0 && (t - last_play_ms) < 1500ULL) {
                continue;
            }
            if (last_play_ms != 0 && (t - last_play_ms) < 100ULL) {
                continue;
            }

            snprintf(last_stem, sizeof(last_stem), "%s", stem);
            last_play_ms = t;
            play_shutter_async(ev->name);
        }
    }

    close(ifd);
    logf_line("EXIT");
    return 0;
}
