#!/usr/bin/env python3
"""Audit the downloadable kit and cross-linked Android library."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'player-kit/android'))
from android_setup import zip_members  # noqa: E402

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('kit', type=Path)
p.add_argument('--library', type=Path, required=True)
p.add_argument('--readelf', type=Path, required=True)
a = p.parse_args()
with zipfile.ZipFile(a.kit) as z:
    try:
        members = zip_members(z)
    except RuntimeError as error:
        p.error(str(error))
    tops = {path.parts[0] for _, path, _ in members}
    if len(tops) != 1:
        p.error('the Android kit ZIP must contain one top-level folder')
    top = tops.pop() + '/'
    required = ['lib/libmkdd_android_kit.a', 'include/qilin/rt/lifted.hpp', 'include/dsp_core.hpp',
                'app/src/main/java/org/libsdl/app/SDLActivity.java', 'app/src/main/java/io/github/qilin1066/mkdd/GameActivity.java',
                'gradlew', 'gradlew.bat', 'gradle/wrapper/gradle-wrapper.jar', 'build-apk.py', 'plan.tsv', 'VERSION',
                'README.txt', 'android_setup.py', 'dependencies.json', 'LICENSE.txt', 'LICENSES/libc++-NOTICE.txt']
    for entry, path, directory in members:
        n = entry.filename
        if n != path.as_posix() + ('/' if directory else ''):
            p.error(f'noncanonical Android kit path: {n}')
        assert path.suffix.lower() not in ('.dol', '.iso', '.gcm', '.ciso', '.gcz', '.rvz', '.wia', '.apk'), n  # no game data
        assert 'generated' not in path.parts and not path.name.startswith('lifted_'), n
        assert not {'.cxx', '.externalNativeBuild'}.intersection(path.parts), n
    for n in required:
        assert len(z.read(top + n)) > 0, n
    ns = '{http://schemas.android.com/apk/res/android}'
    manifest = ET.fromstring(z.read(top + 'app/src/main/AndroidManifest.xml'))
    vulkan = next(x for x in manifest.findall('uses-feature') if x.get(ns+'name') == 'android.hardware.vulkan.version')
    assert int(vulkan.get(ns+'version'), 0) == (1 << 22) | (3 << 12)
    assert vulkan.get(ns+'required') == 'true'
    gradle = z.read(top + 'app/build.gradle').decode()
    assert re.search(r"""abiFilters\s+providers\.gradleProperty\(['"]qilinAbi['"]\)\.getOrElse\(['"]arm64-v8a['"]\)""", gradle), gradle
    assert re.search(r"\bminSdk\s+33\b", gradle), gradle
elf_header = subprocess.check_output([a.readelf, '--file-header', a.library], text=True)
assert re.search(r"^\s*Machine:\s*AArch64\s*$", elf_header, re.MULTILINE), elf_header
symbols = subprocess.check_output([a.readelf, '--dyn-syms', '--wide', a.library], text=True)
for name in ('JNI_OnLoad', 'SDL_main', 'Java_io_github_qilin1066_mkdd_GameActivity_nativeTouch',
             'Java_io_github_qilin1066_mkdd_GameActivity_nativeConfigure', 'Java_io_github_qilin1066_mkdd_GameActivity_nativeResumed',
             'Java_io_github_qilin1066_mkdd_GameActivity_nativeWaitUiState', 'Java_io_github_qilin1066_mkdd_GameActivity_nativeSettings',
             'Java_io_github_qilin1066_mkdd_GameActivity_nativeDisplayRefresh', 'Java_io_github_qilin1066_mkdd_GameActivity_nativeNewSurface'):
    assert re.search(r'\bGLOBAL\s+DEFAULT\s+(?!UND)\S+\s+' + name + r'\b', symbols), name
headers = subprocess.check_output([a.readelf, '--program-headers', '--wide', a.library], text=True)
loads = [fields for line in headers.splitlines() if (fields := line.split()) and fields[0] == 'LOAD']
if not loads:
    p.error(f'{a.library} has no loadable ELF segments')
for fields in loads:
    segment = ' '.join(fields)
    if len(fields) < 7:
        p.error(f'incomplete ELF segment: {segment}')
    try:
        offset, address, alignment = (int(fields[index], 16) for index in (1, 2, -1))
    except ValueError:
        p.error(f'invalid ELF segment: {segment}')
    if alignment < 16384 or alignment & (alignment - 1):
        p.error(f'ELF segment requires a power-of-two alignment of at least 16 KB: {segment}')
    if (address - offset) % alignment:
        p.error(f'ELF segment address and file offset disagree at its declared alignment: {segment}')
print('Android kit: manifest, ARM64/API floor, JNI exports, 16 KB ELF alignment and no game payload: passed')
