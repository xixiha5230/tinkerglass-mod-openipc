/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* N3. The EW menu operations used by Select
 * Aircraft. Binding is left to the host. No firmware table is rewritten. */
#define _GNU_SOURCE
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3_firmware.h"
#include "tg.h"
#include "tg_sym.h"
#include "diagnostics.h"
#include "aircraft.h"
#include "channel.h"

TG_MOD("openipc");
#define API __attribute__((visibility("default")))
#define COUNT DuStatusMenuUavSwitchItemMenuDataSource_Size
#define ITEM DuStatusMenuUavSwitchItemMenuDataSource_At
#define PICK DuStatusMenuUavSwitchDataSource_OnSetToSetUavType
#define CURRENT DuStatusMenuUavSwitchDataSource_OnGetToSetUavType
#define NAME_(f) #f
#define NAME(f) NAME_(f)

API int COUNT(void *);
API void *ITEM(void *, int);
API void PICK(void *, int);
API int CURRENT(void *);
typedef void *(*item_fn)(void *, int);
typedef int (*count_fn)(void *);
typedef void (*pick_fn)(void *, int);
extern bool openipc_load_asset(const tg_host *);
extern void *openipc_tile(void *source, int count, item_fn item);
extern void openipc_install_service(const tg_host *);

static const tg_host *host;
static const tg_display_api *display;
static atomic_bool enabled;
static struct openipc_list list; /* UI thread only */
static bool pending;
#if OPENIPC_BENCH
static void start_mode_control(void);
#endif

/* Keep the original call chain intact, including other aircraft providers.
 * The EW library loads after mod init on N3. Do not cache a failed lookup. */
#define ORIGINAL(f, type) ((type)tg_sym_next(NAME(f), (const void *)(f)))

extern void openipc_settings_init(const tg_host *h);

API void tg_mod_changed(int what)
{
    /* SDK watcher thread. Never call EW, switch the radio or wait here. */
    if (atomic_load(&enabled)) openipc_config_changed(what);
}

API int tg_mod_init(const tg_host *h)
{
    if (!h || !h->cfg_get_many || !h->service_get || !h->log) return -1;
    if (!n3_device_build()) return 0;
    host = h;
    display = h->service_get(TG_SERVICE_DISPLAY, 2);
    if (!display || !display->ui_post) {
        TG_LOG(h, TG_WARN, "No UI queue. Keeping the DJI list unchanged.");
        return 0;
    }
    if (!openipc_load_asset(host))
        TG_LOG(h, TG_WARN, "No aircraft icon. Showing the OpenIPC label only.");
    openipc_settings_init(h);
    openipc_install_service(h);
    atomic_store(&enabled, true);
#if OPENIPC_BENCH
    start_mode_control();
#endif
    return 0;
}

API int COUNT(void *source)
{
    count_fn count = ORIGINAL(COUNT, count_fn);
    if (!count) return 0;
    int n = count(source);
    if (!atomic_load(&enabled)) return n;
    bool ready = ORIGINAL(ITEM, item_fn) && ORIGINAL(PICK, pick_fn) && openipc_tile_init();
    return openipc_size(&list, source, n, ready);
}

API void *ITEM(void *source, int index)
{
    item_fn at = ORIGINAL(ITEM, item_fn);
    if (!at) return NULL;
    if (!atomic_load(&enabled) || list.source != source || !source)
        return at(source, index);
    if (index < 0 || index > list.base) return NULL;
    if (index < list.base) return at(source, index);
    void *tile = openipc_tile(source, list.base, at);
    list.built = tile != NULL;
    return tile;
}

/* Same owner, theme, button strings, emphasis and initial focus as the
 * stock aircraft switch. Only button 1 commits. The callback never calls
 * the DJI product setter or initiates pairing for an OpenIPC selection. */
struct slot { void *owner, *callback; };
static void commit_openipc(void *owner, void *box);
static void commit_return(void *owner, void *box);
static void commit_tune(void *owner, void *box);
static void dismiss_tune(void *owner, void *box);
enum prompt_source { PROMPT_AIRCRAFT, PROMPT_SETTINGS };
static bool dialog(const struct openipc_request *r, enum openipc_result reply, enum prompt_source source)
{
    bool retune = source != PROMPT_AIRCRAFT;
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    void *(*str)(const char *, int) = tg_sym("EwNewStringUtf8");
    void (*show)(void *, void *, void *, void *, void *, void *, void *, void *,
                 struct slot, struct slot, int, int, int, void *) =
        tg_sym("MxMessageBoxCommon_MessageBox");
    void *common = tg_sym("MxMessageBoxgCommon");
    void *common_class = tg_sym("__vmt_MxMessageBoxCommon");
    void *box_class = tg_sym("__vmt_DuThemedControlsMessageBox");
    void *menu = tg_sym("MxBindablegMenuController");
    void *menu_class = tg_sym("__vmt_MxBindableMenuController");
    if (!get || !str || !show || !common || !common_class || !box_class || !menu || !menu_class)
        return false;
    void *controller = get(menu, menu_class);
    void *ctx = get(common, common_class);
    void *owner = NULL;
    if (!controller || !ctx) return false;
    memcpy(&owner, (char *)controller + 32, sizeof owner);
    if (!owner) return false;
    /* The console shortcut opens directly from FPV. Its keys return to
     * the root, while the DJI menu and any dialog it owns stay hidden. */
    if (source == PROMPT_SETTINGS) {
        void *(*root)(void *) = tg_sym("CoreView__GetRoot");
        if (!root || !(owner = root(owner))) return false;
    }
    struct slot empty = {0};
    if (reply == OPENIPC_ACCEPTED) {
        void *(*localize)(void *) = tg_sym("EwGetVariantOfString");
        void *left = tg_sym("DuStringsfpv_setting_status_switch_select_drones_dialog_cancel_btn");
        void *right = tg_sym("DuStringsfpv_setting_status_switch_select_drones_dialog_ok_btn");
        if (!localize || !left || !right) return false;
        void *cancel = localize(left), *change = localize(right);
        bool back = !r;
        const char *prompt = back ? "退出 OpenIPC，切换回 DJI 图传？" :
                                    "切换至 OpenIPC 后，眼镜将等待视频信号";
        char frequency[160];
        if (retune && r) {
            snprintf(frequency, sizeof frequency, "%s\nCH %u · %u MHz · %s",
                     openipc_live() ? "正在播放，切换将中断画面。继续？" : "切换 OpenIPC 接收参数？",
                     r->channel, tune_frequency(r->channel), tune_mode(r->channel, r->width_mhz));
            prompt = frequency;
        }
        void *detail = str(prompt, (int)strlen(prompt));
        if (!detail || !cancel || !change) return false;
        struct slot commit = {controller, retune ? commit_tune : back ? commit_return : commit_openipc};
        struct slot dismiss = retune ? (struct slot){controller, dismiss_tune} : empty;
        show(ctx, box_class, owner, NULL, detail, cancel, change, NULL,
             commit, dismiss, 1, 1, 0, NULL);
        OPENIPC_INFO(host, "OpenIPC switch prompt target=%s", retune ? "channel" : back ? "DJI" : "OpenIPC");
        return true;
    }
    char message[160];
    int bytes = reply == OPENIPC_RETURN_FAILED
        ? snprintf(message, sizeof message, "未能确认切换，请稍后重试")
        : snprintf(message, sizeof message, "CH %u   %u MHz   ·   HT%u\n%s",
                         r->channel, 5000 + r->channel * 5, r->width_mhz,
                         reply == OPENIPC_BUSY ? "图传正在使用中" :
                         reply == OPENIPC_NEED_KEY ? "请在 Tinkerglass 的 OpenIPC 设置中导入 gs.key" :
                         reply == OPENIPC_WRONG_BAND ? "内置接收请选择 CH 100–177" :
                         "接收服务未就绪");
    if (bytes < 1 || (size_t)bytes >= sizeof message) return false;
    void *title = str("OpenIPC", sizeof "OpenIPC" - 1);
    void *detail = str(message, bytes);
    void *ok = str("确定", sizeof "确定" - 1);
    if (!title || !detail || !ok) return false;
    show(ctx, box_class, owner, title, detail, ok, NULL, NULL, empty, empty, 1, 0, 0, NULL);
    return true;
}

static bool notice(const struct openipc_request *r, enum openipc_result reply)
{
    return dialog(r, reply, PROMPT_AIRCRAFT);
}

void openipc_input_failed(unsigned ch, bool need_key)
{
    struct openipc_request r = {.channel = ch, .width_mhz = openipc_selected() ? openipc_selected_width() : 20};
    notice(&r, need_key ? OPENIPC_NEED_KEY : OPENIPC_UNAVAILABLE);
}

static void open_selected(void *back)
{
    if (!pending) return;
    pending = false;
    struct openipc_request r = {.channel = (openipc_selected() ? openipc_selected_channel() : TUNE_DEFAULT), .width_mhz = openipc_selected() ? openipc_selected_width() : 20};
    if (!notice(back ? NULL : &r, OPENIPC_ACCEPTED)) notice(&r, OPENIPC_UNAVAILABLE);
}

static bool switched(void *box)
{
    int (*index)(void *) = tg_sym("MxMessageBoxMessageBox_OnGetSelectedButtonIndex");
    return box && index && index(box) == 1;
}

/* The selector has its own popup. Queue the stock confirmation until
 * that popup has returned. No browser movement reconfigures the radio. */
static uint64_t tune_owner;
static struct openipc_input candidate;
static bool tune_queued;

void openipc_reset_prompts(void)
{
    pending = false;
    tune_owner = 0;
    tune_queued = false;
    candidate = (struct openipc_input){0};
}

static bool current_input(struct openipc_input target)
{
    return target.channel == openipc_selected_channel() && target.width == openipc_selected_width();
}

static void show_tune(void *arg)
{
    (void)arg;
    tune_queued = false;
    if (!tune_owner || tune_owner != openipc_tune_session() || current_input(candidate)) {
        candidate = (struct openipc_input){0};
        return;
    }
    struct openipc_request r = {.channel = candidate.channel, .width_mhz = candidate.width};
    if (!dialog(&r, OPENIPC_ACCEPTED, PROMPT_SETTINGS)) candidate = (struct openipc_input){0};
}

bool openipc_tune_prompt(struct openipc_input target)
{
    uint64_t session = openipc_tune_session();
    if (!session || !tune_center(target.channel, target.width) || current_input(target) ||
        tune_queued || (candidate.channel && tune_owner == session)) return false;
    tune_owner = session;
    candidate = target;
    tune_queued = true;
    if (display->ui_post(show_tune, NULL) == 0) return true;
    tune_queued = false;
    candidate = (struct openipc_input){0};
    return false;
}

/* Back dismisses a stock box without pressing either button. It can
 * still have Switch highlighted, so never interpret its button index. */
static void dismiss_tune(void *owner, void *box)
{
    (void)owner;
    (void)box;
    if (candidate.channel)
        OPENIPC_INFO(host, "OpenIPC channel cancelled ch=%u width=%u", candidate.channel, candidate.width);
    candidate = (struct openipc_input){0};
}

static void commit_tune(void *owner, void *box)
{
    if (!switched(box)) {
        dismiss_tune(owner, box);
        return;
    }
    struct openipc_input target = candidate;
    candidate = (struct openipc_input){0};
    if (!target.channel || !tune_owner || tune_owner != openipc_tune_session()) return;
    if (!openipc_retune(target))
        dialog(&(struct openipc_request){.channel=target.channel, .width_mhz=target.width},
               OPENIPC_BUSY, PROMPT_SETTINGS);
}

static void commit_return(void *owner, void *box)
{
    (void)owner;
    if (!switched(box) || !openipc_selected()) return;
    if (!openipc_returning() && !openipc_request_return()) openipc_return_failed();
}

void openipc_return_failed(void)
{
    struct openipc_request r = {.channel = (openipc_selected() ? openipc_selected_channel() : TUNE_DEFAULT), .width_mhz = openipc_selected() ? openipc_selected_width() : 20};
    notice(&r, OPENIPC_RETURN_FAILED);
}

/* Shared by the confirmed menu selection and the optional bench control.
 * The receiver owns admission and starts the viewer on the UI thread. */
static enum openipc_result request_input(struct openipc_request *request)
{
    const struct openipc_receiver *rx = host->service_get(OPENIPC_SERVICE, OPENIPC_SERVICE_VERSION);
    struct openipc_input input;
    if (!openipc_read_input(&input)) return OPENIPC_UNAVAILABLE;
    *request = (struct openipc_request){
        .channel = input.channel, .width_mhz = input.width, .gain = 2,
        .diversity = true, .align_rx = true
    };
    return rx && rx->request ? rx->request(request) : OPENIPC_UNAVAILABLE;
}

static void commit_openipc(void *owner, void *box)
{
    (void)owner;
    if (!switched(box) || openipc_selected()) return;
    struct openipc_request request = {.channel = TUNE_DEFAULT, .width_mhz = 20};
    enum openipc_result result = request_input(&request);
    if (result != OPENIPC_ACCEPTED) notice(&request, result);
    OPENIPC_INFO(host, "OpenIPC selection ch=%u result=%d", result == OPENIPC_ACCEPTED && openipc_selected() ? openipc_selected_channel() : request.channel, result);
}

#if OPENIPC_BENCH
#include "bench_mode.h"
#endif

bool openipc_picker_enabled(void)
{
    return atomic_load(&enabled);
}

int openipc_picker_row(void *source)
{
    return list.built && source && list.source == source ? list.base : -1;
}

/* The check mark is local to this picker. Preserve the actual DJI aircraft
 * and its pairing, even while the OpenIPC source is selected. */
API int CURRENT(void *model)
{
    if (atomic_load(&enabled) && list.source && openipc_selected()) return list.base;
    count_fn original = ORIGINAL(CURRENT, count_fn);
    return original ? original(model) : -1;
}

API void PICK(void *model, int index)
{
    if (openipc_returning() || (openipc_acquiring() && !openipc_reselecting(model, index))) return;
    if (atomic_load(&enabled) && list.source) {
        enum selection result = openipc_select(&list, index);
        if (result == IGNORE) return;
        count_fn current = ORIGINAL(CURRENT, count_fn);
        bool back = index >= 0 && openipc_selected() && current && index == current(model);
        if (result == SELECT_OPENIPC || back) {
            if (pending) return;
            pending = true;
            if (display->ui_post(open_selected, back ? &list : NULL) != 0) {
                pending = false;
                notice(&(struct openipc_request){.channel = (openipc_selected() ? openipc_selected_channel() : TUNE_DEFAULT), .width_mhz = 20},
                       OPENIPC_BUSY);
                TG_LOG(host, TG_WARN, "UI queue busy, no receiver started");
            }
            return;
        }
        pending = false;
    }
    pick_fn original = ORIGINAL(PICK, pick_fn);
    if (original) original(model, index);
}
