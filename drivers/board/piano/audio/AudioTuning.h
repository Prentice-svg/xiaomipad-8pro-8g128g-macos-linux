/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Portable parser and validator for the runtime piano-audio-tuning.bin (PAT1) container.
 * Produced offline on the owner's machine from the owner's own HyperOS Mi_acdb_cal.acdb,
 * dax-default.xml and persist/audio/fsalgo_rdc.bin via tools/audio/extract-piano-tuning.py.
 * Loaded from the ESP at runtime; zero OEM blobs are ever committed to the repository. */
#ifndef PIANO_AUDIO_TUNING_H
#define PIANO_AUDIO_TUNING_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_TUNING_MAGIC 0x31544150u   /* "PAT1" little-endian */
#define AUDIO_TUNING_VERSION 1u
#define AUDIO_TUNING_HEADER_BYTES 32u
#define AUDIO_TUNING_ENTRY_BYTES 16u
#define AUDIO_TUNING_MAX_BYTES 65536u    /* 64 KiB cap (real pack is ~14 KiB) */
#define AUDIO_TUNING_MAX_SECTIONS 16u

#define AUDIO_TUNING_FLAG_HAS_RE25 (1u << 0)

/* Per-unit FourSemi factory speaker resistance bounds in Q12 ohms (6.4 .. 8.9 ohm). */
#define AUDIO_RE25_MIN_Q12 26215u
#define AUDIO_RE25_MAX_Q12 36454u

enum {
    PAT_SEC_RE25 = 1,
    PAT_SEC_TDM_RX = 2,
    PAT_SEC_TDM_TX = 3,
    PAT_SEC_FSM_RX = 4,
    PAT_SEC_FSM_TX = 5,
    PAT_SEC_DOLBY_DAP = 6,
    PAT_SEC_MIC_ADC = 7,
    PAT_SEC_MIC_IIR = 8,
    PAT_SEC_MIC_DRC = 9,
    PAT_SEC_MIC_NS = 10,
};

enum {
    AUDIO_TUNING_OK = 0,
    AUDIO_TUNING_ERR_SHORT = -1,
    AUDIO_TUNING_ERR_MAGIC = -2,
    AUDIO_TUNING_ERR_VERSION = -3,
    AUDIO_TUNING_ERR_SIZE = -4,
    AUDIO_TUNING_ERR_CRC = -5,
    AUDIO_TUNING_ERR_ENTRY = -6,
    AUDIO_TUNING_ERR_PARAMS = -7,
    AUDIO_TUNING_ERR_RE25 = -8,
};

typedef struct {
    uint32_t kind;
    const uint8_t *data;
    uint32_t size;
} AudioTuningSection;

typedef struct {
    uint32_t total_bytes;
    uint32_t flags;
    uint32_t section_count;
    AudioTuningSection sections[AUDIO_TUNING_MAX_SECTIONS];
    uint32_t re25[4];
    int has_re25;
} AudioTuningPack;

uint32_t audio_tuning_crc32(const uint8_t *data, uint32_t length);

/* Validates PAT1 header, CRC-32, section bounds/alignment, Re25 range and APM param framing. */
int audio_tuning_parse(const uint8_t *data, uint32_t size, AudioTuningPack *out);

/* Validates a sequence of 8-byte-aligned APM parameter blocks belonging to expected_iid. */
int audio_tuning_validate_params(const uint8_t *data, uint32_t size, uint32_t expected_iid);

/* Returns pointer to section bytes/size, or NULL if absent. */
const uint8_t *audio_tuning_section(const AudioTuningPack *pack, uint32_t kind, uint32_t *size);

/* Capability predicates. Protection requires valid Re25 + TDM RX/TX + FSM RX/TX. */
int audio_tuning_has_speaker_prot(const AudioTuningPack *pack);
int audio_tuning_has_dap(const AudioTuningPack *pack);
int audio_tuning_has_mic_dsp(const AudioTuningPack *pack);

/* Patches DAP_PREGAIN (0x00010728) and PARAM_ID_MODULE_ENABLE (0x08001026) inside a mutable
 * copy of the PAT_SEC_DOLBY_DAP parameter stream before graph prepare. Returns 0 on success. */
int audio_tuning_patch_dap_level(uint8_t *dap_buf, uint32_t dap_size, uint32_t dap_iid,
                                 int32_t level_q4, uint32_t enable);

#ifdef __cplusplus
}
#endif
#endif
