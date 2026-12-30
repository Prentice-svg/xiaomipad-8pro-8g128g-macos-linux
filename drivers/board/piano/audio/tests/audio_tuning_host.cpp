// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Project-SunUEFI phases 1-3 AudioReach tuning support:
// PAT1 container validation, FourSemi TX/RX + VI ctrl link + Re25/BSG/battery,
// Dolby DAP + DAP_PREGAIN, stereo dual-mic DSP chain, and full ArSeq unwinds.
// Uses synthetic fixtures only (zero proprietary OEM blobs).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "AudioTuning.h"
#include "AudioSequence.h"
#include "Sm8750AudioReach.h"
#include "Sm8750Gpr.h"
#include "Fs19xx.h"

namespace {

unsigned gChecks;
#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);   \
            std::exit(1);                                                           \
        }                                                                           \
        ++gChecks;                                                                  \
    } while (0)

uint32_t le32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void put32(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back(uint8_t(x & 0xffu));
    v.push_back(uint8_t((x >> 8) & 0xffu));
    v.push_back(uint8_t((x >> 16) & 0xffu));
    v.push_back(uint8_t((x >> 24) & 0xffu));
}
void put32At(std::vector<uint8_t> &v, size_t off, uint32_t x) {
    v[off + 0] = uint8_t(x & 0xffu);
    v[off + 1] = uint8_t((x >> 8) & 0xffu);
    v[off + 2] = uint8_t((x >> 16) & 0xffu);
    v[off + 3] = uint8_t((x >> 24) & 0xffu);
}

void appendParam(std::vector<uint8_t> &out, uint32_t iid, uint32_t pid, const std::vector<uint8_t> &body) {
    put32(out, iid);
    put32(out, pid);
    put32(out, uint32_t(body.size()));
    put32(out, 0u);
    out.insert(out.end(), body.begin(), body.end());
    while (out.size() & 7u) out.push_back(0u);
}

std::vector<uint8_t> buildPat1(const std::vector<std::pair<uint32_t, std::vector<uint8_t>>> &sections, uint32_t flags) {
    std::vector<uint8_t> tail;
    tail.resize(sections.size() * AUDIO_TUNING_ENTRY_BYTES, 0u);
    uint32_t offset = uint32_t(AUDIO_TUNING_HEADER_BYTES + tail.size());
    for (size_t i = 0; i < sections.size(); ++i) {
        while (offset & 7u) { tail.push_back(0u); ++offset; }
        put32At(tail, i * AUDIO_TUNING_ENTRY_BYTES + 0, sections[i].first);
        put32At(tail, i * AUDIO_TUNING_ENTRY_BYTES + 4, offset);
        put32At(tail, i * AUDIO_TUNING_ENTRY_BYTES + 8, uint32_t(sections[i].second.size()));
        put32At(tail, i * AUDIO_TUNING_ENTRY_BYTES + 12, 0u);
        tail.insert(tail.end(), sections[i].second.begin(), sections[i].second.end());
        offset += uint32_t(sections[i].second.size());
    }
    const uint32_t crc = audio_tuning_crc32(tail.data(), uint32_t(tail.size()));
    std::vector<uint8_t> blob;
    put32(blob, AUDIO_TUNING_MAGIC);
    put32(blob, AUDIO_TUNING_VERSION);
    put32(blob, AUDIO_TUNING_HEADER_BYTES);
    put32(blob, uint32_t(AUDIO_TUNING_HEADER_BYTES + tail.size()));
    put32(blob, crc);
    put32(blob, uint32_t(sections.size()));
    put32(blob, flags);
    put32(blob, 0u);
    blob.insert(blob.end(), tail.begin(), tail.end());
    return blob;
}

void testPat1Parser() {
    std::vector<uint8_t> re25;
    for (uint32_t r : {29000u, 29100u, 30200u, 30300u}) put32(re25, r);

    std::vector<uint8_t> tdmRx, tdmTx, fsmRx, fsmTx, dap, micAdc, micIir, micDrc, micNs;
    appendParam(tdmRx, AR_IID_SPK_TDM, 0x0800106au, {2, 0, 0, 0});
    appendParam(tdmTx, AR_IID_SPK_TDM_TX, 0x0800106au, {1, 0, 0, 0});
    std::vector<uint8_t> dbca(6180, 0x42u);
    dbca[4] = 'D'; dbca[5] = 'B'; dbca[6] = 'C'; dbca[7] = 'A';
    appendParam(fsmRx, AR_IID_SPK_FSM_RX, 0x10001fb0u, dbca);
    appendParam(fsmRx, AR_IID_SPK_FSM_RX, 0x11111611u, {1, 0, 0, 0});
    appendParam(fsmTx, AR_IID_SPK_FSM_TX, 0x11111601u, {1, 0, 0, 0});
    appendParam(dap, AR_IID_PLAY_DAP, AR_DAP_PREGAIN, {0, 0, 0, 0});
    appendParam(dap, AR_IID_PLAY_DAP, AR_PARAM_MODULE_ENABLE, {1, 0, 0, 0});
    appendParam(micAdc, AR_IID_MIC_ADC, 0x1000a000u, {1, 0, 0, 0});
    appendParam(micIir, AR_IID_MIC_IIR, AR_PARAM_MODULE_ENABLE, {1, 0, 0, 0});
    appendParam(micDrc, AR_IID_MIC_DRC, AR_PARAM_MODULE_ENABLE, {1, 0, 0, 0});
    appendParam(micNs, AR_IID_MIC_NS, 0x1000a621u, {1, 0, 0, 0});

    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> secs = {
        {PAT_SEC_RE25, re25}, {PAT_SEC_TDM_RX, tdmRx}, {PAT_SEC_TDM_TX, tdmTx},
        {PAT_SEC_FSM_RX, fsmRx}, {PAT_SEC_FSM_TX, fsmTx}, {PAT_SEC_DOLBY_DAP, dap},
        {PAT_SEC_MIC_ADC, micAdc}, {PAT_SEC_MIC_IIR, micIir}, {PAT_SEC_MIC_DRC, micDrc}, {PAT_SEC_MIC_NS, micNs},
    };
    auto blob = buildPat1(secs, AUDIO_TUNING_FLAG_HAS_RE25);
    AudioTuningPack pack{};
    CHECK(audio_tuning_parse(blob.data(), uint32_t(blob.size()), &pack) == AUDIO_TUNING_OK);
    CHECK(audio_tuning_has_speaker_prot(&pack) == 1);
    CHECK(audio_tuning_has_dap(&pack) == 1);
    CHECK(audio_tuning_has_mic_dsp(&pack) == 1);
    CHECK(pack.re25[0] == 29000u && pack.re25[3] == 30300u);

    // Corrupt CRC.
    blob[blob.size() - 1] ^= 0x01u;
    CHECK(audio_tuning_parse(blob.data(), uint32_t(blob.size()), &pack) == AUDIO_TUNING_ERR_CRC);
    blob[blob.size() - 1] ^= 0x01u;

    // Bad magic & version.
    blob[0] ^= 0xffu;
    CHECK(audio_tuning_parse(blob.data(), uint32_t(blob.size()), &pack) == AUDIO_TUNING_ERR_MAGIC);
    blob[0] ^= 0xffu;
    blob[4] = 2u;
    CHECK(audio_tuning_parse(blob.data(), uint32_t(blob.size()), &pack) == AUDIO_TUNING_ERR_VERSION);

    // Re25 out of range rejected.
    std::vector<uint8_t> badRe25;
    for (uint32_t r : {10000u, 29100u, 30200u, 30300u}) put32(badRe25, r);
    auto badBlob = buildPat1({{PAT_SEC_RE25, badRe25}}, AUDIO_TUNING_FLAG_HAS_RE25);
    CHECK(audio_tuning_parse(badBlob.data(), uint32_t(badBlob.size()), &pack) == AUDIO_TUNING_ERR_RE25);

    // Missing Re25 with HAS_RE25 flag rejected; without flag disables protection (fail-closed!).
    auto noRe25Flag = buildPat1({{PAT_SEC_DOLBY_DAP, dap}}, AUDIO_TUNING_FLAG_HAS_RE25);
    CHECK(audio_tuning_parse(noRe25Flag.data(), uint32_t(noRe25Flag.size()), &pack) == AUDIO_TUNING_ERR_RE25);
    auto noRe25 = buildPat1({{PAT_SEC_DOLBY_DAP, dap}}, 0u);
    CHECK(audio_tuning_parse(noRe25.data(), uint32_t(noRe25.size()), &pack) == AUDIO_TUNING_OK);
    CHECK(audio_tuning_has_speaker_prot(&pack) == 0);
    CHECK(audio_tuning_has_dap(&pack) == 1);

    // Patch DAP_PREGAIN and enable in mutable buffer.
    CHECK(audio_tuning_patch_dap_level(dap.data(), uint32_t(dap.size()), AR_IID_PLAY_DAP, -835, 0u) == AUDIO_TUNING_OK);
    CHECK(int32_t(le32(dap.data() + 16)) == -835);
    CHECK(le32(dap.data() + 24 + 16) == 0u);
    CHECK(audio_tuning_patch_dap_level(dap.data(), uint32_t(dap.size()), AR_IID_PLAY_DAP, -160, 1u) == AUDIO_TUNING_OK);
    CHECK(int32_t(le32(dap.data() + 16)) == -160);
    CHECK(le32(dap.data() + 24 + 16) == 1u);
    // Rejects wrong instance ID.
    CHECK(audio_tuning_patch_dap_level(dap.data(), uint32_t(dap.size()), 0x1234u, 0, 1u) == AUDIO_TUNING_ERR_PARAMS);
    // Rejects non-zero error_code in OOB status check.
    dap[12] = 1u;
    CHECK(ar_check_cfg_oob_status(dap.data(), uint32_t(dap.size())) == -1);
}

void testPacketsAndHelpers() {
    uint8_t pkt[GPR_MAX_PACKET];
    GprPacket g{};
    uint32_t n = ar_open_speaker_protected_device(pkt, sizeof pkt, AR_PORT_APM, 10u);
    CHECK(n > 0 && n <= GPR_MAX_PACKET && gpr_decode(pkt, n, &g) == GprOk && g.opcode == AR_OP_GRAPH_OPEN);

    n = ar_open_speaker_dap_stream(pkt, sizeof pkt, AR_PORT_APM, 11u);
    CHECK(n > 0 && n <= GPR_MAX_PACKET && gpr_decode(pkt, n, &g) == GprOk && g.opcode == AR_OP_GRAPH_OPEN);

    n = ar_open_mic_dsp_device(pkt, sizeof pkt, AR_PORT_APM, 12u);
    CHECK(n > 0 && n <= GPR_MAX_PACKET && gpr_decode(pkt, n, &g) == GprOk && g.opcode == AR_OP_GRAPH_OPEN);

    n = ar_open_capture_dsp_stream(pkt, sizeof pkt, AR_PORT_APM, 13u);
    CHECK(n > 0 && n <= GPR_MAX_PACKET && gpr_decode(pkt, n, &g) == GprOk && g.opcode == AR_OP_GRAPH_OPEN);

    // OOB SET_CFG packet exact layout.
    n = ar_set_cfg_oob(pkt, sizeof pkt, AR_PORT_APM, 14u, 0x140030000ull, 0xabcd1234u, 6196u);
    CHECK(n == 40u && gpr_decode(pkt, n, &g) == GprOk && g.opcode == AR_OP_SET_CFG);
    CHECK(le32(g.payload + 0) == 0x40030000u && le32(g.payload + 4) == 1u);
    CHECK(le32(g.payload + 8) == 0xabcd1234u && le32(g.payload + 12) == 6196u);

    // DAP_PREGAIN Q4 mapping matches OutputVolume.h curve and bypass threshold -831.
    CHECK(ar_dap_level_q4_from_percent(100, 0) == 0);
    CHECK(ar_dap_level_q4_from_percent(0, 0) == AR_DAP_LEVEL_MIN);
    CHECK(ar_dap_level_q4_from_percent(80, 1) == AR_DAP_LEVEL_MIN);
    CHECK(ar_dap_level_q4_from_percent(13, 0) <= AR_DAP_BYPASS_LEVEL);
    CHECK(ar_dap_level_q4_from_percent(14, 0) > AR_DAP_BYPASS_LEVEL);
    n = ar_dap_level_packet(pkt, sizeof pkt, AR_PORT_APM, 15u, -192, 1, 1u);
    CHECK(n > 0 && gpr_decode(pkt, n, &g) == GprOk && g.opcode == AR_OP_SET_CFG);
    CHECK(le32(g.payload + 12) == 48u);  // 2 params * (16 + 8)

    // FourSemi Re25 packet validation.
    const uint32_t goodRe25[4] = {29000u, 29100u, 30200u, 30300u};
    const uint32_t badRe25[4] = {20000u, 29100u, 30200u, 30300u};
    CHECK(ar_foursemi_re25_packet(pkt, sizeof pkt, AR_PORT_APM, 16u, badRe25) == 0u);
    n = ar_foursemi_re25_packet(pkt, sizeof pkt, AR_PORT_APM, 16u, goodRe25);
    CHECK(n > 0 && gpr_decode(pkt, n, &g) == GprOk && le32(g.payload + 16 + 8) == 36u);

    // FourSemi battery packet (initial with temp & periodic without temp).
    n = ar_foursemi_battery_packet(pkt, sizeof pkt, AR_PORT_APM, 17u, 8200000u, 1, 285);
    CHECK(n > 0 && gpr_decode(pkt, n, &g) == GprOk);
    CHECK(le32(g.payload + 32) == 1u && le32(g.payload + 36) == 8200000u);
    CHECK(le32(g.payload + 40) == 3u && le32(g.payload + 44) == 285u);
    n = ar_foursemi_battery_packet(pkt, sizeof pkt, AR_PORT_APM, 18u, 8100000u, 0, 0);
    CHECK(n > 0 && gpr_decode(pkt, n, &g) == GprOk && le32(g.payload + 40) == 0u);
}

struct MockDsp {
    uint32_t nextHandle = 0x100u;
    uint32_t re25[4] = {};
    bool corruptRe25Readback = false;
    bool injectOobError = false;
    uint8_t *oobVirt = nullptr;
    uint32_t oobBytes = 0;
    int sinkOnCalls = 0;
    int sinkOffCalls = 0;
    int closedVi = 0, closedRx = 0, closedStr = 0;
    int closedMic = 0, closedCap = 0;
    int unmappedCount = 0;
};

int mockSinkOn(void *owner) { static_cast<MockDsp *>(owner)->sinkOnCalls++; return 0; }
int mockSinkOff(void *owner) { static_cast<MockDsp *>(owner)->sinkOffCalls++; return 0; }

uint32_t mockReply(MockDsp &d, const uint8_t *req, uint32_t reqLen, uint8_t *out, uint32_t cap) {
    GprPacket p{};
    CHECK(gpr_decode(req, reqLen, &p) == GprOk);
    GprPacket r{};
    r.dst_domain = GPR_DOMAIN_APPS;
    r.src_domain = GPR_DOMAIN_ADSP;
    r.src_port = p.dst_port;
    r.dst_port = p.src_port;
    r.token = p.token;
    if (p.opcode == AR_OP_PRM_REQUEST || p.opcode == AR_OP_PRM_RELEASE) {
        r.opcode = (p.opcode == AR_OP_PRM_REQUEST) ? AR_OP_PRM_REQUEST_DONE : AR_OP_PRM_RELEASE_DONE;
        uint32_t w[2] = {p.opcode, 0u};
        return gpr_encode(out, cap, &r, w, sizeof w);
    }
    if (p.opcode == AR_OP_MEM_MAP) {
        r.opcode = AR_OP_MEM_MAP_DONE;
        uint32_t h = d.nextHandle++;
        return gpr_encode(out, cap, &r, &h, 4u);
    }
    if (p.opcode == AR_OP_MEM_UNMAP) d.unmappedCount++;
    if (p.opcode == AR_OP_GRAPH_CLOSE && p.payload_bytes >= 40u) {
        uint32_t cnt = le32(p.payload + 32u);
        for (uint32_t i = 0; i < cnt && 36u + i * 4u + 4u <= p.payload_bytes; ++i) {
            uint32_t sg = le32(p.payload + 36u + i * 4u);
            if (sg == AR_SG_SPEAKER_VI_TX) d.closedVi++;
            else if (sg == AR_SG_SPEAKER) d.closedRx++;
            else if (sg == AR_SG_PLAY) d.closedStr++;
            else if (sg == AR_SG_MIC) d.closedMic++;
            else if (sg == AR_SG_CAPTURE) d.closedCap++;
        }
    }
    if (p.opcode == AR_OP_SET_CFG && d.injectOobError && p.payload_bytes == 16u && d.oobVirt) {
        // Set error_code=1 on first param inside OOB buffer.
        d.oobVirt[12] = 1u;
    }
    if (p.opcode == AR_OP_SET_CFG && p.payload_bytes >= 16u + 16u + 36u &&
        le32(p.payload + 20u) == AR_FSM_RE25) {
        for (unsigned i = 0; i < 4u; ++i) d.re25[i] = le32(p.payload + 16u + 16u + 4u + i * 8u + 4u);
    }
    if (p.opcode == AR_OP_GET_CFG) {
        uint32_t iid = le32(p.payload + 16u);
        uint32_t pid = le32(p.payload + 20u);
        uint32_t sz = le32(p.payload + 24u);
        std::vector<uint8_t> rep;
        put32(rep, 0u);  // status
        put32(rep, iid);
        put32(rep, pid);
        put32(rep, sz);
        put32(rep, 0u);
        if (pid == AR_FSM_RE25) {
            put32(rep, 4u << 16);
            for (unsigned i = 0; i < 4u; ++i) {
                put32(rep, 0u);
                put32(rep, d.re25[i] ^ (d.corruptRe25Readback && i == 2 ? 1u : 0u));
            }
        } else if (pid == AR_FSM_BSG_CFG) {
            for (uint32_t x : {1u, 1u, 5000u, 50000u, 0u, 0u, 0u, 0u}) put32(rep, x);
        }
        r.opcode = AR_OP_RSP_GET_CFG;
        return gpr_encode(out, cap, &r, rep.data(), uint32_t(rep.size()));
    }
    r.opcode = GPR_OP_BASIC_RESULT;
    uint32_t w[2] = {p.opcode, 0u};
    return gpr_encode(out, cap, &r, w, sizeof w);
}

void runSpeakerSequence(bool corruptRe25, bool oobErr) {
    uint8_t oob[8192] = {};
    std::vector<uint8_t> tdmRx, tdmTx, fsmRx, fsmTx, dap;
    appendParam(tdmRx, AR_IID_SPK_TDM, 0x0800106au, {2, 0, 0, 0});
    appendParam(tdmTx, AR_IID_SPK_TDM_TX, 0x0800106au, {1, 0, 0, 0});
    std::vector<uint8_t> dbca(6180, 0x11u);
    dbca[4] = 'D'; dbca[5] = 'B'; dbca[6] = 'C'; dbca[7] = 'A';
    appendParam(fsmRx, AR_IID_SPK_FSM_RX, 0x10001fb0u, dbca);
    appendParam(fsmTx, AR_IID_SPK_FSM_TX, 0x11111601u, {1, 0, 0, 0});
    appendParam(dap, AR_IID_PLAY_DAP, AR_DAP_PREGAIN, {0, 0, 0, 0});
    appendParam(dap, AR_IID_PLAY_DAP, AR_PARAM_MODULE_ENABLE, {1, 0, 0, 0});

    MockDsp dsp{};
    dsp.corruptRe25Readback = corruptRe25;
    dsp.injectOobError = oobErr;
    dsp.oobVirt = oob;
    dsp.oobBytes = sizeof oob;

    ArPlaybackPlan plan{};
    ar_speaker_defaults(&plan);
    plan.buffer_phys = 0x40000000ull;
    plan.buffer_bytes = 65536u;
    plan.oob_phys = 0x40030000ull;
    plan.oob_bytes = sizeof oob;
    plan.oob_virt = oob;
    plan.tdm_rx_extra = tdmRx.data(); plan.tdm_rx_extra_bytes = uint32_t(tdmRx.size());
    plan.tdm_tx_extra = tdmTx.data(); plan.tdm_tx_extra_bytes = uint32_t(tdmTx.size());
    plan.fsm_rx_cfg = fsmRx.data(); plan.fsm_rx_cfg_bytes = uint32_t(fsmRx.size());
    plan.fsm_tx_cfg = fsmTx.data(); plan.fsm_tx_cfg_bytes = uint32_t(fsmTx.size());
    plan.dap_cfg = dap.data(); plan.dap_cfg_bytes = uint32_t(dap.size());
    plan.re25[0] = 29000u; plan.re25[1] = 29100u; plan.re25[2] = 30200u; plan.re25[3] = 30300u;
    plan.battery_uv = 8200000u; plan.battery_has_temp = 1; plan.battery_temp_deci_c = 285;
    plan.owner = &dsp; plan.sink_on = mockSinkOn; plan.sink_off = mockSinkOff;

    unsigned count = 0;
    const ArStep *steps = ar_speaker_tuned_steps(1, 1, 0, 0, &count);
    ArSeq seq{};
    ar_seq_init(&seq, steps, count, AR_PORT_APM, AR_PORT_PRM, 0x1000u, &plan);

    uint8_t req[GPR_MAX_PACKET], rsp[GPR_MAX_PACKET];
    for (int iter = 0; iter < 128; ++iter) {
        uint32_t n = ar_seq_next(&seq, req, sizeof req);
        if (!n) {
            if (seq.state == ArSeqUp) {
                CHECK(!corruptRe25 && !oobErr);
                CHECK(plan.prot_verified == 1 && plan.dap_ready == 1);
                CHECK(plan.bsg_interval_ms == 5000u && plan.bsg_voltage_step_uv == 50000u);
                CHECK(dsp.sinkOnCalls == 1 && seq.handle != 0 && seq.oob_handle != 0 && seq.handle != seq.oob_handle);
                ar_seq_stop(&seq);
                continue;
            }
            break;
        }
        uint32_t rn = mockReply(dsp, req, n, rsp, sizeof rsp);
        CHECK(rn > 0);
        ar_seq_receive(&seq, rsp, rn);
    }

    if (corruptRe25 || oobErr) {
        CHECK(seq.state == ArSeqFailed);
        CHECK(plan.prot_verified == 0);
        CHECK(dsp.sinkOnCalls == 0);
    } else {
        CHECK(seq.state == ArSeqDown && seq.undo_errors == 0);
        CHECK(dsp.sinkOffCalls == 1 && dsp.closedVi == 1 && dsp.closedRx == 1 && dsp.closedStr == 1);
        CHECK(dsp.unmappedCount == 2);
    }
}

void testMicDspSequence() {
    uint8_t oob[4096] = {};
    std::vector<uint8_t> adc, iir, drc, ns;
    appendParam(adc, AR_IID_MIC_ADC, 0x1000a000u, {1, 0, 0, 0});
    appendParam(iir, AR_IID_MIC_IIR, AR_PARAM_MODULE_ENABLE, {1, 0, 0, 0});
    appendParam(drc, AR_IID_MIC_DRC, AR_PARAM_MODULE_ENABLE, {1, 0, 0, 0});
    appendParam(ns, AR_IID_MIC_NS, 0x1000a621u, {1, 0, 0, 0});

    MockDsp dsp{};
    dsp.oobVirt = oob;
    dsp.oobBytes = sizeof oob;

    ArMicPlan plan{};
    ar_mic_defaults(&plan);
    plan.device.bits = 24;
    plan.buffer_phys = 0x40010000ull;
    plan.buffer_bytes = 65536u;
    plan.oob_phys = 0x40038000ull;
    plan.oob_bytes = sizeof oob;
    plan.oob_virt = oob;
    plan.adc_cfg = adc.data(); plan.adc_cfg_bytes = uint32_t(adc.size());
    plan.iir_cfg = iir.data(); plan.iir_cfg_bytes = uint32_t(iir.size());
    plan.drc_cfg = drc.data(); plan.drc_cfg_bytes = uint32_t(drc.size());
    plan.ns_cfg = ns.data(); plan.ns_cfg_bytes = uint32_t(ns.size());

    unsigned count = 0;
    const ArStep *steps = ar_capture_dsp_graph_steps(&count);
    ArSeq seq{};
    ar_seq_init(&seq, steps, count, AR_PORT_APM, AR_PORT_PRM, 0x2000u, &plan);

    uint8_t req[GPR_MAX_PACKET], rsp[GPR_MAX_PACKET];
    for (int iter = 0; iter < 128; ++iter) {
        uint32_t n = ar_seq_next(&seq, req, sizeof req);
        if (!n) {
            if (seq.state == ArSeqUp) {
                CHECK(plan.dsp_ready == 1 && seq.handle != 0 && seq.oob_handle != 0);
                ar_seq_stop(&seq);
                continue;
            }
            break;
        }
        uint32_t rn = mockReply(dsp, req, n, rsp, sizeof rsp);
        CHECK(rn > 0);
        ar_seq_receive(&seq, rsp, rn);
    }
    CHECK(seq.state == ArSeqDown && seq.undo_errors == 0);
    CHECK(dsp.closedMic == 1 && dsp.closedCap == 1 && dsp.unmappedCount == 2);
}

}  // namespace

int main() {
    testPat1Parser();
    testPacketsAndHelpers();
    runSpeakerSequence(false, false);
    runSpeakerSequence(true, false);
    runSpeakerSequence(false, true);
    testMicDspSequence();
    CHECK(FS19XX_GAIN_CAP == 231u && FS19XX_GAIN_CAP_PROTECTED == 243u);
    std::printf("PASS audio_tuning_host: %u checks\n", gChecks);
    return 0;
}
