/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UniXNU-sheng package/ShengAudioReach.c (UPSTREAM): the writer, graph_open, the graph, memory, buffer and PRM commands and ar_parse
 * as there; piano's graphs, the logger, MFC and TDM parameters, the channel maps and the DSP address are this file's. */
#include "Sm8750AudioReach.h"
#include "Sm8750Gpr.h"

#define PARAM_HEADER 16u
#define CMD_HEADER 16u
#define PARAM_SG_CONFIG 0x08001001u
#define PARAM_CONTAINER_CONFIG 0x08001000u
#define PARAM_MODULE_LIST 0x08001002u
#define PARAM_MODULE_PROP 0x08001003u
#define PARAM_MODULE_CONN 0x08001004u
#define PARAM_SG_LIST 0x08001005u
#define PARAM_CTRL_LINK_CFG 0x08001061u
#define PROP_SG_PERF 0x0800100Eu
#define PROP_SG_DIRECTION 0x0800100Fu
#define PROP_SG_SCENARIO 0x08001010u
#define PROP_CONT_CAPS 0x08001011u
#define PROP_CONT_POS 0x08001012u
#define PROP_CONT_STACK 0x08001013u
#define PROP_CONT_DOMAIN 0x08001014u
#define PROP_PORT_INFO 0x08001015u
#define PROP_CTRL_LINK_INTENTS 0x08001062u
#define PROP_CTRL_LINK_MODE 0x0800136Fu
#define PARAM_HW_EP_MF 0x08001017u
#define PARAM_FRAME_SIZE_FACTOR 0x08001018u
#define PARAM_TDM_INTF 0x0800101Bu
#define PARAM_PCM_OUTPUT 0x08001008u
#define PARAM_MEDIA_FORMAT 0x0800100Cu
#define PARAM_MFC_OUTPUT 0x08001024u
#define PARAM_LOGGING 0x08001031u
#define PARAM_CODEC_DMA_INTF 0x08001063u
#define PARAM_DP_INTF 0x08001154u
#define PARAM_HW_EP_POWER_MODE 0x08001176u
#define CONTAINER_GC 0x0B001001u
#define CONTAINER_SC 0x0B001000u
#define MEDIA_PCM 0x09001000u
#define FIXED_POINT 1u
#define PERF_LOW_LATENCY 2u
#define DIR_TX 1u
#define DIR_RX 2u
#define SCENARIO_PLAYBACK 1u
#define SCENARIO_RECORD 2u
#define SCENARIO_NONE 0xffffffffu
#define POS_STREAM 1u
#define POS_STR_DEV 3u
#define POS_GLOBAL_DEV 4u
#define POS_UNSPEC 0xffffffffu
#define DOMAIN_ADSP 2u
#define STACK 8192u
#define OUT_PORT 1u
#define IN_PORT 2u
#define LPAIF 0u
#define LPAIF_RXTX 1u
#define CODEC_TX3 4u
#define INTERLEAVED 1u
#define DEINTERLEAVED_UNPACKED 3u

typedef struct {uint8_t *p; uint32_t n, cap; int bad;} W;

static void put8(W *w, uint32_t v) {if (w->n + 1 > w->cap) {w->bad = 1; return;} w->p[w->n++] = (uint8_t)v;}
static void put16(W *w, uint32_t v) {put8(w, v); put8(w, v >> 8);}
static void put32(W *w, uint32_t v) {put16(w, v); put16(w, v >> 16);}
static void pad_to(W *w, uint32_t end) {while (!w->bad && w->n < end) put8(w, 0);}
static uint32_t align8(uint32_t v) {return (v + 7u) & ~7u;}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void set32(W *w, uint32_t at, uint32_t v) {if (at + 4 <= w->n) {w->p[at] = (uint8_t)v; w->p[at + 1] = (uint8_t)(v >> 8); w->p[at + 2] = (uint8_t)(v >> 16); w->p[at + 3] = (uint8_t)(v >> 24);}}

/* GPR header with the packet size patched in at the end (finish). */
static void begin(W *w, uint8_t *out, uint32_t capacity, uint32_t port, uint32_t dst, uint32_t token, uint32_t opcode)
{
    w->p = out; w->n = 0; w->cap = capacity < GPR_MAX_PACKET ? capacity : GPR_MAX_PACKET; w->bad = 0;
    put32(w, 0); put32(w, GPR_DOMAIN_ADSP | GPR_DOMAIN_APPS << 8); put32(w, port); put32(w, dst); put32(w, token); put32(w, opcode);
}
static uint32_t finish(W *w)
{
    if (w->bad) return 0;
    set32(w, 0, (GPR_VERSION & 0xfu) | (GPR_HEADER_BYTES / 4) << 4 | w->n << 8);
    return w->n;
}
/* The APM command header: in-band payload of the given size follows. */
static void cmd_header(W *w, uint32_t payload) {put32(w, 0); put32(w, 0); put32(w, 0); put32(w, payload);}
static uint32_t cmd_payload_start(W *w) {uint32_t at = w->n; cmd_header(w, 0); return at;}
static void cmd_payload_end(W *w, uint32_t at) {set32(w, at + 12, w->n - at - CMD_HEADER);}
/* One parameter block: header, body written by the caller, then padding to 8 bytes; param_size counts body and padding. */
static uint32_t param_begin(W *w, uint32_t iid, uint32_t id) {uint32_t at = w->n; put32(w, iid); put32(w, id); put32(w, 0); put32(w, 0); return at;}
static void param_end(W *w, uint32_t at) {pad_to(w, at + align8(w->n - at)); set32(w, at + 8, w->n - at - PARAM_HEADER);}
/* A block that is the packet's only one, sized as the reference client sizes it: the body padded to `align` (1: exact). */
static void param_end_aligned(W *w, uint32_t at, uint32_t align)
{
    const uint32_t body = w->n - at - PARAM_HEADER;
    pad_to(w, at + PARAM_HEADER + (body + align - 1u) / align * align);
    set32(w, at + 8, w->n - at - PARAM_HEADER);
}

typedef struct {uint32_t id, perf, direction, scenario;} Sg;
typedef struct {uint32_t id, type, position, stack;} Container;
typedef struct {uint32_t sg, cont, module, iid, inputs, outputs;} ModuleEx;
typedef struct {uint32_t module, iid, inputs, outputs;} Module;
typedef struct {uint32_t from, to;} Link;
typedef struct {uint32_t tx, tx_port, rx, rx_port, intent;} CtrlLink;

/* Generalized multi-subgraph/multi-container GRAPH_OPEN with optional control link. */
static uint32_t graph_open_ex(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                              const Sg *sgs, unsigned sg_count,
                              const Container *cs, unsigned c_count,
                              const ModuleEx *ms, unsigned m_count,
                              const Link *ls, unsigned l_count,
                              const CtrlLink *ctrl)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_GRAPH_OPEN);
    const uint32_t cmd = cmd_payload_start(&w);

    uint32_t at = param_begin(&w, AR_APM_IID, PARAM_SG_CONFIG);
    put32(&w, sg_count);
    for (unsigned i = 0; i < sg_count; ++i) {
        put32(&w, sgs[i].id); put32(&w, 3);
        put32(&w, PROP_SG_PERF); put32(&w, 4); put32(&w, sgs[i].perf);
        put32(&w, PROP_SG_DIRECTION); put32(&w, 4); put32(&w, sgs[i].direction);
        put32(&w, PROP_SG_SCENARIO); put32(&w, 4); put32(&w, sgs[i].scenario);
    }
    param_end(&w, at);

    at = param_begin(&w, AR_APM_IID, PARAM_CONTAINER_CONFIG);
    put32(&w, c_count);
    for (unsigned i = 0; i < c_count; ++i) {
        put32(&w, cs[i].id); put32(&w, 4);
        put32(&w, PROP_CONT_CAPS); put32(&w, 8); put32(&w, 1); put32(&w, cs[i].type);
        put32(&w, PROP_CONT_POS); put32(&w, 4); put32(&w, cs[i].position);
        put32(&w, PROP_CONT_STACK); put32(&w, 4); put32(&w, cs[i].stack);
        put32(&w, PROP_CONT_DOMAIN); put32(&w, 4); put32(&w, DOMAIN_ADSP);
    }
    param_end(&w, at);

    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_LIST);
    put32(&w, c_count);
    for (unsigned ci = 0; ci < c_count; ++ci) {
        uint32_t sg_id = 0, cnt = 0;
        for (unsigned mi = 0; mi < m_count; ++mi) {
            if (ms[mi].cont == cs[ci].id) { sg_id = ms[mi].sg; ++cnt; }
        }
        put32(&w, sg_id); put32(&w, cs[ci].id); put32(&w, cnt);
        for (unsigned mi = 0; mi < m_count; ++mi) {
            if (ms[mi].cont == cs[ci].id) { put32(&w, ms[mi].module); put32(&w, ms[mi].iid); }
        }
    }
    param_end(&w, at);

    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_PROP);
    put32(&w, m_count);
    for (unsigned i = 0; i < m_count; ++i) {
        put32(&w, ms[i].iid); put32(&w, 1); put32(&w, PROP_PORT_INFO); put32(&w, 8);
        put32(&w, ms[i].inputs); put32(&w, ms[i].outputs);
    }
    param_end(&w, at);

    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_CONN);
    put32(&w, l_count);
    for (unsigned i = 0; i < l_count; ++i) {
        put32(&w, ls[i].from); put32(&w, OUT_PORT); put32(&w, ls[i].to); put32(&w, IN_PORT);
    }
    param_end(&w, at);

    if (ctrl) {
        at = param_begin(&w, AR_APM_IID, PARAM_CTRL_LINK_CFG);
        put32(&w, 1);
        put32(&w, ctrl->tx); put32(&w, ctrl->tx_port);
        put32(&w, ctrl->rx); put32(&w, ctrl->rx_port);
        put32(&w, 2);
        put32(&w, PROP_CTRL_LINK_INTENTS); put32(&w, 8); put32(&w, 1); put32(&w, ctrl->intent);
        put32(&w, PROP_CTRL_LINK_MODE); put32(&w, 4); put32(&w, 1);
        param_end(&w, at);
    }

    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* One subgraph with one container (all the base topology uses). Every link goes from output port 1 to input port 2. */
static uint32_t graph_open(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const Sg *sg, const Container *c,
                           const Module *m, unsigned modules, const Link *l, unsigned links)
{
    ModuleEx ex[8];
    if (modules > 8) return 0;
    for (unsigned i = 0; i < modules; ++i) {
        ex[i].sg = sg->id; ex[i].cont = c->id;
        ex[i].module = m[i].module; ex[i].iid = m[i].iid;
        ex[i].inputs = m[i].inputs; ex[i].outputs = m[i].outputs;
    }
    return graph_open_ex(out, capacity, port, token, sg, 1, c, 1, ex, modules, l, links, 0);
}

#ifndef PIANO_AUDIO_TDM_SYNC_MODE
#define PIANO_AUDIO_TDM_SYNC_MODE 0u
#endif
#ifndef PIANO_AUDIO_TDM_DATA_DELAY
#define PIANO_AUDIO_TDM_DATA_DELAY 0u
#endif
#ifndef PIANO_AUDIO_TDM_EXTRA_CFG
#define PIANO_AUDIO_TDM_EXTRA_CFG 1u
#endif
#ifndef PIANO_AUDIO_USE_SPEAKER_MIX
#define PIANO_AUDIO_USE_SPEAKER_MIX 1u
#endif
#ifndef PIANO_AUDIO_MIC_LPAIF
#define PIANO_AUDIO_MIC_LPAIF LPAIF_RXTX
#endif
#ifndef PIANO_AUDIO_MIC_CODEC_DMA
#define PIANO_AUDIO_MIC_CODEC_DMA CODEC_TX3
#endif

void ar_sm8750_tdm(ArTdm *t)
{
    t->lpaif_type = LPAIF; t->intf_idx = 1; t->sync_src = 1; t->data_out_enable = 1; t->slot_mask = (1u << PIANO_AUDIO_TDM_SLOTS) - 1;
    t->slots = PIANO_AUDIO_TDM_SLOTS; t->slot_width = PIANO_AUDIO_SLOT_WIDTH;
    t->sync_mode = PIANO_AUDIO_TDM_SYNC_MODE; t->invert_sync = 0; t->data_delay = PIANO_AUDIO_TDM_DATA_DELAY;
}

unsigned ar_channel_map(unsigned channels, uint8_t map[8])
{
    static const uint8_t four[4] = {AR_CH_FL, AR_CH_FR, AR_CH_LS, AR_CH_RS};
    if (channels == 8) {
        static const uint8_t eight[8] = {1, 2, 6, 3, 4, 5, 8, 9};
        for (unsigned i = 0; i < 8; ++i) map[i] = eight[i];
        return 8;
    }
    if (channels != 1 && channels != 2 && channels != 4) return 0;
    for (unsigned i = 0; i < channels; ++i) map[i] = four[i];
    return channels;
}
static void channel_map8(W *w, unsigned channels) {uint8_t m[8] = {0}; ar_channel_map(channels, m); for (unsigned i = 0; i < channels; ++i) put8(w, m[i]);}
static void channel_map16(W *w, unsigned channels) {uint8_t m[8] = {0}; ar_channel_map(channels, m); for (unsigned i = 0; i < channels; ++i) put16(w, m[i]);}
static uint32_t container_bits(const ArFormat *f) {return f->bits == 24 ? 32 : f->bits;}
static int format_ok(const ArFormat *f) {return f && f->rate && (f->bits == 16 || f->bits == 24 || f->bits == 32) && (f->channels == 1 || f->channels == 2 || f->channels == 4 || f->channels == 8);}

const ArPlayback ar_speaker = {AR_SG_PLAY, AR_IID_PLAY_SHMEM, AR_IID_PLAY_DEC, AR_IID_PLAY_CNV, AR_IID_PLAY_LOG,
                               AR_SG_SPEAKER, AR_IID_SPK_LOG, AR_IID_SPK_MFC, AR_IID_SPK_TDM, AR_MOD_TDM_SINK};
const ArPlayback ar_display = {0x4002, 0x6030, 0x6031, 0x6032, 0x6035, 0x4011, 0x6120, 0x6122, 0x6121, AR_MOD_DP_SINK};

uint32_t ar_open_playback_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g)
{
    const Sg sg = {g->device, PERF_LOW_LATENCY, DIR_TX, SCENARIO_PLAYBACK};
    const Container c = {g->device, CONTAINER_GC, POS_STREAM, STACK};
    const Module m[] = {{AR_MOD_LOG, g->device_log, 1, 1}, {AR_MOD_MFC, g->mfc, 1, 1}, {g->sink_module, g->sink, 1, 0}};
    const Link l[] = {{g->device_log, g->mfc}, {g->mfc, g->sink}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 3, l, 2);
}

uint32_t ar_open_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g)
{
    const Sg sg = {g->stream, PERF_LOW_LATENCY, DIR_RX, SCENARIO_PLAYBACK};
    const Container c = {g->stream, CONTAINER_GC, POS_STREAM, STACK};
    const Module m[] = {{AR_MOD_WR_SHMEM, g->shmem, 0, 1}, {AR_MOD_PCM_DEC, g->dec, 1, 1}, {AR_MOD_PCM_CNV, g->cnv, 1, 1}, {AR_MOD_LOG, g->stream_log, 1, 1}};
    /* WR_SH's output port is 1: Ubuntu's piano fix (with 0 the kernel dropped this link and the DSP refused GRAPH_OPEN). */
    const Link l[] = {{g->shmem, g->dec}, {g->dec, g->cnv}, {g->cnv, g->stream_log}, {g->stream_log, g->device_log}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 4, l, 4);
}

uint32_t ar_open_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_MIC, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_MIC, CONTAINER_GC, POS_GLOBAL_DEV, STACK};
    static const Module m[] = {{AR_MOD_CODEC_DMA_SOURCE, AR_IID_MIC_DMA, 0, 1}, {AR_MOD_LOG, AR_IID_MIC_LOG, 1, 1}};
    static const Link l[] = {{AR_IID_MIC_DMA, AR_IID_MIC_LOG}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 2, l, 1);
}

uint32_t ar_open_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_CAPTURE, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_CAPTURE, CONTAINER_GC, POS_GLOBAL_DEV, STACK};
    static const Module m[] = {{AR_MOD_LOG, AR_IID_CAP_LOG, 1, 1}, {AR_MOD_MFC, AR_IID_CAP_MFC, 1, 1}, {AR_MOD_PCM_CNV, AR_IID_CAP_CNV, 1, 1},
                               {AR_MOD_PCM_ENC, AR_IID_CAP_ENC, 1, 1}, {AR_MOD_RD_SHMEM, AR_IID_CAP_SHMEM, 1, 0}};
    static const Link l[] = {{AR_IID_MIC_LOG, AR_IID_CAP_LOG}, {AR_IID_CAP_LOG, AR_IID_CAP_MFC}, {AR_IID_CAP_MFC, AR_IID_CAP_CNV},
                             {AR_IID_CAP_CNV, AR_IID_CAP_ENC}, {AR_IID_CAP_ENC, AR_IID_CAP_SHMEM}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 5, l, 5);
}

static void hw_ep_mf(W *w, uint32_t iid, const ArFormat *f)
{
    const uint32_t at = param_begin(w, iid, PARAM_HW_EP_MF);
    put32(w, f->rate); put16(w, f->bits); put16(w, f->channels); put32(w, FIXED_POINT);
    param_end(w, at);
}
static void frame_size_factor(W *w, uint32_t iid)
{
    const uint32_t at = param_begin(w, iid, PARAM_FRAME_SIZE_FACTOR);
    put32(w, 1);
    param_end(w, at);
}

/* The data logger of each subgraph: its code, tap point 1, mode 0 (the topology's), sized exactly as the reference client does. */
static uint32_t logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t iid, uint32_t code)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, iid, PARAM_LOGGING);
    put32(&w, code); put32(&w, 1); put32(&w, 0);
    param_end_aligned(&w, at, 1);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}
uint32_t ar_config_device_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g) {return logger(out, capacity, port, token, g->device_log, AR_LOG_CODE_DEVICE);}
uint32_t ar_config_playback_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g) {return logger(out, capacity, port, token, g->stream_log, AR_LOG_CODE_STREAM);}
uint32_t ar_config_mic_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token) {return logger(out, capacity, port, token, AR_IID_MIC_LOG, AR_LOG_CODE_DEVICE);}
uint32_t ar_config_capture_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token) {return logger(out, capacity, port, token, AR_IID_CAP_LOG, AR_LOG_CODE_STREAM);}

/* The MFC's output media format: rate, bit width, channels, then one 16-bit channel type per channel (the body padded to 4). */
static void mfc_output(W *w, uint32_t iid, const ArFormat *f, int last)
{
    const uint32_t at = param_begin(w, iid, PARAM_MFC_OUTPUT);
    put32(w, f->rate); put16(w, f->bits); put16(w, f->channels);
    channel_map16(w, f->channels);
    if (last) param_end_aligned(w, at, 4); else param_end(w, at);
}

uint32_t ar_config_playback_mfc(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
#if PIANO_AUDIO_USE_SPEAKER_MIX
    mfc_output(&w, g->mfc, f, g != &ar_speaker);
    if (g == &ar_speaker) {
        const uint32_t mixing = param_begin(&w, g->mfc, 0x0800101fu);
        for (unsigned i = 0; i < sizeof(piano_speaker_mix) / sizeof(*piano_speaker_mix); ++i)
            put32(&w, piano_speaker_mix[i]);
        param_end(&w, mixing);
    }
#else
    mfc_output(&w, g->mfc, f, 1);
#endif
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_speaker_tdm(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArTdm *t, const ArFormat *f)
{
    if (!t || !format_ok(f) || f->channels != t->slots || f->bits != t->slot_width) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_IID_SPK_TDM, PARAM_TDM_INTF);
    put32(&w, t->lpaif_type); put32(&w, t->intf_idx); put16(&w, t->sync_src); put16(&w, t->data_out_enable);
    put32(&w, t->slot_mask); put16(&w, t->slots); put16(&w, t->slot_width); put16(&w, t->sync_mode); put16(&w, t->invert_sync);
    put16(&w, t->data_delay); put16(&w, 0);
    param_end(&w, at);
    hw_ep_mf(&w, AR_IID_SPK_TDM, f);
    frame_size_factor(&w, AR_IID_SPK_TDM);
#if PIANO_AUDIO_TDM_EXTRA_CFG
    const uint32_t clock = param_begin(&w, AR_IID_SPK_TDM, 0x0800113cu);
    for (unsigned i = 0; i < 4; ++i) put32(&w, 0);
    param_end(&w, clock);
    const uint32_t lane = param_begin(&w, AR_IID_SPK_TDM, 0x0800106au);
    put32(&w, 2);
    param_end_aligned(&w, lane, 4);
#endif
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_display_sink(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    if (!format_ok(f) || f->channels != 2) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    hw_ep_mf(&w, ar_display.sink, f);
    frame_size_factor(&w, ar_display.sink);
    const uint32_t at = param_begin(&w, ar_display.sink, PARAM_DP_INTF);
    put32(&w, 0); put32(&w, 0); put32(&w, 0);                       /* front left and right (CTA-861), the first stream of controller 0 */
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f, uint32_t channel_mask)
{
    if (!format_ok(f) || !channel_mask) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    hw_ep_mf(&w, AR_IID_MIC_DMA, f);
    frame_size_factor(&w, AR_IID_MIC_DMA);
    uint32_t at = param_begin(&w, AR_IID_MIC_DMA, PARAM_CODEC_DMA_INTF);
    put32(&w, PIANO_AUDIO_MIC_LPAIF); put32(&w, PIANO_AUDIO_MIC_CODEC_DMA); put32(&w, channel_mask);
    param_end(&w, at);
    at = param_begin(&w, AR_IID_MIC_DMA, PARAM_HW_EP_POWER_MODE);
    put32(&w, 0);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* PCM output format of a decoder, converter or encoder. */
static void pcm_output(W *w, uint32_t iid, const ArFormat *f, uint32_t interleaving)
{
    const uint32_t at = param_begin(w, iid, PARAM_PCM_OUTPUT);
    put32(w, FIXED_POINT); put32(w, MEDIA_PCM); put32(w, (16u + f->channels + 3u) & ~3u);
    put16(w, f->bits); put16(w, 1); put16(w, container_bits(f)); put16(w, f->bits - 1u); put16(w, 1); put16(w, interleaving); put16(w, 0);
    put16(w, f->channels);
    channel_map8(w, f->channels);
    param_end(w, at);
}

uint32_t ar_config_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    pcm_output(&w, g->dec, f, INTERLEAVED);
    pcm_output(&w, g->cnv, f, DEINTERLEAVED_UNPACKED);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    mfc_output(&w, AR_IID_CAP_MFC, f, 0);
    pcm_output(&w, AR_IID_CAP_CNV, f, INTERLEAVED);
    pcm_output(&w, AR_IID_CAP_ENC, f, INTERLEAVED);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* The input media format of the playback shared memory endpoint, sent to the endpoint itself. */
uint32_t ar_config_playback_shmem(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, g->shmem, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, g->shmem, PARAM_MEDIA_FORMAT);
    const uint32_t body = align8(12u + 16u + f->channels);
    put32(&w, FIXED_POINT); put32(&w, MEDIA_PCM); put32(&w, body + PARAM_HEADER - 12u);
    put32(&w, f->rate); put16(&w, f->bits); put16(&w, 1); put16(&w, container_bits(f)); put16(&w, f->bits - 1u); put16(&w, 1);
    put16(&w, f->channels);
    channel_map8(&w, f->channels);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_graph_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t opcode, uint32_t sg)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, opcode);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_APM_IID, PARAM_SG_LIST);
    put32(&w, 1); put32(&w, sg);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_graph_command2(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t opcode, uint32_t sg1, uint32_t sg2)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, opcode);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_APM_IID, PARAM_SG_LIST);
    put32(&w, 2); put32(&w, sg1); put32(&w, sg2);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* As the DSP's own client builds it: the region follows the GPR header directly; the command header space trails the packet. */
uint32_t ar_map(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t bytes)
{
    W w;
    if (!bytes || bytes > 0xfffff000u) return 0;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_MEM_MAP);
    put16(&w, 3); put16(&w, 1); put32(&w, 0);                      /* shared 8-byte-aligned 4 KiB pool, one region, no flags */
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, (bytes + 4095u) & ~4095u);
    pad_to(&w, w.n + CMD_HEADER);
    return finish(&w);
}

uint32_t ar_unmap(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t handle)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_MEM_UNMAP);
    put32(&w, handle);
    pad_to(&w, w.n + CMD_HEADER);
    return finish(&w);
}

uint32_t ar_write(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t shmem, uint64_t address, uint32_t handle, uint32_t bytes)
{
    W w;
    begin(&w, out, capacity, port, shmem, token, AR_OP_WRITE);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, handle); put32(&w, bytes);
    put32(&w, 0); put32(&w, 0); put32(&w, 0);                      /* no time stamp, no flags */
    put32(&w, 0); put32(&w, 0); put32(&w, 0); put32(&w, 0);         /* no metadata */
    return finish(&w);
}

uint32_t ar_read(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes)
{
    W w;
    begin(&w, out, capacity, port, AR_IID_CAP_SHMEM, token, AR_OP_READ);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, handle); put32(&w, bytes);
    put32(&w, 0); put32(&w, 0); put32(&w, 0); put32(&w, 0);
    return finish(&w);
}

int ar_dsp_address(uint64_t phys, uint32_t stream_id, uint64_t *out)
{
    if (phys >> 32) return -1;
    *out = phys | (uint64_t)(stream_id & 0xfu) << 32;
    return 0;
}

uint32_t ar_prm_clock(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz)
{
    return ar_prm_clock_attr(out, capacity, port, token, clock_id, hz, 1);
}

uint32_t ar_prm_clock_attr(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz, uint32_t attribute)
{
    W w;
    begin(&w, out, capacity, port, AR_PRM_IID, token, hz ? AR_OP_PRM_REQUEST : AR_OP_PRM_RELEASE);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_PRM_IID, 0x0800102Cu);    /* audio hardware clock */
    put32(&w, 1); put32(&w, clock_id);
    if (hz) {put32(&w, hz); put32(&w, attribute); put32(&w, 0);}    /* frequency, attribute (1 "couple no"), default root */
    set32(&w, at + 8, w.n - at - PARAM_HEADER);                      /* exact size: the reference client does not pad these */
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_prm_vote(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t block, int enable)
{
    W w;
    begin(&w, out, capacity, port, AR_PRM_IID, token, enable ? AR_OP_PRM_REQUEST : AR_OP_PRM_RELEASE);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_PRM_IID, 0x08001032u);    /* hardware core */
    put32(&w, block);
    set32(&w, at + 8, w.n - at - PARAM_HEADER);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

int ar_parse(const uint8_t *in, uint32_t length, ArAnswer *a)
{
    GprPacket p;
    for (unsigned i = 0; i < sizeof *a; ++i) ((uint8_t *)a)[i] = 0;
    if (gpr_decode(in, length, &p) != GprOk) return ArBad;
    a->opcode = p.opcode; a->token = p.token; a->src_port = p.src_port; a->dst_port = p.dst_port; a->src_domain = p.src_domain;
    a->dst_domain = p.dst_domain; a->payload_bytes = p.payload_bytes;
    const uint8_t *d = p.payload;
    switch (p.opcode) {
    case GPR_OP_BASIC_RESULT:
        if (p.payload_bytes < 8) return ArBad;
        a->result_opcode = le32(d); a->status = le32(d + 4);
        return ArBasicResult;
    case AR_OP_PRM_REQUEST_DONE:
    case AR_OP_PRM_RELEASE_DONE:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d + (p.payload_bytes >= 8 ? 4 : 0));
        return ArPrmDone;
    case GPR_OP_APM_SPF_STATE:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d);
        return ArFrameworkState;
    case AR_OP_MEM_MAP_DONE:
        if (p.payload_bytes < 4) return ArBad;
        a->handle = le32(d);
        return ArMapped;
    case AR_OP_RSP_GET_CFG:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d);
        if (p.payload_bytes > 4) {
            const uint32_t copy = p.payload_bytes - 4u;
            a->cfg_bytes = copy < AR_GET_CFG_MAX_DATA ? copy : AR_GET_CFG_MAX_DATA;
            for (uint32_t i = 0; i < a->cfg_bytes; ++i) a->cfg_data[i] = d[4u + i];
        }
        return ArGetCfgDone;
    case AR_OP_WRITE_DONE:
        if (p.payload_bytes < 16) return ArBad;
        a->address = le32(d) | (uint64_t)le32(d + 4) << 32; a->handle = le32(d + 8); a->status = le32(d + 12);
        return ArWriteDone;
    case AR_OP_READ_DONE:
        /* The SPF layout is 56 bytes. The Linux AudioReach V2 ABI adds a
         * byte offset immediately after data_size (60 bytes in total). */
        if (p.payload_bytes != AR_READ_DONE_BYTES && p.payload_bytes != AR_READ_DONE_BYTES + 4) return ArBad;
        a->status = le32(d); a->address = le32(d + 4) | (uint64_t)le32(d + 8) << 32;
        a->handle = le32(d + 12); a->data_bytes = le32(d + 16);
        if (p.payload_bytes == AR_READ_DONE_BYTES + 4) {
            a->offset = le32(d + 20);
            d += 4;
        }
        a->timestamp = le32(d + 20) | (uint64_t)le32(d + 24) << 32;
        a->flags = le32(d + 28); a->num_frames = le32(d + 32); a->md_status = le32(d + 36);
        a->md_address = le32(d + 40) | (uint64_t)le32(d + 44) << 32;
        a->md_handle = le32(d + 48); a->md_bytes = le32(d + 52);
        return ArReadDone;
    default:
        return ArUnknown;
    }
}

/* -------------------------------------------------------------------------------------------------- Project-SunUEFI phases 1-3 */

uint32_t ar_open_speaker_protected_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sgs[] = {
        {AR_SG_SPEAKER, PERF_LOW_LATENCY, DIR_RX, SCENARIO_NONE},
        {AR_SG_SPEAKER_VI_TX, PERF_LOW_LATENCY, DIR_TX, SCENARIO_NONE},
    };
    static const Container cs[] = {
        {AR_SG_SPEAKER, CONTAINER_GC, POS_GLOBAL_DEV, STACK},
        {0x5250u, CONTAINER_GC, POS_GLOBAL_DEV, 4096u},
        {0x5256u, CONTAINER_GC, POS_GLOBAL_DEV, 4096u},
        {0x5122u, CONTAINER_GC, POS_GLOBAL_DEV, 4096u},
    };
    static const ModuleEx ms[] = {
        {AR_SG_SPEAKER, AR_SG_SPEAKER, AR_MOD_LOG, AR_IID_SPK_LOG, 1, 1},
        {AR_SG_SPEAKER, AR_SG_SPEAKER, AR_MOD_MFC, AR_IID_SPK_MFC, 1, 1},
        {AR_SG_SPEAKER, 0x5250u, AR_MOD_FOURSEMI_RX, AR_IID_SPK_FSM_RX, 1, 1},
        {AR_SG_SPEAKER, 0x5256u, AR_MOD_TDM_SINK, AR_IID_SPK_TDM, 1, 0},
        {AR_SG_SPEAKER_VI_TX, 0x5122u, AR_MOD_TDM_SOURCE, AR_IID_SPK_TDM_TX, 0, 1},
        {AR_SG_SPEAKER_VI_TX, 0x5122u, AR_MOD_FOURSEMI_TX, AR_IID_SPK_FSM_TX, 1, 1},
    };
    static const Link ls[] = {
        {AR_IID_SPK_LOG, AR_IID_SPK_MFC},
        {AR_IID_SPK_MFC, AR_IID_SPK_FSM_RX},
        {AR_IID_SPK_FSM_RX, AR_IID_SPK_TDM},
        {AR_IID_SPK_TDM_TX, AR_IID_SPK_FSM_TX},
    };
    static const CtrlLink ctrl = {
        AR_IID_SPK_FSM_TX, 0x80000000u,
        AR_IID_SPK_FSM_RX, 0x80000000u,
        AR_VI_FEEDBACK_INTENT,
    };
    return graph_open_ex(out, capacity, port, token, sgs, 2, cs, 4, ms, 6, ls, 4, &ctrl);
}

uint32_t ar_config_speaker_tdm_tx(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                                  const ArTdm *t, const ArFormat *f)
{
    if (!t || !format_ok(f) || f->channels != t->slots || f->bits != t->slot_width) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_IID_SPK_TDM_TX, PARAM_TDM_INTF);
    put32(&w, t->lpaif_type); put32(&w, t->intf_idx); put16(&w, t->sync_src); put16(&w, t->data_out_enable);
    put32(&w, t->slot_mask); put16(&w, t->slots); put16(&w, t->slot_width); put16(&w, t->sync_mode); put16(&w, t->invert_sync);
    put16(&w, t->data_delay); put16(&w, 0);
    param_end(&w, at);
    hw_ep_mf(&w, AR_IID_SPK_TDM_TX, f);
    frame_size_factor(&w, AR_IID_SPK_TDM_TX);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_set_cfg_oob(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                        uint64_t dsp_addr, uint32_t mem_handle, uint32_t payload_bytes)
{
    if (!mem_handle || payload_bytes < PARAM_HEADER || (payload_bytes & 3u)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    put32(&w, (uint32_t)dsp_addr);
    put32(&w, (uint32_t)(dsp_addr >> 32));
    put32(&w, mem_handle);
    put32(&w, payload_bytes);
    return finish(&w);
}

int ar_check_cfg_oob_status(const uint8_t *buf, uint32_t size)
{
    if (!buf || size < PARAM_HEADER) return -1;
    uint32_t off = 0;
    while (off < size) {
        if (size - off < PARAM_HEADER) return -1;
        const uint32_t len = le32(buf + off + 8u);
        const uint32_t err = le32(buf + off + 12u);
        if (err != 0u || len > size - off - PARAM_HEADER) return -1;
        const uint32_t padded = align8(len);
        if (PARAM_HEADER + padded > size - off) return -1;
        off += PARAM_HEADER + padded;
    }
    return 0;
}

uint32_t ar_get_cfg_inband(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                           uint32_t iid, uint32_t pid, uint32_t payload_bytes)
{
    const uint32_t padded = align8(payload_bytes);
    if (!payload_bytes || PARAM_HEADER + padded > AR_GET_CFG_MAX_DATA) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_GET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, iid, pid);
    pad_to(&w, w.n + padded);
    set32(&w, at + 8u, payload_bytes);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_foursemi_re25_packet(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                                 const uint32_t re25[4])
{
    if (!re25) return 0;
    for (unsigned i = 0; i < 4u; ++i) {
        if (re25[i] < AR_RE25_MIN_Q12 || re25[i] > AR_RE25_MAX_Q12) return 0;
    }
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_IID_SPK_FSM_RX, AR_FSM_RE25);
    put16(&w, 0u);  /* version */
    put16(&w, 4u);  /* speaker count */
    for (unsigned i = 0; i < 4u; ++i) {
        put16(&w, 0u);       /* trim */
        put16(&w, 0u);       /* channel */
        put32(&w, re25[i]);  /* Q12 resistance */
    }
    pad_to(&w, at + align8(w.n - at));
    set32(&w, at + 8u, 36u); /* exact fsm_calibration size */
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

int ar_foursemi_verify_re25_reply(const uint8_t *cfg_data, uint32_t cfg_bytes, const uint32_t expected[4])
{
    if (!cfg_data || !expected || cfg_bytes < PARAM_HEADER + 36u) return -1;
    if (le32(cfg_data + 0u) != AR_IID_SPK_FSM_RX || le32(cfg_data + 4u) != AR_FSM_RE25 ||
        le32(cfg_data + 8u) != 36u || le32(cfg_data + 12u) != 0u) return -1;
    const uint8_t *body = cfg_data + PARAM_HEADER;
    const uint16_t count = (uint16_t)((uint16_t)body[2] | ((uint16_t)body[3] << 8));
    if (count != 4u) return -1;
    for (unsigned i = 0; i < 4u; ++i) {
        if (le32(body + 4u + i * 8u + 4u) != expected[i]) return -1;
    }
    return 0;
}

int ar_foursemi_parse_bsg_reply(const uint8_t *cfg_data, uint32_t cfg_bytes, ArFsmBsgConfig *out)
{
    if (!cfg_data || !out || cfg_bytes < PARAM_HEADER + 32u) return -1;
    if (le32(cfg_data + 0u) != AR_IID_SPK_FSM_RX || le32(cfg_data + 4u) != AR_FSM_BSG_CFG ||
        le32(cfg_data + 8u) != 32u || le32(cfg_data + 12u) != 0u) return -1;
    const uint8_t *b = cfg_data + PARAM_HEADER;
    out->voltage_mode = le32(b + 0u);
    out->voltage_enabled = le32(b + 4u);
    out->interval_ms = le32(b + 8u);
    out->voltage_step_uv = le32(b + 12u);
    out->temperature_mode = le32(b + 16u);
    out->temperature_enabled = le32(b + 20u);
    out->temperature_interval_ms = le32(b + 24u);
    out->temperature_step = le32(b + 28u);
    if (out->voltage_mode != 1u || out->voltage_enabled != 1u ||
        out->interval_ms < 100u || out->interval_ms > 60000u ||
        out->temperature_enabled != 0u) return -1;
    return 0;
}

uint32_t ar_foursemi_battery_packet(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                                    uint32_t voltage_uv, int has_temp, int32_t temp_deci_c)
{
    if (!voltage_uv) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_IID_SPK_FSM_RX, AR_FSM_BATTERY);
    put32(&w, 1u);
    put32(&w, voltage_uv);
    put32(&w, has_temp ? 3u : 0u);
    put32(&w, has_temp ? (uint32_t)temp_deci_c : 0u);
    set32(&w, at + 8u, 16u);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_open_speaker_dap_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_PLAY, PERF_LOW_LATENCY, DIR_RX, SCENARIO_PLAYBACK};
    static const Container c = {AR_SG_PLAY, CONTAINER_GC, POS_STREAM, STACK};
    static const Module m[] = {
        {AR_MOD_WR_SHMEM, AR_IID_PLAY_SHMEM, 0, 1},
        {AR_MOD_PCM_DEC, AR_IID_PLAY_DEC, 1, 1},
        {AR_MOD_PCM_CNV, AR_IID_PLAY_CNV, 1, 1},
        {AR_MOD_LOG, AR_IID_PLAY_LOG, 1, 1},
        {AR_MOD_DOLBY_DAP, AR_IID_PLAY_DAP, 1, 1},
    };
    static const Link l[] = {
        {AR_IID_PLAY_SHMEM, AR_IID_PLAY_DEC},
        {AR_IID_PLAY_DEC, AR_IID_PLAY_CNV},
        {AR_IID_PLAY_CNV, AR_IID_PLAY_LOG},
        {AR_IID_PLAY_LOG, AR_IID_PLAY_DAP},
        {AR_IID_PLAY_DAP, AR_IID_SPK_LOG},
    };
    return graph_open(out, capacity, port, token, &sg, &c, m, 5, l, 5);
}

int32_t ar_dap_level_q4_from_percent(int percent, int muted)
{
    if (muted || percent <= 0) return AR_DAP_LEVEL_MIN;
    if (percent >= 100) return 0;
    /* OutputVolume.h: 0.6 dB per step below 0 dB -> in Q4 dB: (percent - 100) * 6 * 16 / 10 = * 48 / 5. */
    const int32_t q4 = ((percent - 100) * 48) / 5;
    if (q4 < AR_DAP_LEVEL_MIN) return AR_DAP_LEVEL_MIN;
    if (q4 > 0) return 0;
    return q4;
}

uint32_t ar_dap_level_packet(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                             int32_t level_q4, int include_enable, uint32_t enable)
{
    if (level_q4 < AR_DAP_LEVEL_MIN || level_q4 > 0) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    if (include_enable) {
        const uint32_t at = param_begin(&w, AR_IID_PLAY_DAP, AR_PARAM_MODULE_ENABLE);
        put32(&w, enable ? 1u : 0u);
        put32(&w, 0u);
        set32(&w, at + 8u, 4u);
    }
    const uint32_t at = param_begin(&w, AR_IID_PLAY_DAP, AR_DAP_PREGAIN);
    put32(&w, (uint32_t)level_q4);
    put32(&w, 0u);
    set32(&w, at + 8u, 4u);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_open_mic_dsp_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_MIC, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container cs[] = {
        {AR_SG_MIC, CONTAINER_GC, POS_GLOBAL_DEV, STACK},
        {0x5123u, CONTAINER_SC, POS_STR_DEV, 4096u},
        {0x5124u, CONTAINER_GC, POS_UNSPEC, 2048u},
    };
    static const ModuleEx ms[] = {
        {AR_SG_MIC, AR_SG_MIC, AR_MOD_CODEC_DMA_SOURCE, AR_IID_MIC_DMA, 0, 1},
        {AR_SG_MIC, 0x5123u, AR_MOD_MFC, AR_IID_MIC_MFC, 1, 1},
        {AR_SG_MIC, 0x5123u, AR_MOD_MI_ADC_SWITCH, AR_IID_MIC_ADC, 1, 1},
        {AR_SG_MIC, 0x5123u, AR_MOD_MULTI_STAGE_IIR, AR_IID_MIC_IIR, 1, 1},
        {AR_SG_MIC, 0x5123u, AR_MOD_IIR_MBDRC, AR_IID_MIC_DRC, 1, 1},
        {AR_SG_MIC, 0x5124u, AR_MOD_MI_RECORDER_NS, AR_IID_MIC_NS, 1, 1},
    };
    static const Link ls[] = {
        {AR_IID_MIC_DMA, AR_IID_MIC_MFC},
        {AR_IID_MIC_MFC, AR_IID_MIC_ADC},
        {AR_IID_MIC_ADC, AR_IID_MIC_IIR},
        {AR_IID_MIC_IIR, AR_IID_MIC_DRC},
        {AR_IID_MIC_DRC, AR_IID_MIC_NS},
    };
    static const CtrlLink ctrl = {
        AR_IID_MIC_ADC, 0x80000001u,
        AR_IID_MIC_NS, 0x80000000u,
        AR_MI_RECORDER_INTENT,
    };
    return graph_open_ex(out, capacity, port, token, &sg, 1, cs, 3, ms, 6, ls, 5, &ctrl);
}

uint32_t ar_open_capture_dsp_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_CAPTURE, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_CAPTURE, CONTAINER_GC, POS_GLOBAL_DEV, STACK};
    static const Module m[] = {
        {AR_MOD_LOG, AR_IID_CAP_LOG, 1, 1},
        {AR_MOD_MFC, AR_IID_CAP_MFC, 1, 1},
        {AR_MOD_PCM_CNV, AR_IID_CAP_CNV, 1, 1},
        {AR_MOD_PCM_ENC, AR_IID_CAP_ENC, 1, 1},
        {AR_MOD_RD_SHMEM, AR_IID_CAP_SHMEM, 1, 0},
    };
    static const Link l[] = {
        {AR_IID_MIC_NS, AR_IID_CAP_LOG},
        {AR_IID_CAP_LOG, AR_IID_CAP_MFC},
        {AR_IID_CAP_MFC, AR_IID_CAP_CNV},
        {AR_IID_CAP_CNV, AR_IID_CAP_ENC},
        {AR_IID_CAP_ENC, AR_IID_CAP_SHMEM},
    };
    return graph_open(out, capacity, port, token, &sg, &c, m, 5, l, 5);
}

uint32_t ar_config_mic_mfc(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    mfc_output(&w, AR_IID_MIC_MFC, f, 1);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}
