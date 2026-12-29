#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile PianoCdsp and PianoFastrpc (SM8750 CDSP / FastRPC NPU stack)."""
from pathlib import Path
import runpy

here = Path(__file__).resolve().parent
drivers = runpy.run_path('/project/tools/build-support/drivers.py')
repo = Path('/project')
common = repo / 'drivers/common'
power = repo / 'drivers/soc/power/Sm8750Power'
rpmh_dir = repo / 'drivers/soc/gpu/Sm8750Gpu/adreno830/platform/sm8750'
cdsp = here / 'PianoCdsp'
fastrpc = here / 'PianoFastrpc'

cdsp_sources = [
    cdsp / 'PianoCdsp.cpp',
    cdsp / 'PianoCdspPlan.c',
    power / 'QcomGlink.c',
    power / 'QcomQmp.c',
    power / 'QcomRpmh.c',
    power / 'QcomSmem.c',
    power / 'QcomSmp2p.c',
    common / 'mdt/QcomMdt.c',
    common / 'scm/Sm8750Scm.c',
    rpmh_dir / 'Sm8750Rpmh.c',
]
cdsp_includes = [
    cdsp,
    power,
    common / 'include',
    common / 'irq',
    common / 'mdt',
    common / 'scm',
    rpmh_dir,
    repo / 'drivers/soc/gpu/Sm8750Gpu/board',
]
drivers['compile_driver']('PianoCdsp', cdsp_sources, cdsp_includes, descriptor=here / 'PianoCdsp.json')

fastrpc_sources = [
    fastrpc / 'PianoFastrpc.cpp',
    fastrpc / 'PianoFastrpcDma.cpp',
    fastrpc / 'PianoFastrpcFiles.c',
    fastrpc / 'PianoFastrpcPlan.c',
    fastrpc / 'PianoFastrpcPool.c',
    fastrpc / 'PianoFastrpcProcess.cpp',
    fastrpc / 'PianoFastrpcUserClient.cpp',
    fastrpc / 'PianoFastrpcVfs.c',
    fastrpc / 'PianoFastrpcWire.c',
    common / 'fat/FatVolume.c',
]
fastrpc_includes = [
    fastrpc,
    cdsp,
    common / 'fat',
    common / 'include',
    common / 'irq',
    power,
]
drivers['compile_driver']('PianoFastrpc', fastrpc_sources, fastrpc_includes, descriptor=here / 'PianoFastrpc.json')
