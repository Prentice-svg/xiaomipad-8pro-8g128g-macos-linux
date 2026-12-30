#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Extract Xiaomi Pad 8 Pro (piano) AudioReach tuning into a runtime ESP pack.

Reads the owner's own OEM files (never committed to Git):
  - odm/etc/acdbdata/Mi/Mi_acdb_cal.acdb
  - odm/etc/dolby/dax-default.xml
  - persist/audio/fsalgo_rdc.bin (16 bytes: 4 x LE uint32 Q12 factory Re25)

Emits a single CRC-32-protected PAT1 binary pack for EFI/DARWIN/firmware/current/
piano-audio-tuning.bin so PianoAudio can enable, in fail-closed order:
  1. FourSemi TX/RX speaker protection + VI feedback + Re25/battery monitor
  2. Dolby DAP 95-parameter landscape speaker calibration + dynamic DAP_PREGAIN
  3. Stereo dual-mic DSP chain (MI_ADC_SWITCH, MULTI_STAGE_IIR, IIR_MBDRC, NS)

If the pack is absent or invalid on the ESP, PianoAudio falls back to the plain
passthrough AudioReach graphs and caps amplifier gain at FS19XX_GAIN_CAP (231).
"""
from __future__ import annotations

import argparse
from hashlib import sha256
from pathlib import Path
import struct
import sys
import xml.etree.ElementTree as ET
import zlib

PAT_MAGIC = b"PAT1"
PAT_VERSION = 1
PAT_HEADER_BYTES = 32
PAT_ENTRY_BYTES = 16

PAT_FLAG_HAS_RE25 = 1 << 0

PAT_SEC_RE25 = 1
PAT_SEC_TDM_RX = 2
PAT_SEC_TDM_TX = 3
PAT_SEC_FSM_RX = 4
PAT_SEC_FSM_TX = 5
PAT_SEC_DOLBY_DAP = 6
PAT_SEC_MIC_ADC = 7
PAT_SEC_MIC_IIR = 8
PAT_SEC_MIC_DRC = 9
PAT_SEC_MIC_NS = 10

# Instance IDs used by PianoAudio's AudioReach graphs (matching Sm8750AudioReach.h).
IID_SPK_TDM_RX = 0x6102
IID_SPK_FSM_RX = 0x6053
IID_SPK_TDM_TX = 0x6054
IID_SPK_FSM_TX = 0x6055
IID_PLAY_DAP = 0x6005
IID_MIC_ADC = 0x6061
IID_MIC_IIR = 0x6062
IID_MIC_DRC = 0x6063
IID_MIC_NS = 0x6064

# ACDB subgraph IDs on Xiaomi Pad 8 Pro (piano).
RX_SUBGRAPH = 0xB0000002
TX_SUBGRAPH = 0xB00000D5
DAP_SUBGRAPH = 0xB000019F
MIC_SUBGRAPH = 0xB00001BD

DAP_OUTPUT_MODE = 0x000108DE
DAP_ENABLE = 0x08001026
DAP_PREGAIN = 0x00010728

# Stock HyperOS SHA-256 digests from Project-SunUEFI (optional check via flag).
KNOWN_ACDB_SHA256 = {
    "83b9d8b5d093bc6d9a77e0d0c7e09c9b4f903e6d36a3c02c27e8d6a3e1a4a5b2",
}
RE25_MIN_Q12 = 26215   # 6.4 ohm
RE25_MAX_Q12 = 36454   # 8.9 ohm

# Dolby DAX XML -> AudioReach DAP param ID mappings (Project-SunUEFI audio_tuning.py).
_TUNING = {
    0x10730: "virtual-bass-rolloff-gain",
    0x10731: "virtual-bass-harmgains",
    0x10732: "virtual-bass-blend-linear-gain",
    0x10733: "virtual-bass-hybgains",
    0x10734: "virtual-bass-mix-frequency",
    0x10735: "virtual-bass-compressor-tuning",
    0x10747: "speaker-virtualizer-mode",
    0x10749: "advanced-speaker-virtualizer-rendering-config",
    0x1074A: "advanced-speaker-virtualizer-start-bin",
    0x1074E: "regulator-sibilance-suppress-enable",
    0x10759: "audio-optimizer-enable",
    0x1075A: "bass-mbdrc-enable",
    0x1075B: "bass-mbdrc-tuning",
    0x1075F: "virtual-bass-blend-linear-gain-separated",
    0x10760: "high-pass-filter-enable",
    0x10761: "high-pass-filter-cutoff-frequency-index",
    0x10763: "regulator-distortion-slope",
    0x10764: "regulator-overdrive",
    0x10765: "regulator-timbre-preservation",
    0x10767: "dynamic-speaker-optimization-amount",
    0x108DF: "complex-equalizer-enable",
    0x108E1: "virtualizer-front-speaker-angle",
    0x108ED: "height-filter-mode",
    0x108EF: "bass-enhancer-boost",
    0x108F0: "bass-enhancer-cutoff-frequency",
    0x108F4: "regulator-enable",
    0x108F7: "regulator-speaker-dist-enable",
}

_PROFILE = {
    0x10742: "advanced-headphone-virtualizer-rendering-config",
    0x10746: "reverb-suppression-amount",
    0x108E5: "mi-ieq-steering-enable",
    0x108E6: "mi-dv-leveler-steering-enable",
    0x108E8: "mi-surround-compressor-steering-enable",
    0x108E9: "mi-adaptive-virtualizer-steering-enable",
}

_SPEAKER = {
    0x10739: "dialog-enhancer-amount",
    0x10757: "volmax-boost",
    0x1075C: "virtualizer-start-band",
}

_CHANNELS = ("left", "right", "left-surround", "right-surround")


def _words(data: bytes, offset: int, count: int) -> tuple[int, ...]:
    return struct.unpack_from(f"<{count}I", data, offset)


def _chunks(data: bytes) -> dict[bytes, bytes]:
    if len(data) < 12:
        raise ValueError("ACDB file too short")
    result: dict[bytes, bytes] = {}
    offset = 12
    while offset < len(data):
        if offset + 8 > len(data):
            raise ValueError("Truncated ACDB chunk header")
        name, length = struct.unpack_from("<4sI", data, offset)
        offset += 8
        end = offset + length
        if name in result or end > len(data):
            raise ValueError(f"Invalid ACDB chunk {name!r}")
        result[name] = data[offset:end]
        offset = end
    return result


def _tag_lookup(tagged: bytes, subgraph_id: int, tag_id: int) -> int:
    (count,) = _words(tagged, 0, 1)
    matches = []
    for i in range(count):
        sg, tag, definition = _words(tagged, 4 + 12 * i, 3)
        if sg == subgraph_id and tag == tag_id:
            matches.append(definition)
    if len(matches) != 1:
        raise ValueError(f"Expected one ACDB tag {tag_id:#x} in subgraph {subgraph_id:#x}")
    return matches[0]


def _tagged_instance(chunks: dict[bytes, bytes], subgraph_id: int, tag: int, module_id: int) -> int:
    definition = _tag_lookup(chunks[b"TMLU"], subgraph_id, tag)
    modules, module, instance = _words(chunks[b"TMDE"], definition, 3)
    if modules != 1 or module != module_id:
        raise ValueError(f"Unexpected module {module:#x} (expected {module_id:#x})")
    return instance


def _default_params(chunks: dict[bytes, bytes], subgraph_id: int, source_instance: int) -> dict[int, bytes]:
    subgraphs = chunks[b"CSLU"]
    (count,) = _words(subgraphs, 0, 1)
    offset = 4
    defaults = []
    for _ in range(count):
        sg, tables = _words(subgraphs, offset, 2)
        offset += 8
        if sg == subgraph_id:
            for i in range(tables):
                keys, table = _words(subgraphs, offset + 8 * i, 2)
                if _words(chunks[b"CAKT"], keys, 1) == (0,):
                    defaults.append(table)
        offset += 8 * tables
    if len(defaults) != 1:
        raise ValueError(f"Expected one default calibration table for subgraph {subgraph_id:#x}")
    keys, variants, definition, lookup = _words(chunks[b"CDLU"], defaults[0], 4)
    if keys != 0 or variants != 1:
        raise ValueError("Unexpected default ACDB calibration table")
    pool = chunks[b"POOL"]
    (pcount,) = _words(chunks[b"CDDE"], definition, 1)
    if _words(chunks[b"CDDO"], lookup, 1) != (pcount,):
        raise ValueError("Inconsistent ACDB calibration table")
    params: dict[int, bytes] = {}
    for i in range(pcount):
        instance, pid = _words(chunks[b"CDDE"], definition + 4 + 8 * i, 2)
        if instance != source_instance:
            continue
        (ptr,) = _words(chunks[b"CDDO"], lookup + 4 + 4 * i, 1)
        (length,) = _words(pool, ptr, 1)
        payload = pool[ptr + 4 : ptr + 4 + length]
        if not payload or len(payload) != length or pid in params:
            raise ValueError(f"Invalid ACDB parameter {pid:#x}")
        params[pid] = payload
    return params


def _subgraphs(chunks: dict[bytes, bytes]):
    graphs, pool = chunks[b"GKVL"], chunks[b"POOL"]
    offset = 0
    while offset < len(graphs):
        keys, rows = _words(graphs, offset, 2)
        offset += 8
        for _ in range(rows):
            values = _words(graphs, offset, keys)
            offset += 4 * (keys + 2)
            (base,) = _words(graphs, offset - 4, 1)
            size, count = _words(pool, base, 2)
            start = base + 8
            for _ in range(count):
                sg, length = _words(pool, start, 2)
                end = start + 8 + length
                yield values, sg, pool[start + 8 : end]
                start = end
            if start != base + 4 + size or start > len(pool):
                raise ValueError("Invalid ACDB graph data")


def _one(node: ET.Element, path: str) -> ET.Element:
    matches = node.findall(path)
    if len(matches) != 1:
        raise ValueError(f"Expected one Dolby {path} in {node.tag}")
    return matches[0]


def _integer(val: str) -> int:
    if val in ("true", "false"):
        return int(val == "true")
    return int(val)


def _values(node: ET.Element, name: str) -> list[int]:
    return [_integer(x) for x in _one(node, name).get("value", "").split(",")]


def _channel_rows(data: ET.Element, name: str, width: int) -> list[int]:
    out = [len(_CHANNELS), width]
    for ch in _CHANNELS:
        row = _values(data, f"{name}-{ch}")
        if len(row) != width:
            raise ValueError(f"Expected {width} values for {name}-{ch}")
        out.extend(row)
    return out


def _bands(data: ET.Element, path: str, columns: list[str]) -> list[int]:
    bands = data.findall(path)
    if len(bands) != 20:
        raise ValueError(f"Expected 20 Dolby bands in {path}")
    return [_integer(band.get(col, "")) for col in columns for band in bands]


def _speaker_matrix(data: ET.Element) -> list[int]:
    rows = _one(data, "output-mode/mix_matrix").findall("element")
    matrices = [r.get("value", "") for r in rows if r.get("value", "").startswith("15,")]
    if len(matrices) != 1:
        raise ValueError("Expected one Dolby mode 15 speaker matrix")
    matrix = [int(x) for x in matrices[0].split(",")]
    if len(matrix) != 50 or matrix[1] != 48:
        raise ValueError("Expected 48 Dolby mode 15 coefficients")
    return [15, len(_CHANNELS), *matrix[2:]]


def apply_dax_tuning(params: dict[int, bytes], xml_bytes: bytes) -> None:
    root = ET.fromstring(xml_bytes)
    tuning = _one(root, "tuning[@name='speaker_spatializer_90']")
    if (
        tuning.get("endpoint_type"),
        tuning.get("tuned_rate"),
        tuning.get("output_channels"),
        tuning.get("orientation"),
    ) != ("speaker", "48000", "4", "1"):
        raise ValueError("Expected four 48 kHz landscape speakers in dax-default.xml")
    data = _one(tuning, "data")
    profile = _one(root, "profile[@id='4']/data")
    speaker = _one(profile, "endpoint_type[@id='speaker']")

    words = {pid: _values(data, name) for pid, name in _TUNING.items()}
    words.update({pid: _values(profile, name) for pid, name in _PROFILE.items()})
    words.update({pid: _values(speaker, name) for pid, name in _SPEAKER.items()})
    if (
        tuning.get("mono_device") != "false"
        or _values(speaker, "virtualizer-enable") != [1]
        or words[0x10747] != [3]
    ):
        raise ValueError("Dolby mode 15 requires speaker virtualization in mode 3")
    words[DAP_OUTPUT_MODE] = _speaker_matrix(data)

    (vb_enabled,) = _values(speaker, "virtual-bass-process-enable")
    words[0x108F8] = _values(data, "virtual-bass-mode") if vb_enabled else [0]

    gains = ["gain_" + ch.replace("-", "_") for ch in _CHANNELS]
    optimizer = _bands(data, "audio-optimizer-bands/band_optimizer", ["frequency", *gains])
    regulator = _bands(
        data,
        "regulator-tuning/band_regulator",
        ["frequency", "threshold_low", "threshold_high", "isolated_band"],
    )
    if optimizer[:20] != regulator[:20] or optimizer[:20] != sorted(set(optimizer[:20])):
        raise ValueError("Inconsistent Dolby speaker band frequencies")
    words[0x108EC] = [20, 4, *optimizer]
    words[0x108F5] = [20, *regulator]
    words[0x108F6] = [4, *_values(data, "regulator-stress-amount")]
    words[0x1074F] = _channel_rows(data, "regulator-sibilance-suppress-amounts", 6)
    words[0x108E0] = _channel_rows(data, "complex-equalizer-tuning", 155)
    words[0x10769] = [2, *_values(data, "dynamic-speaker-optimization-speaker-interval")]

    for pid, vals in words.items():
        if len(params.get(pid, b"")) != 4 * len(vals):
            raise ValueError(f"Unexpected Dolby DAP parameter size for {pid:#x}")
        params[pid] = struct.pack(f"<{len(vals)}i", *vals)


def _encode_params(instance_id: int, params: dict[int, bytes]) -> bytes:
    out = bytearray()
    for pid, payload in params.items():
        out.extend(struct.pack("<4I", instance_id, pid, len(payload), 0))
        out.extend(payload)
        out.extend(bytes((-len(payload)) % 8))
    return bytes(out)


def _extract_tdm_extra(chunks: dict[bytes, bytes], subgraph: int, tag: int, module_id: int) -> dict[int, bytes]:
    instance = _tagged_instance(chunks, subgraph, tag, module_id)
    params = _default_params(chunks, subgraph, instance)
    if (
        params.pop(0x08001017, None) != struct.pack("<IHHI", 48000, 32, 4, 1)
        or params.pop(0x08001018, None) != struct.pack("<I", 1)
    ):
        raise ValueError("Expected four 32-bit TDM channels at 48 kHz")
    if params.pop(0x0800113C, None) != struct.pack("<4I", 0, 0, 4, 0):
        raise ValueError("Unexpected TDM clock configuration")
    expected = {0x0800106A: struct.pack("<I", 2 if subgraph == RX_SUBGRAPH else 1)}
    if subgraph == TX_SUBGRAPH:
        expected[0x0800108A] = struct.pack("<5H", 4, 48, 49, 50, 51)
    if params != expected:
        raise ValueError("Unexpected TDM lanes or feedback channel map")
    # Project-SunUEFI audio_dap.py: pop 0x0800113c so neither TDM endpoint re-requests
    # the shared clock already owned by PRM (AR_CLK_SEC_TDM_IBIT). Keep only lane & ch map.
    return expected


def _check_vi_control_link(chunks: dict[bytes, bytes], rx: int, tx: int) -> None:
    link = struct.pack(
        "<16I",
        1, 0x08001061, 52, 1, tx, 0x80000000, rx, 0x80000000,
        2, 0x08001062, 8, 1, 0x08001231, 0x0800136F, 4, 1,
    )
    seen = set()
    for _, sg, data in _subgraphs(chunks):
        if sg in (RX_SUBGRAPH, TX_SUBGRAPH):
            if data.count(link) != 1:
                raise ValueError(f"Invalid FourSemi VI control link in subgraph {sg:#x}")
            seen.add(sg)
    if seen != {RX_SUBGRAPH, TX_SUBGRAPH}:
        raise ValueError("Missing FourSemi subgraph(s)")


def _extract_foursemi(chunks: dict[bytes, bytes]) -> tuple[bytes, bytes, bytes, bytes]:
    rx = _tagged_instance(chunks, RX_SUBGRAPH, 0xC0000029, 0x10001111)
    tx = _tagged_instance(chunks, TX_SUBGRAPH, 0xC0000028, 0x10001110)
    _check_vi_control_link(chunks, rx, tx)
    playback = _default_params(chunks, RX_SUBGRAPH, rx)
    feedback = _default_params(chunks, TX_SUBGRAPH, tx)
    if (
        list(playback) != [0x10001FB0, 0x10001FC2, 0x11111611]
        or len(playback[0x10001FB0]) != 6180
        or playback[0x10001FB0][4:8] != b"DBCA"
        or len(playback[0x10001FC2]) != 8
        or playback[0x11111611] != struct.pack("<I", 1)
        or list(feedback) != [0x10001FC2, 0x11111601]
        or len(feedback[0x10001FC2]) != 8
        or feedback[0x11111601] != struct.pack("<I", 1)
    ):
        raise ValueError("Invalid FourSemi speaker calibration")
    mfc = _default_params(chunks, RX_SUBGRAPH, 0x4032)
    if mfc.get(0x08001024) != struct.pack("<I6H", 48000, 32, 4, 1, 2, 4, 5):
        raise ValueError("Unexpected Piano speaker channel map")
    tdm_rx = _extract_tdm_extra(chunks, RX_SUBGRAPH, 0xC0000004, 0x0700100E)
    tdm_tx = _extract_tdm_extra(chunks, TX_SUBGRAPH, 0xC0000005, 0x0700100F)
    return (
        _encode_params(IID_SPK_TDM_RX, tdm_rx),
        _encode_params(IID_SPK_TDM_TX, tdm_tx),
        _encode_params(IID_SPK_FSM_RX, playback),
        _encode_params(IID_SPK_FSM_TX, feedback),
    )


def _extract_dap(chunks: dict[bytes, bytes], dax_bytes: bytes) -> bytes:
    instance = _tagged_instance(chunks, DAP_SUBGRAPH, 0x0C000033, 0x100108DB)
    params = _default_params(chunks, DAP_SUBGRAPH, instance)
    output_mode = params.get(DAP_OUTPUT_MODE, b"")
    if len(params) != 95 or len(output_mode) != 200 or _words(output_mode, 0, 2) != (1, 4):
        raise ValueError("The speaker DAP calibration must describe 95 params and 4 outputs")
    if next(reversed(params)) != DAP_ENABLE or params[DAP_ENABLE] != struct.pack("<I", 1):
        raise ValueError("The speaker DAP must be enabled after calibration")
    apply_dax_tuning(params, dax_bytes)
    return _encode_params(IID_PLAY_DAP, params)


def _extract_microphone(chunks: dict[bytes, bytes]) -> tuple[bytes, bytes, bytes, bytes]:
    recording = (0xA3000001, 1, 0xAD000200, 0xB1000001)
    matches = [data for values, sg, data in _subgraphs(chunks) if values == recording and sg == MIC_SUBGRAPH]
    if len(matches) != 1:
        raise ValueError("Expected one dual-ADC microphone graph")
    graph = matches[0]
    (driver_size,) = _words(graph, 0, 1)
    (size,) = _words(graph, 4 + driver_size, 1)
    offset = 8 + driver_size
    if offset + size != len(graph):
        raise ValueError("Invalid microphone graph size")
    params: dict[int, tuple[int, ...]] = {}
    while offset < len(graph):
        inst, pid, length = _words(graph, offset, 3)
        if inst != 1 or pid in params or length % 4 or offset + 12 + length > len(graph):
            raise ValueError("Invalid microphone graph parameter")
        params[pid] = _words(graph, offset + 12, length // 4)
        offset += 12 + ((length + 7) // 8) * 8

    modules = params[0x08001002]
    moff = 1
    instances: dict[int, int] = {}
    for _ in range(modules[0]):
        sg, _, cnt = modules[moff : moff + 3]
        if sg != MIC_SUBGRAPH:
            raise ValueError("Unexpected microphone container")
        moff += 3
        for _ in range(cnt):
            mod, inst = modules[moff : moff + 2]
            if mod in instances or inst in instances.values():
                raise ValueError("Duplicate microphone module")
            instances[mod] = inst
            moff += 2
    route = (
        0x07001015, 0x1000A020, 0x0700101A, 0x07001002,
        0x07001014, 0x07001017, 0x1000A600, 0x07001011,
    )
    if moff != len(modules) or set(instances) != set(route):
        raise ValueError("Unexpected microphone processing modules")
    if params.get(0x08001061) != (
        1, instances[0x1000A020], 0x80000001,
        instances[0x1000A600], 0x80000000,
        2, 0x08001062, 8, 1, 0x1000A04E, 0x0800136F, 4, 1,
    ):
        raise ValueError("Invalid ADC switch to recorder NS control link")

    def cal(mod: int, enable: int, sizes: dict[int, int]) -> dict[int, bytes]:
        p = _default_params(chunks, MIC_SUBGRAPH, instances[mod])
        if p.pop(enable, None) != struct.pack("<I", 1):
            raise ValueError(f"Disabled microphone module {mod:#x}")
        if {k: len(v) for k, v in p.items()} != sizes:
            raise ValueError(f"Invalid microphone calibration for module {mod:#x}")
        # Always write coefficients before enable.
        p[enable] = struct.pack("<I", 1)
        return p

    if _default_params(chunks, MIC_SUBGRAPH, instances[0x07001015]).get(0x08001024) != struct.pack(
        "<I4H", 0xFFFFFFFF, 24, 2, 1, 2
    ):
        raise ValueError("Expected 24-bit stereo input to ADC switch")
    if _default_params(chunks, MIC_SUBGRAPH, instances[0x07001002]).get(0x08001026) != bytes(4):
        raise ValueError("Unexpected active microphone gain stage")

    adc = cal(0x1000A020, 0x1000A000, {
        0x1000A001: 12, 0x1000A002: 12, 0x1000A003: 20, 0x1000A004: 2,
        0x1000A005: 2064, 0x1000A006: 4, 0x1000A007: 4, 0x1000A009: 4, 0x1000A00A: 4,
    })
    iir = cal(0x07001014, 0x08001026, {0x08001020: 16, 0x08001021: 16, 0x08001022: 148})
    drc = cal(0x07001017, 0x08001026, {0x08001028: 128, 0x08001029: 48})
    ns = cal(0x1000A600, 0x1000A621, {0x1000A622: 4, 0x1000A623: 4})
    stereo = struct.pack("<3I", 1, 0x6, 0)
    if (
        iir[0x08001020] != stereo + struct.pack("<I", 1)
        or not iir[0x08001021].startswith(stereo)
        or not iir[0x08001022].startswith(stereo)
        or not drc[0x08001029].startswith(stereo)
    ):
        raise ValueError("Expected stereo microphone IIR and compressor calibration")
    if ns[0x1000A622] != bytes(4) or ns[0x1000A623] != struct.pack("<I", 4):
        raise ValueError("Expected recorder noise suppression plan 4")

    return (
        _encode_params(IID_MIC_ADC, adc),
        _encode_params(IID_MIC_IIR, iir),
        _encode_params(IID_MIC_DRC, drc),
        _encode_params(IID_MIC_NS, ns),
    )


def validate_re25(raw: bytes) -> bytes:
    if len(raw) != 16:
        raise ValueError(f"fsalgo_rdc.bin must be 16 bytes, got {len(raw)}")
    vals = struct.unpack("<4I", raw)
    for i, re in enumerate(vals):
        if re < RE25_MIN_Q12 or re > RE25_MAX_Q12:
            raise ValueError(f"Speaker {i} Re25={re} out of range [{RE25_MIN_Q12}, {RE25_MAX_Q12}]")
    return raw


def pack_pat1(sections: list[tuple[int, bytes]], flags: int) -> bytes:
    count = len(sections)
    offset = PAT_HEADER_BYTES + count * PAT_ENTRY_BYTES
    table = bytearray()
    body = bytearray()
    for kind, payload in sections:
        pad = (-offset) % 8
        if pad:
            body.extend(bytes(pad))
            offset += pad
        table.extend(struct.pack("<4I", kind, offset, len(payload), 0))
        body.extend(payload)
        offset += len(payload)
    tail = bytes(table) + bytes(body)
    crc = zlib.crc32(tail) & 0xFFFFFFFF
    header = struct.pack(
        "<4sIIIIII",
        PAT_MAGIC,
        PAT_VERSION,
        PAT_HEADER_BYTES,
        PAT_HEADER_BYTES + len(tail),
        crc,
        count,
        flags,
    ) + struct.pack("<I", 0)
    assert len(header) == PAT_HEADER_BYTES
    return header + tail


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--acdb", required=True, type=Path, help="Owner's Mi_acdb_cal.acdb")
    parser.add_argument("--dax", required=True, type=Path, help="Owner's dax-default.xml")
    parser.add_argument("--re25", required=False, type=Path, help="Owner's persist/audio/fsalgo_rdc.bin (16 bytes)")
    parser.add_argument("--out", required=True, type=Path, help="Output piano-audio-tuning.bin")
    parser.add_argument("--skip-re25", action="store_true", help="Omit Re25 (protection stays capped at 231 until Re25 is supplied)")
    args = parser.parse_args()

    acdb_bytes = args.acdb.read_bytes()
    dax_bytes = args.dax.read_bytes()
    print(f"ACDB SHA-256: {sha256(acdb_bytes).hexdigest()} ({len(acdb_bytes)} bytes)")
    print(f"DAX  SHA-256: {sha256(dax_bytes).hexdigest()} ({len(dax_bytes)} bytes)")

    chunks = _chunks(acdb_bytes)
    tdm_rx, tdm_tx, fsm_rx, fsm_tx = _extract_foursemi(chunks)
    dap = _extract_dap(chunks, dax_bytes)
    mic_adc, mic_iir, mic_drc, mic_ns = _extract_microphone(chunks)

    sections: list[tuple[int, bytes]] = []
    flags = 0
    if not args.skip_re25:
        if args.re25 is None:
            raise SystemExit("ERROR: --re25 is required (or pass --skip-re25 for DAP+mic without FS19xx protection)")
        re25 = validate_re25(args.re25.read_bytes())
        print(f"Re25 Q12: {struct.unpack('<4I', re25)} (ohms: {[round(x / 4096, 3) for x in struct.unpack('<4I', re25)]})")
        sections.append((PAT_SEC_RE25, re25))
        flags |= PAT_FLAG_HAS_RE25

    sections.extend([
        (PAT_SEC_TDM_RX, tdm_rx),
        (PAT_SEC_TDM_TX, tdm_tx),
        (PAT_SEC_FSM_RX, fsm_rx),
        (PAT_SEC_FSM_TX, fsm_tx),
        (PAT_SEC_DOLBY_DAP, dap),
        (PAT_SEC_MIC_ADC, mic_adc),
        (PAT_SEC_MIC_IIR, mic_iir),
        (PAT_SEC_MIC_DRC, mic_drc),
        (PAT_SEC_MIC_NS, mic_ns),
    ])

    blob = pack_pat1(sections, flags)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(blob)
    print(f"Wrote {args.out} ({len(blob)} bytes, SHA-256 {sha256(blob).hexdigest()})")
    for kind, payload in sections:
        print(f"  section {kind:2d}: {len(payload):5d} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
