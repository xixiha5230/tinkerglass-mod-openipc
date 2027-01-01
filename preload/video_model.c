/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* ZV300 01.00.0900. Supply an additional video source to the stock FPV
 * application. Keep its scene, VST, upgrade, focus and drawer conditions.
 * No changes to the aircraft, the remote, or the global auxiliary camera.
 * The native readout gets the measured video rate while our source plays. */
#define _GNU_SOURCE
#include <stdint.h>
#include <string.h>
#include "tg_sym.h"
#include "video_model.h"

struct ref { void *object, *get, *set; };
struct slot { void *object; void (*fn)(void *, void *); };
struct pairing {
    struct ref stream;
    struct slot observer;
    void *controller;
    void (*detach)(struct slot, struct ref, int);
    void (*on_video)(void *);
    void (*reload)(void *, void *);
    bool changed;
};
enum { ACTIVE_OUTLET = 0x248, INPUT = 0x30, SECOND = 0x48 };
static struct binding {
    const tg_host *host;
    void *source, *disconnected, *layer;
    struct ref original, combined;
    void (*update)(void *, uint8_t);
    void (*outlet)(void *, struct ref);
    void (*drop)(void *);
    int (*received)(void *);
    int (*active)(void *);
    int (*visible)(void *);
    void *debug, *downlink;
    int (*read_quality)(void *);
    void (*update_quality)(void *, int);
    int last_quality;
    int (*read_kbps)(void *);
    void (*update_kbps)(void *, int);
    int last_kbps;
    bool live, report, logged_rate, logged_quality;
    struct pairing pairing;
} b;

/* On this firmware ReloadToast uses the aircraft's link. The native
 * controller also exposes that same successful-link action separately.
 * Subscribe it to the extra video source. Leave the controller's own
 * observers, other notifications and real aircraft state intact. */
static void source_changed(void *source, void *sender)
{
    (void)sender;
    struct pairing *p = &b.pairing;
    if (!source || source != b.source || !p->controller) return;
    if (b.live && (b.received(source) & 1)) {
        if (p->changed) return;
        /* Only complete an active suggestion to reconnect. A stopped
         * timer may belong to an in-progress pairing or setup screen. */
        const unsigned char *timer = (const unsigned char *)p->controller + 0xf0;
        void *type = NULL;
        memcpy(&type, timer, sizeof type);
        if (!type || type != tg_sym("__vmt_CoreTimer") || timer[0x44] != 1) return;
        p->changed = true;
        p->on_video(p->controller);
    } else if (p->changed) {
        p->changed = false;
        p->reload(p->controller, source);
    }
}

static void observe_source(struct ref stream, void *(*get)(void *, void *), void (*hold)(void *))
{
    struct pairing p = {.stream = stream};
    void *key = tg_sym("DuPairinggPairing"), *type = tg_sym("__vmt_DuPairingPairing");
    struct slot (*slot)(void *, void (*)(void *, void *)) = tg_sym("EwNewSlot");
    void (*attach)(struct slot, struct ref, int) = tg_sym("EwAttachRefObserver");
    p.detach = tg_sym("EwDetachRefObserver");
    p.on_video = tg_sym("DuPairingPairing_hidePairingToast");
    p.reload = tg_sym("DuPairingPairing_ReloadToast");
    if (!key || !type || !slot || !attach || !p.detach || !p.on_video || !p.reload) return;
    p.controller = get(key, type);
    if (!p.controller) return;
    hold(p.controller);
    p.observer = slot(b.source, source_changed);
    b.pairing = p;
    attach(p.observer, stream, 0);
}

/* The firmware exports setters but no getters for the EW outlets. Read
 * only typed operands. Never search the heap or write object fields. */
static struct ref operand(const void *obj, unsigned offset)
{
    struct ref r = {0};
    if (obj) memcpy(&r, (const char *)obj + offset, sizeof r);
    return r;
}

static bool same(struct ref a, struct ref c)
{
    return a.object == c.object && a.get == c.get && a.set == c.set;
}

static void *as_condition(struct ref r, const char *type)
{
    void *vmt = NULL;
    if (!r.object || !r.get || !r.set ||
        r.get != tg_sym("MxConditionCondition_OnGetValue") ||
        r.set != tg_sym("MxConditionCondition__OnSetValue")) return NULL;
    memcpy(&vmt, r.object, sizeof vmt);
    return vmt && vmt == tg_sym(type) ? r.object : NULL;
}

/* The branch in DuFPVApplication is
 * VST-off AND (((FPV OR menu OR drawer) AND NOT connected) OR upgrade).
 * Only extend the input of this NOT. If DJI changes any of these types
 * the original expression remains in place and the viewer won't start. */
static void *video_condition(void *layer)
{
    void *scene = as_condition(operand(layer, ACTIVE_OUTLET), "__vmt_MxConditionAndCondition");
    void *upgrade = as_condition(operand(scene, SECOND), "__vmt_MxConditionOrCondition");
    void *fpv = as_condition(operand(upgrade, INPUT), "__vmt_MxConditionAndCondition");
    return as_condition(operand(fpv, SECOND), "__vmt_MxConditionNotCondition");
}

/* Read only at the two selection boundaries. Both OTG entries are
 * gated by Valid and the opposite accessory's Status. An active ADB cable
 * does not tell us either value. Do not instantiate OtgManager or toggle
 * USB in an attempt to refresh a missing boot notification. */
static void report_otg(const tg_host *host, const char *stage)
{
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    void *key = tg_sym("DeviceOTGgState"), *type = tg_sym("__vmt_DeviceOTGState");
    int (*status)(void *) = tg_sym("DeviceOTGState_OnGetStatus");
    unsigned char (*valid)(void *) = tg_sym("DeviceOTGState_OnGetValid");
    void **instance = tg_sym("_ZN10OtgManager9mInstanceE");
    void *state = get && key && type ? get(key, type) : NULL;
    if (state && valid && status)
        TG_LOG(host, TG_INFO, "OpenIPC OTG at=%s valid=%d status=%d manager=%d",
               stage, valid(state), status(state), instance ? !!__atomic_load_n(instance, __ATOMIC_ACQUIRE) : -1);
}

bool openipc_bind_video(const tg_host *host)
{
    if (!host || b.source) return false;
    struct binding m = {.host = host};
    m.layer = openipc_background();
    m.disconnected = video_condition(m.layer);
    m.original = operand(m.disconnected, INPUT);
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    void *(*make)(void *, uintptr_t) = tg_sym("EwNewObjectIndirect");
    void (*hold)(void *) = tg_sym("EwLockObject");
    m.drop = tg_sym("EwUnlockObject");
    struct ref (*reference)(void *, void *, void *) = tg_sym("EwNewRef");
    struct ref (*either)(void *, struct ref, struct ref) = tg_sym("MxConditionCond_Or");
    m.outlet = tg_sym("MxConditionUnaryCondition_OnSetOutlet");
    m.update = tg_sym("DeviceMediaServiceAuxiliaryLiveview_Update_StreamReceived");
    m.received = tg_sym("DeviceMediaServiceAuxiliaryLiveview_OnGetStreamReceived");
    m.active = tg_sym("MxLayerLayer_OnGetActive");
    m.visible = tg_sym("CoreGroup_OnGetVisible");
    void *write_ref = tg_sym("DeviceMediaServiceAuxiliaryLiveview_OnSetStreamReceived");
    void *stream_type = tg_sym("__vmt_DeviceMediaServiceAuxiliaryLiveview");
    void *status_id = tg_sym("DuOSDgCommonStatus"), *status_type = tg_sym("__vmt_DuOSDCommonStatus");
    void *cond_id = tg_sym("MxConditiongCond"), *cond_type = tg_sym("__vmt_MxConditionCond");
    if (!m.disconnected || !get || !make || !hold || !m.drop || !reference || !either ||
        !m.outlet || !m.update || !m.received || !write_ref || !stream_type ||
        !cond_id || !cond_type || !status_id || !status_type || !m.active || !m.visible) {
        TG_LOG(host, TG_WARN, "OpenIPC video model unavailable layer=%d branch=%d",
               !!m.layer, !!m.disconnected);
        return false;
    }
    void *factory = get(cond_id, cond_type);
    void *status = get(status_id, status_type);
    if (!factory || !status || !m.original.get || !m.original.set ||
        m.original.object != status ||
        m.original.get != tg_sym("DuOSDCommonStatus_OnGetIsUavConnectedProp") ||
        m.original.set != tg_sym("DuOSDCommonStatus_OnSetIsUavConnectedProp")) {
        TG_LOG(host, TG_WARN, "OpenIPC unknown FPV video binding");
        return false;
    }
    m.source = make(stream_type, 0);
    if (!m.source) return false;
    hold(m.source);
    struct ref stream = reference(m.source, m.received, write_ref);
    m.combined = either(factory, m.original, stream);
    if (!as_condition(m.combined, "__vmt_MxConditionOrCondition")) {
        m.drop(m.source);
        return false;
    }
    /* DeviceVTDebug_Update_BitRate is the local telemetry input for
     * both layouts. OnSetBitRate would issue a device command. */
    void *debug_id = tg_sym("DeviceVTgDebug"), *debug_type = tg_sym("__vmt_DeviceVTDebug");
    m.read_kbps = tg_sym("DeviceVTDebug_OnGetBitRate");
    m.update_kbps = tg_sym("DeviceVTDebug_Update_BitRate");
    if (debug_id && debug_type && m.read_kbps && m.update_kbps) {
        m.debug = get(debug_id, debug_type);
        if (m.debug) hold(m.debug);
    }
    void *signal_id = tg_sym("DeviceVTgSignalQuality");
    void *signal_type = tg_sym("__vmt_DeviceVTSignalQuality");
    m.read_quality = tg_sym("DeviceVTSignalQuality_OnGetDown");
    m.update_quality = tg_sym("DeviceVTSignalQuality_Update_Down");
    if (signal_id && signal_type && m.read_quality && m.update_quality) {
        m.downlink = get(signal_id, signal_type);
        if (m.downlink) hold(m.downlink);
    }
    hold(m.layer);
    hold(m.disconnected);
    hold(m.combined.object);
    m.outlet(m.disconnected, m.combined);
    b = m;
    if (!same(operand(m.disconnected, INPUT), m.combined)) {
        openipc_unbind_video();
        return false;
    }
    observe_source(stream, get, hold);
    report_otg(host, "select");
    return true;
}

/* Only take over an idle zero value. Relinquish a reading replaced by
 * another source. Never restore stale telemetry or update the RC uplink. */
static bool publish(void *model, int (*get)(void *), void (*update)(void *, int),
                    int *previous, int value)
{
    if (!model || (!value && !*previous)) return false;
    int current = get(model);
    if (current && current != *previous) {
        *previous = 0;
        return false;
    }
    if (current != value) update(model, value);
    *previous = value;
    return true;
}

void openipc_video_rate(unsigned kbps, unsigned quality)
{
    if ((!b.live && (kbps || quality)) || kbps > 200000 || quality > 100) return;
    if (publish(b.debug, b.read_kbps, b.update_kbps, &b.last_kbps, (int)kbps) &&
        kbps && !b.logged_rate) {
        b.logged_rate = true;
        TG_LOG(b.host, TG_INFO, "OpenIPC HEVC kbps=%u stock=%d", kbps, b.read_kbps(b.debug));
    }
    if (publish(b.downlink, b.read_quality, b.update_quality, &b.last_quality, (int)quality) &&
        quality && !b.logged_quality) {
        b.logged_quality = true;
        TG_LOG(b.host, TG_INFO, "OpenIPC WFB quality=%u HD=%d", quality, b.read_quality(b.downlink));
    }
}

void openipc_video_state(bool receiving)
{
    if (!b.source) return;
    if (!receiving) openipc_video_rate(0, 0);
    if (b.live != receiving) {
        b.live = receiving;
        b.update(b.source, receiving);
        b.report = true;
    } else if (b.report) {
        /* EW delivers property notifications asynchronously. Read back
         * once after the transition, never modify visibility or focus. */
        b.report = false;
        TG_LOG(b.host, TG_INFO, "OpenIPC stream=%d background_active=%d visible=%d",
               b.received(b.source) & 1, b.active(b.layer) & 1, b.visible(b.layer) & 1);
    }
}

void openipc_unbind_video(void)
{
    if (!b.source) return;
    openipc_video_state(false);
    report_otg(b.host, "release");
    if (b.debug) b.drop(b.debug);
    if (b.downlink) b.drop(b.downlink);
    struct pairing *p = &b.pairing;
    if (p->controller) {
        p->detach(p->observer, p->stream, 0);
        /* The stream notification can still be queued on a fast exit. */
        source_changed(b.source, NULL);
        b.drop(p->controller);
    }
    if (same(operand(b.disconnected, INPUT), b.combined))
        b.outlet(b.disconnected, b.original);
    b.drop(b.combined.object);
    b.drop(b.disconnected);
    b.drop(b.layer);
    b.drop(b.source);
    b = (struct binding){0};
}
