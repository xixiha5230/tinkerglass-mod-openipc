/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Receiver for the stock-UI Tinkerglass session. A separate supervisor
 * holds the lock and restores the stock receiver path on cancellation or
 * worker death. */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/wait.h>
#include "input.h"
#include "recovery.h"
#include "load.h"
#include "session.h"
#include <sodium/crypto_hash_sha256.h>
#include <sodium/utils.h>
#include "tg_view.h"
#include "display_guard.h"
#include "tg_contract.h"
#include "report.h"

static const struct { const char *name; size_t size; const char *hash; } images[] = {
#include "image_pins.h"
};
_Static_assert(sizeof images / sizeof *images == 5, "N3 radio firmware");
static volatile int stop;
static int session = -1, output = -1, notify = -1;
static struct viewer_state chosen;
static uint64_t restarting;
#if OPENIPC_DEBUG
static uint64_t first_data, final_at;
#endif
static int run_dir = -1;
static unsigned rx_bandwidth = 20;
static struct oi_transfer last;

uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static void cancel(int signum) { (void)signum; stop = 1; }
static bool property(const char *name, const char *expect)
{
    char v[PROP_VALUE_MAX];
    return __system_property_get(name, v) > 0 && !strcmp(v, expect);
}

static bool assets(void)
{
    for (unsigned i = 0; i < sizeof images / sizeof *images; ++i) {
        int fd = open(images[i].name, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        struct stat st;
        if (fd < 0) return false;
        if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size != (off_t)images[i].size ||
            st.st_uid != geteuid() || (st.st_mode & 0022)) { close(fd); return false; }
        uint8_t buf[4096], sum[32];
        char hex[65];
        crypto_hash_sha256_state sha;
        crypto_hash_sha256_init(&sha);
        ssize_t n;
        while ((n = read(fd, buf, sizeof buf)) > 0) crypto_hash_sha256_update(&sha, buf, (size_t)n);
        close(fd);
        crypto_hash_sha256_final(&sha, sum);
        sodium_bin2hex(hex, sizeof hex, sum, sizeof sum);
        if (n < 0 || strcmp(hex, images[i].hash)) return false;
    }
    return true;
}

static bool same_viewer(void)
{
    struct viewer_state s;
    return !stop && pread(session, &s, sizeof s, 0) == sizeof s && s.enabled == 1 &&
           s.menu == chosen.menu && s.requested == chosen.requested && s.worker == chosen.worker &&
           s.channel == chosen.channel && s.worker > 1 && tg_menu_healthy((int)s.menu) &&
           (s.input == INPUT_LISTENING || s.input == INPUT_RADIO || s.input == INPUT_MPDU) &&
           session_phase(session, (int)s.menu, s.requested) != VIEW_DONE;
}

static bool active(void)
{
    return same_viewer();
}

static int emit(const uint8_t *payload, uint32_t length)
{
    uint8_t packet[1284];
    if (!payload || length > sizeof packet - 4) return -1;
    memcpy(packet, &length, 4);
    memcpy(packet + 4, payload, length);
    ssize_t n = write(output, packet, length + 4);
    if (n == (ssize_t)length + 4) return 1;
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    int error = errno;
    struct viewer_state s;
    if (pread(session, &s, sizeof s, 0) == sizeof s)
        fprintf(stderr, "OpenIPC pipe error=%d input=%u ready=%u enabled=%u\n",
                error, s.input, s.ready, s.enabled);
    return -1;
}

static void report(const struct oi_transfer *p)
{
#if OPENIPC_DEBUG
    uint64_t now = session_ms();
    if (!first_data) {
        first_data = now;
        if (restarting && p->kind != OI_FINAL)
            openipc_summary(run_dir, "recovery.report",
                            "viewer=%u ch=%u width=%u resume_ms=%" PRIu64
                            " final_to_data_ms=%" PRIu64 " kind=%u\n",
                            chosen.worker, chosen.channel, rx_bandwidth,
                            now - restarting, now - final_at, p->kind);
    }
    if (p->kind == OI_FINAL) final_at = now;
#endif
    memcpy(&last, p, offsetof(struct oi_transfer, payload));
    uint8_t byte = 1;
    if (write(notify, &byte, 1) < 0 && errno != EAGAIN) stop = 1;
}

static int receive(void)
{
    memset(&last, 0, offsetof(struct oi_transfer, payload));
    struct oi_client client = {.active = active, .emit = emit, .progress = report};
#if OPENIPC_DEBUG
    first_data = 0;
    struct oi_metrics m = {0};
    client.metrics = &m;
#endif
    int rc = oi_receive("boot.bin", "rx.bin", chosen.channel, rx_bandwidth, &stop, &client);
#if OPENIPC_DEBUG
    bool final = last.kind == OI_FINAL;
    openipc_summary(run_dir, "radio.report",
                    "viewer=%u ch=%u width=%u rc=%d ms=%" PRIu64 " found=%u omitted=%u gaps=%u"
                    " ldpc_fail=%" PRIu64 " invalid=%" PRIu64 " sent=%" PRIu64
                    " full=%" PRIu64 " queue_full=%" PRIu64 " peak=%u max_age_us=%" PRIu64
                    " age_p50_us=%" PRIu64 " age_p95_us=%" PRIu64
                    " final=%d ap_status=%u dsp_state=%u blocks=%u done=%u valid=%u"
                    " ack_peak_ticks=%u ack_long=%u usb_peak_ticks=%u warm=%u\n",
                    chosen.worker, chosen.channel, rx_bandwidth, rc, first_data ? session_ms() - first_data : 0,
                    last.found, last.missing, last.gaps, m.failed, m.invalid, m.sent, m.full, m.queue_full,
                    m.peak, m.max_age_us, m.age_p50_us, m.age_p95_us,
                    final, last.status, last.receiver, last.blocks,
                    last.done, last.valid, final ? last.ack_peak_ticks : 0, final ? last.ack_long : 0,
                    final ? last.usb_peak_ticks : 0, restarting != 0);
#endif
    return rc;
}

static int run(void)
{
    if (!same_viewer()) return 3;
    if (radio_load_s2_n3("ap.bin", "l1c.bin", "cp.bin", &stop)) return 4;
    int rc;
    for (;;) {
        rc = receive();
        uint64_t now = session_ms();
        if (!oi_restart_allowed(rc, &last, now, restarting) || !same_viewer() ||
            !property("dji.sdrs_agent_service", "0") || !assets() || !same_viewer()) break;
        /* oi_receive has drained its threads and closed the USB interface.
         * Leave the receiver lock, MPDU pipe, WFB session and video plane in
         * place. Only the DSP reboots through the normal OpenOFDM path.
         * The supervisor still requires fresh progress within 4.5 s. */
        restarting = session_ms();
    }
    return rc ? 5 : 0;
}

/* Parent never runs a decoder or a blocking receiver read. It handles
 * viewer cancellation, a wedged loader and an AP that goes silent.
 * The loss of receiver packets alone leaves the receiver up indefinitely. */
static int supervise(int readfd, pid_t pid)
{
    int status = 0;
    uint64_t deadline = session_ms() + 45000, quitting = 0;
    for (;;) {
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) break;
        if (done < 0 && errno != EINTR) return 8;
        uint64_t now = session_ms();
        if (!quitting && (now >= deadline || !same_viewer())) {
            kill(pid, SIGTERM);
            quitting = now;
        }
        if (quitting && now - quitting > 1800) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return 9;
        }
        struct pollfd p = {readfd, POLLIN, 0};
        if (poll(&p, 1, 150) > 0) {
            uint8_t data[32];
            if (read(readfd, data, sizeof data) > 0) deadline = session_ms() + 4500;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 10;
}

static int worker(void)
{
    int fd[2];
    if (pipe2(fd, O_CLOEXEC | O_NONBLOCK)) return 11;
    pid_t parent = getpid(), pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return 12; }
    if (!pid) {
        (void)prctl(PR_SET_NAME, "openipc-rx", 0, 0, 0);
        close(fd[0]);
        notify = fd[1];
        if (prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) || getppid() != parent) _exit(13);
        _exit(run());
    }
    close(fd[1]);
    close(output);
    output = -1;
    int result = supervise(fd[0], pid);
#if OPENIPC_DEBUG
    struct viewer_state s;
    if (pread(session, &s, sizeof s, 0) == sizeof s)
        fprintf(stderr, "OpenIPC consumer input=%u ready=%u enabled=%u\n", s.input, s.ready, s.enabled);
#endif
    close(fd[0]);
    /* A preflight refusal must leave a running factory receiver alone. */
    bool released = property("dji.sdrs_agent_service", "1") &&
                    property("init.svc.dji_sdrs_agent", "running");
    if (!released && property("dji.sdrs_agent_service", "0")) released = !radio_stock(1);
    bool healthy = tg_menu_healthy((int)chosen.menu);
#if OPENIPC_DEBUG
    fprintf(stderr, "OpenIPC RX exit=%d stock=%d ui=%d\n", result, released, healthy);
#endif
    return released && healthy ? result : 14;
}


static bool ready(unsigned ui)
{
    struct owners p;
    return property("ro.product.device", "e3t_zv300") &&
           property("ro.build.version.incremental", "29024") &&
           property("dji.sdrs_agent_service", "1") && property("init.svc.dji_sdrs_agent", "running") &&
           !faccessat(AT_FDCWD, TG_PATH_RUN "/session", R_OK, 0) &&
           pread(session, &chosen, sizeof chosen, 0) == sizeof chosen &&
           chosen.menu == ui && internal_channel(chosen.channel) && chosen.input == INPUT_LISTENING &&
           !chosen.ready && same_viewer() && read_display_owners(&p) &&
           p.menu == (int)ui && p.video == 0;
}

static void prepare(void)
{
    umask(0077);
    signal(SIGTERM, cancel);
    signal(SIGINT, cancel);
    signal(SIGHUP, cancel);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);
}

/* Invoked only in a fresh child of the menu's viewer. Own a separate lock,
 * never the viewer lock. All executable assets come from this SDK release. */
int openipc_internal_receiver(unsigned ui, pid_t viewer, int pipe_out, unsigned width)
{
    if (width != 20 && width != 40) return 64;
    rx_bandwidth = width;
    prepare();
    if (prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) || getppid() != viewer) return 64;
    /* The N3 uses the SDK's flat layout. TG_CURRENT_DIR is a compatibility
     * value for other platforms and may point at the vendor tree. */
    int dir = open(TG_FLAT_CURRENT, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (dir < 0) return 65;
    int images_dir = openat(dir, "mods/openipc/assets", O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    close(dir);
    run_dir = open(".", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    session = session_open(OPENIPC_VIEW_CTL, 0);
    if (images_dir < 0 || run_dir < 0 || session < 0 || fchdir(images_dir) || !assets() ||
        fchdir(run_dir)) return 65;
    if (!ready(ui) || chosen.worker != (uint32_t)viewer) return 66;
    int key = session_key(getenv("TG_DATA_DIR"));
    if (key < 0) return 67;
    close(key);
    int lock = radio_claim(&chosen);
    if (lock < 0) return 68;
    output = pipe_out;
    int rc = 69;
    uint32_t waiting = INPUT_RADIO;
    if (ready(ui) && chosen.worker == (uint32_t)viewer && !fchdir(images_dir) &&
        pwrite(session, &waiting, sizeof waiting, offsetof(struct viewer_state, input)) == sizeof waiting)
        rc = worker();
    close(lock);
    return rc;
}
