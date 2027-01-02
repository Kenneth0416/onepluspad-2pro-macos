#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the audio DSP's service, which its audio, power and sensor clients share."""
import os
from pathlib import Path
import runpy

repo = Path('/project')
here = Path(__file__).resolve().parent
adsp = here.parent / 'power/Sm8750Power'
common = repo / 'drivers/common'
work = Path('/build/adsp')
work.mkdir(exist_ok=True)
drivers = runpy.run_path('/project/tools/build-support/drivers.py')
config = drivers['BOARD']['CONFIG']
values = {'soccp_sdam_offset': 0, **config['adsp'], 'sdam_ppid': config['boot']['stage0']['sdam_ppid']}
(work / 'ErhaiAdspBoard.h').write_text('\n'.join([
    '// SPDX-License-Identifier: BSD-2-Clause-Patent',
    '// Generated from board.toml [adsp] and [boot.stage0].',
    '#pragma once',
    *(f'#define ERHAI_ADSP_{key.upper()} {value:#x}ULL' for key, value in values.items()),
    '']))
sources = ['Sm8750Adsp.cpp', 'Sm8750AdspFirmware.c', 'QcomGlink.c', 'QcomQmp.c', 'QcomSmem.c', 'QcomSmp2p.c',
           'Sm8750Qrtr.c', 'QcomQrtr.c', 'QrtrPorts.c']
units = [here / 'ErhaiAdsp.cpp', *(adsp / n for n in sources), common / 'fat/FatVolume.c',
         common / 'mdt/QcomMdt.c', common / 'scm/Sm8750Scm.c']
includes = [adsp, work, drivers['INCLUDE']]
defines = []
# Optional in-tree provider. Share the module's GLINK/SMEM/QRTR objects.
# Linking this code neither claims the modem nor starts a data session.
if os.environ.get('SM8750_MPSS_IPCC') == '1':
    cellular = repo / 'userland/cellular'
    includes.append(cellular)
    defines.append('SM8750_MPSS_IPCC=1')
    units.extend(cellular / f'Cellular{name}.c' for name in (
        '', 'Control', 'Wda', 'Mux', 'Uplink', 'WDS', 'Glink', 'MpssEdge', 'Map', 'Ipa',
        'Sms', 'Wms', 'Voice', 'Inbox', 'Service', 'Runtime', 'BSD', 'Interface', 'Host', 'Controller', 'Mailbox', 'Telephony', 'Modem'
    ))
drivers['compile_driver']('ErhaiAdsp', units, includes, defines, descriptor=here / 'ErhaiAdsp.json')
