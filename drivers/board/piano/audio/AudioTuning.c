/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "AudioTuning.h"

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

uint32_t audio_tuning_crc32(const uint8_t *data, uint32_t length)
{
    uint32_t crc = 0xffffffffu;
    for (uint32_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8; ++b) {
            const uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

int audio_tuning_validate_params(const uint8_t *data, uint32_t size, uint32_t expected_iid)
{
    if (!data || !size || (size & 7u)) return AUDIO_TUNING_ERR_PARAMS;
    uint32_t off = 0;
    while (off < size) {
        if (size - off < 16u) return AUDIO_TUNING_ERR_PARAMS;
        const uint32_t iid = le32(data + off);
        const uint32_t psize = le32(data + off + 8u);
        const uint32_t err = le32(data + off + 12u);
        if (err != 0u) return AUDIO_TUNING_ERR_PARAMS;
        if (expected_iid && iid != expected_iid) return AUDIO_TUNING_ERR_PARAMS;
        if (psize > size - off - 16u) return AUDIO_TUNING_ERR_PARAMS;
        const uint32_t padded = (psize + 7u) & ~7u;
        if (16u + padded > size - off) return AUDIO_TUNING_ERR_PARAMS;
        off += 16u + padded;
    }
    return AUDIO_TUNING_OK;
}

int audio_tuning_parse(const uint8_t *data, uint32_t size, AudioTuningPack *out)
{
    if (!out) return AUDIO_TUNING_ERR_SIZE;
    for (unsigned i = 0; i < sizeof(*out); ++i) ((uint8_t *)out)[i] = 0;
    if (!data || size < AUDIO_TUNING_HEADER_BYTES) return AUDIO_TUNING_ERR_SHORT;
    if (size > AUDIO_TUNING_MAX_BYTES) return AUDIO_TUNING_ERR_SIZE;

    const uint32_t magic = le32(data + 0);
    const uint32_t version = le32(data + 4);
    const uint32_t hdr_bytes = le32(data + 8);
    const uint32_t total = le32(data + 12);
    const uint32_t crc = le32(data + 16);
    const uint32_t count = le32(data + 20);
    const uint32_t flags = le32(data + 24);

    if (magic != AUDIO_TUNING_MAGIC) return AUDIO_TUNING_ERR_MAGIC;
    if (version != AUDIO_TUNING_VERSION || hdr_bytes != AUDIO_TUNING_HEADER_BYTES) return AUDIO_TUNING_ERR_VERSION;
    if (total != size) return AUDIO_TUNING_ERR_SIZE;
    if (count > AUDIO_TUNING_MAX_SECTIONS) return AUDIO_TUNING_ERR_ENTRY;
    if (AUDIO_TUNING_HEADER_BYTES + count * AUDIO_TUNING_ENTRY_BYTES > size) return AUDIO_TUNING_ERR_ENTRY;
    if (audio_tuning_crc32(data + AUDIO_TUNING_HEADER_BYTES, size - AUDIO_TUNING_HEADER_BYTES) != crc)
        return AUDIO_TUNING_ERR_CRC;

    const uint32_t table_end = AUDIO_TUNING_HEADER_BYTES + count * AUDIO_TUNING_ENTRY_BYTES;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = data + AUDIO_TUNING_HEADER_BYTES + i * AUDIO_TUNING_ENTRY_BYTES;
        const uint32_t kind = le32(e + 0);
        const uint32_t off = le32(e + 4);
        const uint32_t len = le32(e + 8);
        if (!kind || off < table_end || (off & 7u) || off > size || len > size - off || !len)
            return AUDIO_TUNING_ERR_ENTRY;
        for (uint32_t j = 0; j < i; ++j) {
            if (out->sections[j].kind == kind) return AUDIO_TUNING_ERR_ENTRY;
        }
        out->sections[i].kind = kind;
        out->sections[i].data = data + off;
        out->sections[i].size = len;

        if (kind == PAT_SEC_RE25) {
            if (len != 16u) return AUDIO_TUNING_ERR_RE25;
            for (unsigned s = 0; s < 4u; ++s) {
                const uint32_t re = le32(data + off + s * 4u);
                if (re < AUDIO_RE25_MIN_Q12 || re > AUDIO_RE25_MAX_Q12) return AUDIO_TUNING_ERR_RE25;
                out->re25[s] = re;
            }
            out->has_re25 = 1;
        } else if (kind >= PAT_SEC_TDM_RX && kind <= PAT_SEC_MIC_NS) {
            if (audio_tuning_validate_params(data + off, len, 0u) != AUDIO_TUNING_OK)
                return AUDIO_TUNING_ERR_PARAMS;
        }
    }

    if ((flags & AUDIO_TUNING_FLAG_HAS_RE25) && !out->has_re25) return AUDIO_TUNING_ERR_RE25;
    out->total_bytes = total;
    out->flags = flags;
    out->section_count = count;
    return AUDIO_TUNING_OK;
}

const uint8_t *audio_tuning_section(const AudioTuningPack *pack, uint32_t kind, uint32_t *size)
{
    if (!pack) return 0;
    for (uint32_t i = 0; i < pack->section_count; ++i) {
        if (pack->sections[i].kind == kind) {
            if (size) *size = pack->sections[i].size;
            return pack->sections[i].data;
        }
    }
    if (size) *size = 0;
    return 0;
}

int audio_tuning_has_speaker_prot(const AudioTuningPack *pack)
{
    return pack && pack->has_re25 &&
           audio_tuning_section(pack, PAT_SEC_TDM_RX, 0) != 0 &&
           audio_tuning_section(pack, PAT_SEC_TDM_TX, 0) != 0 &&
           audio_tuning_section(pack, PAT_SEC_FSM_RX, 0) != 0 &&
           audio_tuning_section(pack, PAT_SEC_FSM_TX, 0) != 0;
}

int audio_tuning_has_dap(const AudioTuningPack *pack)
{
    return pack && audio_tuning_section(pack, PAT_SEC_DOLBY_DAP, 0) != 0;
}

int audio_tuning_has_mic_dsp(const AudioTuningPack *pack)
{
    return pack &&
           audio_tuning_section(pack, PAT_SEC_MIC_ADC, 0) != 0 &&
           audio_tuning_section(pack, PAT_SEC_MIC_IIR, 0) != 0 &&
           audio_tuning_section(pack, PAT_SEC_MIC_DRC, 0) != 0 &&
           audio_tuning_section(pack, PAT_SEC_MIC_NS, 0) != 0;
}

int audio_tuning_patch_dap_level(uint8_t *dap_buf, uint32_t dap_size, uint32_t dap_iid,
                                 int32_t level_q4, uint32_t enable)
{
    if (audio_tuning_validate_params(dap_buf, dap_size, dap_iid) != AUDIO_TUNING_OK)
        return AUDIO_TUNING_ERR_PARAMS;
    uint32_t off = 0;
    int found_level = 0, found_enable = 0;
    while (off < dap_size) {
        const uint32_t pid = le32(dap_buf + off + 4u);
        const uint32_t psize = le32(dap_buf + off + 8u);
        if (psize == 4u && pid == 0x00010728u) {
            put_le32(dap_buf + off + 16u, (uint32_t)level_q4);
            found_level = 1;
        } else if (psize == 4u && pid == 0x08001026u) {
            put_le32(dap_buf + off + 16u, enable ? 1u : 0u);
            found_enable = 1;
        }
        off += 16u + ((psize + 7u) & ~7u);
    }
    return (found_level && found_enable) ? AUDIO_TUNING_OK : AUDIO_TUNING_ERR_PARAMS;
}
