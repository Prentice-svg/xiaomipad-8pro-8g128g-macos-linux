/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "AudioSequence.h"
#include "Sm8750Gpr.h"

#define UNDO_TOKEN 0x100u

void ar_seq_init(ArSeq *s, const ArStep *steps, unsigned count, uint32_t port, uint32_t prm_port, uint32_t token_base, void *context)
{
    for (unsigned i = 0; i < sizeof *s; ++i) ((uint8_t *)s)[i] = 0;
    s->steps = steps; s->count = count; s->port = port; s->prm_port = prm_port; s->token_base = token_base; s->context = context;
    s->state = ArSeqIdle; s->failed_step = -1; s->timed_out_step = -1;
}

const char *ar_seq_step_name(const ArSeq *s, int step)
{
    return step >= 0 && (unsigned)step < s->count && s->steps[step].name ? s->steps[step].name : "none";
}

/* Undo the steps done (and the one that got no answer: the DSP may have run it), last first. */
static void unwind(ArSeq *s, int error)
{
    if (!s->error) s->error = error;
    s->undo_next = s->done + (s->timed_out_step >= 0 && (unsigned)s->timed_out_step == s->done ? 1u : 0u);
    if (s->undo_next > s->count) s->undo_next = s->count;
    s->state = ArSeqUnwinding;
}

static void fail(ArSeq *s, int error)
{
    if (s->failed_step < 0) s->failed_step = (int)s->done;
    unwind(s, error);
}

static uint32_t send(ArSeq *s, uint32_t n, uint32_t token, uint32_t opcode, int answer, int prm, int undo)
{
    s->pending_token = token; s->pending_opcode = opcode; s->pending_answer = answer; s->pending_undo = undo;
    s->pending_port = prm ? s->prm_port : s->port;
    s->state = ArSeqWaiting;
    return n;
}

uint32_t ar_seq_next(ArSeq *s, uint8_t *out, uint32_t capacity)
{
    for (;;) {
        if (s->state == ArSeqIdle) {
            if (s->done == s->count) {s->state = ArSeqUp; return 0;}
            const ArStep *st = &s->steps[s->done];
            if (!st->build) {
                if (st->local) {
                    int result = st->local(s);
                    if (result == ArLocalPending) {s->local_pending = 1; return 0;}
                    s->local_pending = 0;
                    s->locals++;
                    /* A failed or aborted local action may have partially powered the hardware. */
                    if (result || s->error) {
                        s->timed_out_step = (int)s->done;
                        fail(s, result ? ArSeqErrLocal : s->error);
                        continue;
                    }
                }
                s->done++;
                continue;
            }
            const uint32_t token = s->token_base + s->done;
            const uint32_t n = st->build(s, out, capacity, token);
            if (!n) {fail(s, ArSeqErrBuild); continue;}
            return send(s, n, token, st->opcode, st->answer, st->prm, 0);
        }
        if (s->state == ArSeqUnwinding) {
            if (!s->undo_next) {s->state = s->error ? ArSeqFailed : ArSeqDown; return 0;}
            const unsigned i = --s->undo_next;
            const ArStep *st = &s->steps[i];
            if (st->undo_local) {
                int result = st->undo_local(s);
                if (result == ArLocalPending) {s->undo_next++; return 0;}
                s->locals++;
                if (result) s->undo_errors++;
                continue;
            }
            if (!st->undo || s->dsp_down) continue;
            const uint32_t token = s->token_base + UNDO_TOKEN + i;
            const uint32_t n = st->undo(s, out, capacity, token);
            if (!n) continue;   /* nothing to undo (e.g. no handle was ever returned) */
            return send(s, n, token, st->undo_opcode, st->undo_answer, st->prm, 1);
        }
        return 0;
    }
}

int ar_seq_receive(ArSeq *s, const uint8_t *in, uint32_t length)
{
    ArAnswer a;
    const int kind = ar_parse(in, length, &a);
    if (s->state != ArSeqWaiting || kind <= 0 || a.dst_port != s->pending_port || a.src_domain != GPR_DOMAIN_ADSP ||
        a.token != s->pending_token) {
        s->ignored++;
        return ArSeqIgnored;
    }
    uint32_t status;
    int error = ArSeqOk;
    if (kind == ArBasicResult) {
        if (a.result_opcode != s->pending_opcode) {s->ignored++; return ArSeqIgnored;}
        status = a.status;
        if (!status && s->pending_answer != ArBasicResult) error = ArSeqErrAnswer;   /* "done" without the handle or state asked for */
    } else if (kind != s->pending_answer) {
        s->ignored++;
        return ArSeqIgnored;
    } else if (kind == ArPrmDone) {
        uint32_t expected = s->pending_opcode == AR_OP_PRM_RELEASE ? AR_OP_PRM_RELEASE_DONE : AR_OP_PRM_REQUEST_DONE;
        if (a.opcode != expected) {s->ignored++; return ArSeqIgnored;}
        status = a.status;
    } else if (kind == ArMapped) {
        status = 0;
        if (!a.handle) error = ArSeqErrAnswer;
    } else if (kind == ArGetCfgDone) {
        status = a.status;
    } else if (kind == ArFrameworkState) {
        status = a.status;
        if (status != 1) error = ArSeqErrAnswer;   /* not ready */
        else status = 0;
    } else {
        status = a.status;
    }
    if (status && !error) error = ArSeqErrStatus;
    s->answers++;
    s->last_status = kind == ArFrameworkState ? a.status : status;
    s->last_opcode = s->pending_opcode;
    if (s->pending_undo) {
        if (error) s->undo_errors++;
        s->state = ArSeqUnwinding;
        return error ? ArSeqError : ArSeqAdvanced;
    }
    if (!error && s->done < s->count && s->steps[s->done].on_answer) {
        if (s->steps[s->done].on_answer(s, &a) != 0) error = ArSeqErrAnswer;
    }
    if (error) {s->error_status = s->last_status; fail(s, error); return ArSeqError;}
    if (kind == ArMapped) {
        if (s->done < s->count && s->steps[s->done].oob_map) s->oob_handle = a.handle;
        else s->handle = a.handle;
    }
    s->done++;
    s->state = ArSeqIdle;
    return ArSeqAdvanced;
}

void ar_seq_timeout(ArSeq *s)
{
    if (s->state != ArSeqWaiting) return;
    s->timeouts++;
    if (s->pending_undo) {s->undo_errors++; s->state = ArSeqUnwinding; return;}
    s->timed_out_step = (int)s->done;
    fail(s, ArSeqErrTimeout);
}

void ar_seq_abort(ArSeq *s, int error, int dsp_down)
{
    if (s->state == ArSeqDown || s->state == ArSeqFailed) return;
    if (dsp_down) s->dsp_down = 1;
    if (!error) error = ArSeqErrAbort;
    if (s->state == ArSeqIdle && s->local_pending) {
        if (!s->error) s->error = error;
        return;  /* Finish the in-flight local action before its reverse action. */
    }
    if (s->state == ArSeqUnwinding || (s->state == ArSeqWaiting && s->pending_undo)) {
        if (!s->error) s->error = error;
        if (s->state == ArSeqWaiting && dsp_down) s->state = ArSeqUnwinding;   /* no answer will come */
        return;
    }
    if (s->state == ArSeqWaiting) s->timed_out_step = (int)s->done;   /* in flight: it may have run */
    if (s->state == ArSeqUp) {s->failed_step = -1; unwind(s, error); return;}
    fail(s, error);
}

void ar_seq_stop(ArSeq *s)
{
    if (s->state != ArSeqUp) {ar_seq_abort(s, ArSeqErrAbort, 0); return;}
    unwind(s, ArSeqOk);
}

void ar_seq_init_cleanup(ArSeq *s, const ArStep *steps, unsigned count, uint32_t port, uint32_t prm_port, uint32_t token_base,
                         void *context, uint32_t handle)
{
    ar_seq_init(s, steps, count, port, prm_port, token_base, context);
    s->handle = handle;
    s->done = s->undo_next = count;
    s->state = ArSeqUnwinding;
}

/* -------------------------------------------------------------------------------------------------- the playbacks' plans */
static const ArPlaybackPlan *plan(const ArSeq *s) {return (const ArPlaybackPlan *)s->context;}
static const ArPlayback *graph(const ArSeq *s) {return plan(s)->graph;}
static uint32_t clock_on(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_clock(o, c, s->prm_port, t, AR_CLK_SEC_TDM_IBIT, AR_TDM_BIT_CLOCK);}
static uint32_t clock_off(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_clock(o, c, s->prm_port, t, AR_CLK_SEC_TDM_IBIT, 0);}
static uint32_t open_dev(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_playback_device(o, c, s->port, t, graph(s));}
static uint32_t close_dev(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_CLOSE, graph(s)->device);}
static uint32_t dev_log(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_device_logger(o, c, s->port, t, graph(s));}
static uint32_t dev_mfc(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_playback_mfc(o, c, s->port, t, graph(s), &plan(s)->device);}
static uint32_t dev_tdm(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_speaker_tdm(o, c, s->port, t, &plan(s)->tdm, &plan(s)->device);}
static uint32_t dev_dp(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_display_sink(o, c, s->port, t, &plan(s)->device);}
static uint32_t open_str(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_playback_stream(o, c, s->port, t, graph(s));}
static uint32_t close_str(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_CLOSE, graph(s)->stream);}
static uint32_t str_shmem(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_playback_shmem(o, c, s->port, t, graph(s), &plan(s)->stream);}
static uint32_t str_pcm(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_playback_stream(o, c, s->port, t, graph(s), &plan(s)->stream);}
static uint32_t str_log(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_playback_logger(o, c, s->port, t, graph(s));}
static uint32_t map(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t)
{
    const ArPlaybackPlan *p = plan(s);
    uint64_t address;
    if (p->buffer_phys % 4096u || ar_dsp_address(p->buffer_phys, p->stream_id, &address)) return 0;   /* not DSP-addressable */
    return ar_map(o, c, s->port, t, address, p->buffer_bytes);
}
static uint32_t unmap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return s->handle ? ar_unmap(o, c, s->port, t, s->handle) : 0;}
static uint32_t prep_dev(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_PREPARE, graph(s)->device);}
static uint32_t prep_str(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_PREPARE, graph(s)->stream);}
static uint32_t start_dev(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_START, graph(s)->device);}
static uint32_t stop_dev(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_STOP, graph(s)->device);}
static uint32_t start_str(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_START, graph(s)->stream);}
static uint32_t stop_str(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_STOP, graph(s)->stream);}
static int sink_on(const ArSeq *s) {const ArPlaybackPlan *p = plan(s); return p->sink_on ? p->sink_on(p->owner) : -1;}
static int sink_off(const ArSeq *s) {const ArPlaybackPlan *p = plan(s); return p->sink_off ? p->sink_off(p->owner) : -1;}

#define CMD(name, b, op, ans) name, b, op, ans, 0
#define UNDO(b, op, ans) b, op, ans, 0
#define NOUNDO 0, 0, 0, 0
#define GRAPH_STEPS(open_name, mfc_name, sink_name, sink_config) \
    {CMD(open_name, open_dev, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_dev, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("device logger", dev_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD(mfc_name, dev_mfc, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD(sink_name, sink_config, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("open playback stream graph", open_str, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_str, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("stream shared memory format", str_shmem, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("stream decoder and converter", str_pcm, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("stream logger", str_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("map the period buffer", map, AR_OP_MEM_MAP, ArMapped), UNDO(unmap, AR_OP_MEM_UNMAP, ArBasicResult), 0, 0, 0}, \
    {CMD("prepare device", prep_dev, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("prepare stream", prep_str, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}
#define START_STEPS(device_name) \
    {CMD(device_name, start_dev, AR_OP_GRAPH_START, ArBasicResult), UNDO(stop_dev, AR_OP_GRAPH_STOP, ArBasicResult), 0, 0, 0}, \
    {CMD("start stream", start_str, AR_OP_GRAPH_START, ArBasicResult), UNDO(stop_str, AR_OP_GRAPH_STOP, ArBasicResult), 0, 0, 0}
#define SINK_STEP(name) {name, 0, 0, 0, sink_on, 0, 0, 0, sink_off, 0, 0, 0}
#define SPEAKER_GRAPH_STEPS \
    GRAPH_STEPS("open speaker device graph", "device MFC 4 x 32-bit FL FR LS RS", "device TDM interface", dev_tdm), \
    START_STEPS("start device (bit clock runs)"), SINK_STEP("amplifiers on")

static const ArStep kSpeaker[] = {
    {CMD("tdm bit clock 6.144 MHz", clock_on, AR_OP_PRM_REQUEST, ArPrmDone), UNDO(clock_off, AR_OP_PRM_RELEASE, ArPrmDone), 1, 0, 0},
    SPEAKER_GRAPH_STEPS,
};

static const ArStep kSpeakerHoldClock[] = {
    {CMD("tdm bit clock 6.144 MHz", clock_on, AR_OP_PRM_REQUEST, ArPrmDone), NOUNDO, 1, 0, 0},
    SPEAKER_GRAPH_STEPS,
};

/* The bit clock an earlier session held, released at this close. */
static const ArStep kSpeakerReleaseHeld[] = {
    {"tdm bit clock 6.144 MHz (held)", 0, 0, 0, 0, UNDO(clock_off, AR_OP_PRM_RELEASE, ArPrmDone), 1, 0, 0},
    SPEAKER_GRAPH_STEPS,
};

static const ArStep kDisplay[] = {
    GRAPH_STEPS("open display device graph", "device MFC 2 x 24-bit", "device DisplayPort interface", dev_dp),
    SINK_STEP("DisplayPort sound on"),
    START_STEPS("start device"),
};

/* -------------------------------------------------------------------------------------------------- Project-SunUEFI phases 1-2 speaker steps */
static ArPlaybackPlan *plan_mut(const ArSeq *s) {return (ArPlaybackPlan *)s->context;}
static uint32_t open_dev_prot(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_speaker_protected_device(o, c, s->port, t);}
static uint32_t close_dev_vi(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_CLOSE, AR_SG_SPEAKER_VI_TX);}
static uint32_t dev_tdm_tx(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_speaker_tdm_tx(o, c, s->port, t, &plan(s)->tdm, &plan(s)->device);}
static uint32_t map_spk_oob(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t)
{
    const ArPlaybackPlan *p = plan(s);
    uint64_t address;
    if (!p->oob_virt || !p->oob_bytes || p->oob_phys % 4096u || ar_dsp_address(p->oob_phys, p->stream_id, &address)) return 0;
    return ar_map(o, c, s->port, t, address, p->oob_bytes);
}
static uint32_t unmap_oob(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return s->oob_handle ? ar_unmap(o, c, s->port, t, s->oob_handle) : 0;}
static uint32_t send_spk_oob(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t, const uint8_t *src, uint32_t len)
{
    ArPlaybackPlan *p = plan_mut(s);
    uint64_t address;
    if (!src || !len || len > p->oob_bytes || !s->oob_handle || !p->oob_virt ||
        ar_dsp_address(p->oob_phys, p->stream_id, &address)) return 0;
    uint8_t *dst = (uint8_t *)p->oob_virt;
    for (uint32_t i = 0; i < len; ++i) dst[i] = src[i];
    if (p->oob_clean) p->oob_clean(dst, len);
    p->oob_last_bytes = len;
    return ar_set_cfg_oob(o, c, s->port, t, address, s->oob_handle, len);
}
static int check_spk_oob(ArSeq *s, const ArAnswer *a)
{
    (void)a;
    const ArPlaybackPlan *p = plan(s);
    if (!p->oob_virt || !p->oob_last_bytes) return -1;
    if (p->oob_invalidate) p->oob_invalidate(p->oob_virt, p->oob_last_bytes);
    return ar_check_cfg_oob_status((const uint8_t *)p->oob_virt, p->oob_last_bytes);
}
static uint32_t spk_tdm_rx_extra(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_spk_oob(s, o, c, t, plan(s)->tdm_rx_extra, plan(s)->tdm_rx_extra_bytes);}
static uint32_t spk_tdm_tx_extra(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_spk_oob(s, o, c, t, plan(s)->tdm_tx_extra, plan(s)->tdm_tx_extra_bytes);}
static uint32_t spk_fsm_rx_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_spk_oob(s, o, c, t, plan(s)->fsm_rx_cfg, plan(s)->fsm_rx_cfg_bytes);}
static uint32_t spk_fsm_tx_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_spk_oob(s, o, c, t, plan(s)->fsm_tx_cfg, plan(s)->fsm_tx_cfg_bytes);}
static uint32_t spk_fsm_re25_set(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_foursemi_re25_packet(o, c, s->port, t, plan(s)->re25);}
static uint32_t spk_fsm_re25_get(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_get_cfg_inband(o, c, s->port, t, AR_IID_SPK_FSM_RX, AR_FSM_RE25, 36u);}
static int spk_fsm_re25_check(ArSeq *s, const ArAnswer *a) {return ar_foursemi_verify_re25_reply(a->cfg_data, a->cfg_bytes, plan(s)->re25);}
static uint32_t spk_fsm_bsg_get(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_get_cfg_inband(o, c, s->port, t, AR_IID_SPK_FSM_RX, AR_FSM_BSG_CFG, 32u);}
static int spk_fsm_bsg_check(ArSeq *s, const ArAnswer *a)
{
    ArFsmBsgConfig cfg;
    if (ar_foursemi_parse_bsg_reply(a->cfg_data, a->cfg_bytes, &cfg)) return -1;
    ArPlaybackPlan *p = plan_mut(s);
    p->bsg_interval_ms = cfg.interval_ms;
    p->bsg_voltage_step_uv = cfg.voltage_step_uv;
    return 0;
}
static uint32_t spk_fsm_batt_init(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t)
{
    const ArPlaybackPlan *p = plan(s);
    return ar_foursemi_battery_packet(o, c, s->port, t, p->battery_uv, p->battery_has_temp, p->battery_temp_deci_c);
}
static int spk_fsm_prot_ok(ArSeq *s, const ArAnswer *a)
{
    (void)a;
    plan_mut(s)->prot_verified = 1;
    return 0;
}
static uint32_t open_str_dap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_speaker_dap_stream(o, c, s->port, t);}
static uint32_t spk_dap_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_spk_oob(s, o, c, t, plan(s)->dap_cfg, plan(s)->dap_cfg_bytes);}
static int spk_dap_ok(ArSeq *s, const ArAnswer *a)
{
    if (check_spk_oob(s, a)) return -1;
    plan_mut(s)->dap_ready = 1;
    return 0;
}
static uint32_t prep_dev_vi(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_PREPARE, AR_SG_SPEAKER_VI_TX);}
static uint32_t start_dev_vi(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_START, AR_SG_SPEAKER_VI_TX);}
static uint32_t stop_dev_vi(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_STOP, AR_SG_SPEAKER_VI_TX);}

#define STEP_OOB_MAP {CMD("map config OOB buffer", map_spk_oob, AR_OP_MEM_MAP, ArMapped), UNDO(unmap_oob, AR_OP_MEM_UNMAP, ArBasicResult), 0, 1, 0}
#define STEP_PROT_DEVICE \
    {CMD("open speaker protected device+VI", open_dev_prot, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_dev, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("device TDM TX VI source", dev_tdm_tx, AR_OP_SET_CFG, ArBasicResult), UNDO(close_dev_vi, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("device logger", dev_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("device MFC 4 x 32-bit FL FR LS RS", dev_mfc, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("device TDM sink interface", dev_tdm, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    STEP_OOB_MAP, \
    {CMD("TDM RX extra config (OOB)", spk_tdm_rx_extra, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, check_spk_oob}, \
    {CMD("TDM TX extra config (OOB)", spk_tdm_tx_extra, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, check_spk_oob}, \
    {CMD("FourSemi RX calibration (OOB)", spk_fsm_rx_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, check_spk_oob}, \
    {CMD("FourSemi TX calibration (OOB)", spk_fsm_tx_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, check_spk_oob}, \
    {CMD("FourSemi Re25 set", spk_fsm_re25_set, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("FourSemi Re25 verify", spk_fsm_re25_get, AR_OP_GET_CFG, ArGetCfgDone), NOUNDO, 0, 0, spk_fsm_re25_check}, \
    {CMD("FourSemi BSG config read", spk_fsm_bsg_get, AR_OP_GET_CFG, ArGetCfgDone), NOUNDO, 0, 0, spk_fsm_bsg_check}, \
    {CMD("FourSemi battery init", spk_fsm_batt_init, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, spk_fsm_prot_ok}
#define STEP_DAP_STREAM \
    {CMD("open playback stream (DAP)", open_str_dap, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_str, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("stream shared memory format", str_shmem, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("stream decoder and converter", str_pcm, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("stream logger", str_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("Dolby DAP calibration (OOB)", spk_dap_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, spk_dap_ok}
#define STEP_PLAIN_DEVICE \
    {CMD("open speaker device graph", open_dev, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_dev, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("device logger", dev_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("device MFC 4 x 32-bit FL FR LS RS", dev_mfc, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("device TDM interface", dev_tdm, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    STEP_OOB_MAP
#define STEP_PLAIN_STREAM \
    {CMD("open playback stream graph", open_str, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_str, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("stream shared memory format", str_shmem, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("stream decoder and converter", str_pcm, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("stream logger", str_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}
#define STEP_TAIL_PROT \
    {CMD("map the period buffer", map, AR_OP_MEM_MAP, ArMapped), UNDO(unmap, AR_OP_MEM_UNMAP, ArBasicResult), 0, 0, 0}, \
    {CMD("prepare device", prep_dev, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("prepare VI TX device", prep_dev_vi, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("prepare stream", prep_str, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("start device (bit clock runs)", start_dev, AR_OP_GRAPH_START, ArBasicResult), UNDO(stop_dev, AR_OP_GRAPH_STOP, ArBasicResult), 0, 0, 0}, \
    {CMD("start VI TX device", start_dev_vi, AR_OP_GRAPH_START, ArBasicResult), UNDO(stop_dev_vi, AR_OP_GRAPH_STOP, ArBasicResult), 0, 0, 0}, \
    {CMD("start stream", start_str, AR_OP_GRAPH_START, ArBasicResult), UNDO(stop_str, AR_OP_GRAPH_STOP, ArBasicResult), 0, 0, 0}, \
    SINK_STEP("amplifiers on")
#define STEP_TAIL_PLAIN \
    {CMD("map the period buffer", map, AR_OP_MEM_MAP, ArMapped), UNDO(unmap, AR_OP_MEM_UNMAP, ArBasicResult), 0, 0, 0}, \
    {CMD("prepare device", prep_dev, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("prepare stream", prep_str, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}, \
    START_STEPS("start device (bit clock runs)"), SINK_STEP("amplifiers on")

#define DEFINE_SPK_TABLE(name, dev, str, tail) \
    static const ArStep name[] = { \
        {CMD("tdm bit clock 6.144 MHz", clock_on, AR_OP_PRM_REQUEST, ArPrmDone), UNDO(clock_off, AR_OP_PRM_RELEASE, ArPrmDone), 1, 0, 0}, \
        dev, str, tail \
    }; \
    static const ArStep name##Hold[] = { \
        {CMD("tdm bit clock 6.144 MHz", clock_on, AR_OP_PRM_REQUEST, ArPrmDone), NOUNDO, 1, 0, 0}, \
        dev, str, tail \
    }; \
    static const ArStep name##Rel[] = { \
        {"tdm bit clock 6.144 MHz (held)", 0, 0, 0, 0, UNDO(clock_off, AR_OP_PRM_RELEASE, ArPrmDone), 1, 0, 0}, \
        dev, str, tail \
    }

DEFINE_SPK_TABLE(kSpkProtDap, STEP_PROT_DEVICE, STEP_DAP_STREAM, STEP_TAIL_PROT);
DEFINE_SPK_TABLE(kSpkProtOnly, STEP_PROT_DEVICE, STEP_PLAIN_STREAM, STEP_TAIL_PROT);
DEFINE_SPK_TABLE(kSpkDapOnly, STEP_PLAIN_DEVICE, STEP_DAP_STREAM, STEP_TAIL_PLAIN);

static const ArStep *pick_held(const ArStep *base, unsigned base_n, const ArStep *hold, unsigned hold_n,
                               const ArStep *rel, unsigned rel_n, int already, int keep, unsigned *count)
{
    if (already && keep) {*count = base_n - 1u; return base + 1;}
    if (already) {*count = rel_n; return rel;}
    if (keep) {*count = hold_n; return hold;}
    *count = base_n;
    return base;
}

const ArStep *ar_speaker_tuned_steps(int has_prot, int has_dap, int clock_already_on, int keep_clock_on, unsigned *count)
{
    if (has_prot && has_dap)
        return pick_held(kSpkProtDap, sizeof kSpkProtDap / sizeof kSpkProtDap[0],
                         kSpkProtDapHold, sizeof kSpkProtDapHold / sizeof kSpkProtDapHold[0],
                         kSpkProtDapRel, sizeof kSpkProtDapRel / sizeof kSpkProtDapRel[0],
                         clock_already_on, keep_clock_on, count);
    if (has_prot)
        return pick_held(kSpkProtOnly, sizeof kSpkProtOnly / sizeof kSpkProtOnly[0],
                         kSpkProtOnlyHold, sizeof kSpkProtOnlyHold / sizeof kSpkProtOnlyHold[0],
                         kSpkProtOnlyRel, sizeof kSpkProtOnlyRel / sizeof kSpkProtOnlyRel[0],
                         clock_already_on, keep_clock_on, count);
    if (has_dap)
        return pick_held(kSpkDapOnly, sizeof kSpkDapOnly / sizeof kSpkDapOnly[0],
                         kSpkDapOnlyHold, sizeof kSpkDapOnlyHold / sizeof kSpkDapOnlyHold[0],
                         kSpkDapOnlyRel, sizeof kSpkDapOnlyRel / sizeof kSpkDapOnlyRel[0],
                         clock_already_on, keep_clock_on, count);
    return ar_speaker_steps_held(clock_already_on, keep_clock_on, count);
}

const ArStep *ar_display_steps(unsigned *count)
{
    *count = sizeof kDisplay / sizeof kDisplay[0];
    return kDisplay;
}

const ArStep *ar_speaker_steps(unsigned *count)
{
    *count = sizeof kSpeaker / sizeof kSpeaker[0];
    return kSpeaker;
}

const ArStep *ar_speaker_steps_held(int clock_already_on, int keep_clock_on, unsigned *count)
{
    if (clock_already_on && keep_clock_on) {
        *count = sizeof kSpeaker / sizeof kSpeaker[0] - 1u;
        return kSpeaker + 1;
    }
    if (clock_already_on) {
        *count = sizeof kSpeakerReleaseHeld / sizeof kSpeakerReleaseHeld[0];
        return kSpeakerReleaseHeld;
    }
    if (keep_clock_on) {
        *count = sizeof kSpeakerHoldClock / sizeof kSpeakerHoldClock[0];
        return kSpeakerHoldClock;
    }
    return ar_speaker_steps(count);
}

void ar_speaker_defaults(ArPlaybackPlan *p)
{
    for (unsigned i = 0; i < sizeof *p; ++i) ((uint8_t *)p)[i] = 0;
    p->graph = &ar_speaker;
    ar_sm8750_tdm(&p->tdm);
    p->stream.rate = 48000; p->stream.bits = 16; p->stream.channels = 4;
    p->device.rate = 48000; p->device.bits = 32; p->device.channels = PIANO_AUDIO_TDM_SLOTS;
    p->stream_id = 0x1001;
}

void ar_display_defaults(ArPlaybackPlan *p)
{
    for (unsigned i = 0; i < sizeof *p; ++i) ((uint8_t *)p)[i] = 0;
    p->graph = &ar_display;
    p->stream.rate = 48000; p->stream.bits = 24; p->stream.channels = 2;
    p->device = p->stream;
    p->stream_id = 0x1001;
}

static uint32_t macro_on(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_vote(o, c, s->prm_port, t, AR_HW_MACRO, 1);}
static uint32_t macro_off(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_vote(o, c, s->prm_port, t, AR_HW_MACRO, 0);}
static uint32_t dcodec_on(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_vote(o, c, s->prm_port, t, AR_HW_DCODEC, 1);}
static uint32_t dcodec_off(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_vote(o, c, s->prm_port, t, AR_HW_DCODEC, 0);}
static uint32_t va_mclk_on(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_clock(o, c, s->prm_port, t, AR_CLK_TX_CORE_MCLK, AR_VA_MCLK_HZ);}
static uint32_t va_mclk_off(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_prm_clock(o, c, s->prm_port, t, AR_CLK_TX_CORE_MCLK, 0);}

#define VA_STEPS \
    {CMD("LPASS macro vote", macro_on, AR_OP_PRM_REQUEST, ArPrmDone), UNDO(macro_off, AR_OP_PRM_RELEASE, ArPrmDone), 1, 0, 0}, \
    {CMD("LPASS digital codec vote", dcodec_on, AR_OP_PRM_REQUEST, ArPrmDone), UNDO(dcodec_off, AR_OP_PRM_RELEASE, ArPrmDone), 1, 0, 0}, \
    {CMD("VA macro mclk 19.2 MHz (TX core mclk)", va_mclk_on, AR_OP_PRM_REQUEST, ArPrmDone), UNDO(va_mclk_off, AR_OP_PRM_RELEASE, ArPrmDone), 1, 0, 0}
/* ------------------------------------------------------------------------------------------------- the microphone plan */
static const ArMicPlan *mic(const ArSeq *s) {return (const ArMicPlan *)s->context;}
static uint32_t open_mic(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_mic_device(o, c, s->port, t);}
static uint32_t close_mic(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_CLOSE, AR_SG_MIC);}
static uint32_t mic_dev(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_mic_device(o, c, s->port, t, &mic(s)->device, mic(s)->channel_mask);}
static uint32_t mic_log(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_mic_logger(o, c, s->port, t);}
static uint32_t open_cap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_capture_stream(o, c, s->port, t);}
static uint32_t close_cap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_CLOSE, AR_SG_CAPTURE);}
static uint32_t cap_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_capture_stream(o, c, s->port, t, &mic(s)->stream);}
static uint32_t cap_log(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_capture_logger(o, c, s->port, t);}
static uint32_t map_cap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t)
{
    const ArMicPlan *p = mic(s);
    uint64_t address;
    if (p->buffer_phys % 4096u || ar_dsp_address(p->buffer_phys, p->stream_id, &address)) return 0;   /* not DSP-addressable */
    return ar_map(o, c, s->port, t, address, p->buffer_bytes);
}
static uint32_t prep_mic(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_PREPARE, AR_SG_MIC);}
static uint32_t prep_cap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_PREPARE, AR_SG_CAPTURE);}
static uint32_t start_mic(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_START, AR_SG_MIC);}
static uint32_t stop_mic(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_STOP, AR_SG_MIC);}
static uint32_t start_cap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_START, AR_SG_CAPTURE);}
static uint32_t stop_cap(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_graph_command(o, c, s->port, t, AR_OP_GRAPH_STOP, AR_SG_CAPTURE);}

#define MIC_DEVICE_STEPS \
    {CMD("open mic device graph", open_mic, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_mic, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("mic device RXTX TX3 codec DMA", mic_dev, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("mic device logger", mic_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("open capture stream graph", open_cap, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_cap, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0}, \
    {CMD("capture MFC, converter and encoder", cap_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("capture logger", cap_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("map the capture buffer", map_cap, AR_OP_MEM_MAP, ArMapped), UNDO(unmap, AR_OP_MEM_UNMAP, ArBasicResult), 0, 0, 0}, \
    {CMD("prepare mic device", prep_mic, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}, \
    {CMD("prepare capture", prep_cap, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0}
#define MIC_START_STEPS \
    {CMD("start mic device", start_mic, AR_OP_GRAPH_START, ArBasicResult), UNDO(stop_mic, AR_OP_GRAPH_STOP, ArBasicResult), 0, 0, 0}, \
    {CMD("start capture", start_cap, AR_OP_GRAPH_START, ArBasicResult), UNDO(stop_cap, AR_OP_GRAPH_STOP, ArBasicResult), 0, 0, 0}
#ifndef PIANO_AUDIO_MIC_NEED_RX_MCLK
#define PIANO_AUDIO_MIC_NEED_RX_MCLK 1u
#endif
#if PIANO_AUDIO_MIC_NEED_RX_MCLK
/* Both directions of the WCD9390 SoundWire aggregate require their clocks. */
static uint32_t rx_mclk_on(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t)
{
    return ar_prm_clock(o, c, s->prm_port, t, 0x312u, AR_VA_MCLK_HZ);
}
static uint32_t rx_mclk_off(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t)
{
    return ar_prm_clock(o, c, s->prm_port, t, 0x312u, 0);
}
#endif
const ArStep *ar_capture_clock_steps(unsigned *count)
{
    static const ArStep clocks[] = {
        VA_STEPS,
#if PIANO_AUDIO_MIC_NEED_RX_MCLK
        {CMD("RX core TX mclk 19.2 MHz", rx_mclk_on, AR_OP_PRM_REQUEST, ArPrmDone),
         UNDO(rx_mclk_off, AR_OP_PRM_RELEASE, ArPrmDone), 1},
#endif
    };
    *count = sizeof clocks / sizeof clocks[0];
    return clocks;
}
/* -------------------------------------------------------------------------------------------------- Project-SunUEFI phase 3 mic DSP steps */
static ArMicPlan *mic_mut(const ArSeq *s) {return (ArMicPlan *)s->context;}
static uint32_t open_mic_dsp(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_mic_dsp_device(o, c, s->port, t);}
static uint32_t mic_mfc_24(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_config_mic_mfc(o, c, s->port, t, &mic(s)->device);}
static uint32_t map_mic_oob(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t)
{
    const ArMicPlan *p = mic(s);
    uint64_t address;
    if (!p->oob_virt || !p->oob_bytes || p->oob_phys % 4096u || ar_dsp_address(p->oob_phys, p->stream_id, &address)) return 0;
    return ar_map(o, c, s->port, t, address, p->oob_bytes);
}
static uint32_t send_mic_oob(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t, const uint8_t *src, uint32_t len)
{
    ArMicPlan *p = mic_mut(s);
    uint64_t address;
    if (!src || !len || len > p->oob_bytes || !s->oob_handle || !p->oob_virt ||
        ar_dsp_address(p->oob_phys, p->stream_id, &address)) return 0;
    uint8_t *dst = (uint8_t *)p->oob_virt;
    for (uint32_t i = 0; i < len; ++i) dst[i] = src[i];
    if (p->oob_clean) p->oob_clean(dst, len);
    p->oob_last_bytes = len;
    return ar_set_cfg_oob(o, c, s->port, t, address, s->oob_handle, len);
}
static int check_mic_oob(ArSeq *s, const ArAnswer *a)
{
    (void)a;
    const ArMicPlan *p = mic(s);
    if (!p->oob_virt || !p->oob_last_bytes) return -1;
    if (p->oob_invalidate) p->oob_invalidate(p->oob_virt, p->oob_last_bytes);
    return ar_check_cfg_oob_status((const uint8_t *)p->oob_virt, p->oob_last_bytes);
}
static uint32_t mic_adc_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_mic_oob(s, o, c, t, mic(s)->adc_cfg, mic(s)->adc_cfg_bytes);}
static uint32_t mic_iir_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_mic_oob(s, o, c, t, mic(s)->iir_cfg, mic(s)->iir_cfg_bytes);}
static uint32_t mic_drc_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_mic_oob(s, o, c, t, mic(s)->drc_cfg, mic(s)->drc_cfg_bytes);}
static uint32_t mic_ns_cfg(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return send_mic_oob(s, o, c, t, mic(s)->ns_cfg, mic(s)->ns_cfg_bytes);}
static int mic_dsp_ok(ArSeq *s, const ArAnswer *a)
{
    if (check_mic_oob(s, a)) return -1;
    mic_mut(s)->dsp_ready = 1;
    return 0;
}
static uint32_t open_cap_dsp(const ArSeq *s, uint8_t *o, uint32_t c, uint32_t t) {return ar_open_capture_dsp_stream(o, c, s->port, t);}

const ArStep *ar_capture_dsp_graph_steps(unsigned *count)
{
    static const ArStep graph[] = {
        {CMD("open mic DSP device graph", open_mic_dsp, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_mic, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0},
        {CMD("mic device VA TX0 24-bit DMA", mic_dev, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0},
        {CMD("mic device MFC 24-bit FL/FR", mic_mfc_24, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0},
        {CMD("map mic config OOB buffer", map_mic_oob, AR_OP_MEM_MAP, ArMapped), UNDO(unmap_oob, AR_OP_MEM_UNMAP, ArBasicResult), 0, 1, 0},
        {CMD("mic MI_ADC_SWITCH config (OOB)", mic_adc_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, check_mic_oob},
        {CMD("mic MULTI_STAGE_IIR config (OOB)", mic_iir_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, check_mic_oob},
        {CMD("mic IIR_MBDRC config (OOB)", mic_drc_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, check_mic_oob},
        {CMD("mic MI_RECORDER_NS config (OOB)", mic_ns_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, mic_dsp_ok},
        {CMD("open capture stream (DSP)", open_cap_dsp, AR_OP_GRAPH_OPEN, ArBasicResult), UNDO(close_cap, AR_OP_GRAPH_CLOSE, ArBasicResult), 0, 0, 0},
        {CMD("capture MFC, converter and encoder", cap_cfg, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0},
        {CMD("capture logger", cap_log, AR_OP_SET_CFG, ArBasicResult), NOUNDO, 0, 0, 0},
        {CMD("map the capture buffer", map_cap, AR_OP_MEM_MAP, ArMapped), UNDO(unmap, AR_OP_MEM_UNMAP, ArBasicResult), 0, 0, 0},
        {CMD("prepare mic device", prep_mic, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0},
        {CMD("prepare capture", prep_cap, AR_OP_GRAPH_PREPARE, ArBasicResult), NOUNDO, 0, 0, 0},
        MIC_START_STEPS,
    };
    *count = sizeof graph / sizeof graph[0];
    return graph;
}

const ArStep *ar_capture_graph_steps(unsigned *count)
{
    static const ArStep graph[] = {MIC_DEVICE_STEPS, MIC_START_STEPS};
    *count = sizeof graph / sizeof graph[0];
    return graph;
}

void ar_mic_defaults(ArMicPlan *p)
{
    for (unsigned i = 0; i < sizeof *p; ++i) ((uint8_t *)p)[i] = 0;
    p->device.rate = 48000; p->device.bits = 16; p->device.channels = 2;
    p->stream.rate = 48000; p->stream.bits = 16; p->stream.channels = 2;
    p->channel_mask = 0x3;
    p->stream_id = 0x1001;
}

/* --------------------------------------------------------------------------------------------------------- the period pump */
int ar_pump_init(ArPump *p, uint32_t shmem, uint64_t base, uint32_t handle, uint32_t port, uint32_t slots, uint32_t period_bytes, uint32_t depth,
                 uint32_t late_ms)
{
    for (unsigned i = 0; i < sizeof *p; ++i) ((uint8_t *)p)[i] = 0;
    if (slots < 2 || slots > AR_PUMP_MAX_SLOTS || !depth || depth > slots || !period_bytes || !handle || !late_ms) return -1;
    if ((uint64_t)(uint32_t)base + (uint64_t)slots * period_bytes > 0x100000000ull) return -1;
    p->shmem = shmem; p->base = base; p->handle = handle; p->port = port; p->slots = slots; p->period_bytes = period_bytes; p->depth = depth;
    p->late_ms = late_ms; p->token_base = 0x4000u;
    return 0;
}

int ar_pump_init_capture(ArPump *p, uint64_t base, uint32_t handle, uint32_t port, uint32_t slots, uint32_t period_bytes, uint32_t depth,
                         uint32_t late_ms)
{
    if (ar_pump_init(p, 0, base, handle, port, slots, period_bytes, depth, late_ms)) return -1;
    p->capture = 1;
    p->token_base = 0x5000u;
    return 0;
}

int ar_pump_free_slot(const ArPump *p)
{
    if (!p->slots || p->in_flight >= p->depth || p->busy[p->next]) return -1;
    return (int)p->next;
}

uint32_t ar_pump_write(ArPump *p, uint8_t *out, uint32_t capacity, uint32_t now_ms)
{
    const int slot = ar_pump_free_slot(p);
    if (slot < 0) return 0;
    const uint64_t at = p->base + (uint64_t)slot * p->period_bytes;
    const uint32_t token = p->token_base + (uint32_t)slot;
    const uint32_t n = p->capture ? ar_read(out, capacity, p->port, token, at, p->handle, p->period_bytes)
                                  : ar_write(out, capacity, p->port, token, p->shmem, at, p->handle, p->period_bytes);
    if (!n) return 0;
    p->busy[slot] = 1; p->sent_ms[slot] = now_ms; p->in_flight++; p->sent++;
    p->next = (p->next + 1) % p->slots;
    return n;
}

int ar_pump_done(ArPump *p, const ArAnswer *a)
{
    if (a->opcode != (p->capture ? AR_OP_READ_DONE : AR_OP_WRITE_DONE)) return 0;
    if (!p->capture && a->dst_port != p->port) return 0;
    if (p->capture && (a->dst_port != p->port || a->src_domain != GPR_DOMAIN_ADSP || a->dst_domain != GPR_DOMAIN_APPS || a->src_port != AR_IID_CAP_SHMEM)) {
        p->bad_origin++; p->errors++; return -1;
    }
    const uint64_t at = a->address - p->base;
    if (p->capture && (a->address < p->base || at >= (uint64_t)p->slots * p->period_bytes)) {
        p->bad_range++; p->errors++; return -1;
    }
    const uint32_t slot = (uint32_t)(at / p->period_bytes);
    if (a->address < p->base || at % p->period_bytes || slot >= p->slots || !p->busy[slot] || a->token != p->token_base + slot ||
        a->handle != p->handle) {
        p->errors++;
        return -1;
    }
    p->busy[slot] = 0; p->in_flight--;
    if (a->status) {p->errors++; p->last_status = a->status; return -1;}
    if (p->capture && (a->payload_bytes < AR_READ_DONE_BYTES || a->offset > p->period_bytes || a->data_bytes > p->period_bytes - a->offset)) {
        p->bad_range++; p->errors++; return -1;
    }
    if (p->capture && ((a->offset | a->data_bytes) & 3u)) {p->bad_alignment++; p->errors++; return -1;}
    if (p->capture) {
        if (!p->returned || a->data_bytes < p->min_bytes) p->min_bytes = a->data_bytes;
        if (a->data_bytes > p->max_bytes) p->max_bytes = a->data_bytes;
        if (!p->returned || a->offset < p->min_offset) p->min_offset = a->offset;
        if (a->offset > p->max_offset) p->max_offset = a->offset;
        p->short_returns += a->data_bytes < p->period_bytes;
        p->zero_returns += a->data_bytes == 0;
        p->returned_bytes += a->data_bytes;
    }
    p->last_slot = slot;
    p->returned++;
    return 1;
}

int ar_pump_check(ArPump *p, uint32_t now_ms)
{
    for (uint32_t i = 0; i < p->slots; ++i)
        if (p->busy[i] && now_ms - p->sent_ms[i] > p->late_ms) {p->late++; return -1;}
    return 0;
}
