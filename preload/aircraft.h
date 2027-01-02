/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef N3_OPENIPC_AIRCRAFT_H
#define N3_OPENIPC_AIRCRAFT_H

#include <stdbool.h>
#include <stdint.h>

enum openipc_page { PAGE_DJI, PAGE_SWITCH, PAGE_WAIT, PAGE_VIDEO, PAGE_GAP, PAGE_PLAYBACK };
void openipc_page(enum openipc_page next);
void openipc_dismiss_menu(void);
/* The observer samples the free video layer and the returned radio.
 * Only a fresh observation for this particular confirmation may commit. */
enum return_action { RETURN_WAIT, RETURN_COMMIT, RETURN_ABORT };
static inline enum return_action return_step(uint64_t started, uint64_t proof, uint64_t sampled,
                                              uint64_t now, bool restored, bool busy)
{
    if (!started || now - started >= 12000 || busy) return RETURN_ABORT;
    return started == proof && sampled >= started && now - sampled < 750 && restored
         ? RETURN_COMMIT : RETURN_WAIT;
}

/* The service, video plane and selected row can change independently.
 * Require fresh, consecutive observations after the previous input exits.
 * This window only applies to a handoff from another provider. */
struct input_ready { uint64_t since, last; };
static inline enum return_action acquire_step(struct input_ready *r, uint64_t started,
                                             uint64_t sampled, uint64_t now, bool released, bool busy)
{
    enum return_action action = return_step(started, started, sampled, now, released, busy);
    if (action != RETURN_COMMIT || now - sampled > 250) {
        *r = (struct input_ready){0};
        return action == RETURN_ABORT ? RETURN_ABORT : RETURN_WAIT;
    }
    if (!r->since || sampled - r->last > 250) r->since = sampled;
    r->last = sampled;
    return sampled - r->since >= 500 ? RETURN_COMMIT : RETURN_WAIT;
}
bool openipc_returning(void);
bool openipc_request_return(void);
void openipc_finish_return(bool ready);
void openipc_return_failed(void);
bool openipc_selected(void);
bool openipc_live(void);
bool openipc_tile_init(void);
unsigned openipc_selected_channel(void);
unsigned openipc_selected_width(void);
struct openipc_input { unsigned channel, width; };
bool openipc_read_input(struct openipc_input *input);
bool openipc_read_record_osd(bool *enabled);
void openipc_config_changed(int what);
bool openipc_save_input(struct openipc_input input);
void openipc_input_failed(unsigned channel, bool need_key);
void openipc_refresh_status(void);
void *openipc_status_item(enum openipc_page page, unsigned channel);
bool openipc_aircraft_busy(void);
uint64_t openipc_tune_session(void);
bool openipc_retune(struct openipc_input input);
bool openipc_tune_prompt(struct openipc_input input);
void openipc_reset_prompts(void);

/* Only the receiver may decide that hardware is available. This is a
 * nonblocking UI-thread service, not permission to switch a DJI aircraft. */
#define OPENIPC_SERVICE "openipc.receiver"
#define OPENIPC_SERVICE_VERSION 1
struct openipc_request {
    unsigned channel, width_mhz, gain;
    bool diversity, align_rx;
};
enum openipc_result { OPENIPC_ACCEPTED, OPENIPC_BUSY, OPENIPC_UNAVAILABLE, OPENIPC_NO_PICTURE,
                      OPENIPC_NEED_KEY, OPENIPC_WRONG_BAND, OPENIPC_RETURN_FAILED };
struct openipc_receiver {
    /* Copy the request before returning. Never wait for first video here. */
    enum openipc_result (*request)(const struct openipc_request *);
};

/* The data source is built on the UI thread. A displayed row is eligible
 * only for that enumeration, after it has successfully produced its tile. */
struct openipc_list {
    void *source;
    int base;
    bool built;
};
enum { OPENIPC_TABLE_MAX = 13 };
enum selection { KEEP_DJI, SELECT_OPENIPC, IGNORE };
bool openipc_picker_enabled(void);
int openipc_picker_row(void *source);
bool openipc_acquiring(void);
enum input_origin { INPUT_STOCK, INPUT_OTHER, INPUT_INVALID };
enum input_origin openipc_origin(void);
bool openipc_yield_previous(void);
bool openipc_reselecting(void *model, int row);
bool openipc_previous_idle(void);
void openipc_end_acquire(void);
bool openipc_forward_choice(bool ready);
static inline int openipc_size(struct openipc_list *list, void *source, int rows, bool ready)
{
    if (!ready || !source || rows <= 0 || rows > OPENIPC_TABLE_MAX) {
        *list = (struct openipc_list){.base = rows};
        return rows;
    }
    /* EW may query Size again while laying out a visible row. */
    if (list->source != source || list->base != rows)
        *list = (struct openipc_list){.source = source, .base = rows};
    return rows + 1;
}
static inline enum selection openipc_select(const struct openipc_list *list, int row)
{
    if (row == -1) return KEEP_DJI; /* the model's unselected value */
    if (row < -1) return IGNORE;
    if (row < list->base) return KEEP_DJI;
    if (row == list->base && list->source && list->built) return SELECT_OPENIPC;
    return IGNORE;
}
#endif
