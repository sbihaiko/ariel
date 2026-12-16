#!/usr/bin/env python3
"""Acceptance for the storage_map payload, driven through its own process.

The payload is compiled for the host and run against a fake console tree:
/mnt/usb0..usb7 (sizes from STORAGE_MAP_SIZES), /data/storages.map and the
config files of RetroArch/ES-DE, Eden and EglantinePS5. Every assertion is
what the owner or an app can see afterwards - the answer lines on stdout,
the bytes of the config files and the map - never the program's internals.
"""

import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(HERE, '..', '..', 'bundles', 'storage_map', 'storage_map.c')
APP = 'PPSA99169-4.0.0-beta-4.zip-app'

failures = []

MAP = '''# /data/storages.map
# nickname  size_gb  last_dev
DRV-A       800      /mnt/usb3
DRV-B       400      /mnt/usb0
DRV-C       200      /mnt/usb2
DRV-D       100      /mnt/usb1
'''

CFG = '''video_driver = "vulkan"
content_directory = "/mnt/usb2/retroarch"
system_directory = "/mnt/usb2/retroarch/bios"
other = "/mnt/usb20/keep"
'''

SETTINGS = '''<?xml version="1.0"?>
<settings>
<string name="ROMDirectory" value="/mnt/usb2/retroarch" />
</settings>
'''

SYSTEMS = '''<?xml version="1.0"?>
<systemList>
\t<system>
\t\t<name>nes</name>
\t\t<path>/mnt/usb2/retroarch/nes</path>
\t</system>
</systemList>
'''

PLAYLIST = '''{
  "version": "1.5",
  "items": [
    {"path": "/mnt/usb2/retroarch/nes/Zelda.nes", "label": "Zelda"}
  ]
}
'''

EDEN = '''{
  "game_files": "/mnt/usb2/eden",
  "library": {"last_game": "Zelda.nsp"}
}
'''

EGLANTINE = '''{
  "game_files": "/mnt/usb2/eden",
  "games": {}
}
'''

SIZES = '0=400.09,1=100.83,2=200.05,3=800.17'


def check(name, actual, expected):
    if actual != expected:
        failures.append('%s: expected %r, got %r' % (name, expected, actual))


class Tree:
    """A fake console root; STORAGE_MAP_ROOT points the payload at it."""

    def __init__(self, binary, mapping=MAP, files=True):
        self.binary = binary
        self.root = tempfile.mkdtemp(prefix='storage-map-')
        for i in range(8):
            os.makedirs(os.path.join(self.root, 'mnt', 'usb%d' % i))
        data = os.path.join(self.root, 'data')
        os.makedirs(data)
        self.map_path = os.path.join(data, 'storages.map')
        if mapping is not None:
            self.write_map(mapping)
        self.app = os.path.join(data, 'homebrew', APP)
        if files:
            self.write('data/homebrew/%s/config/retroarch.cfg' % APP, CFG)
            self.write('data/homebrew/%s/es-de/ES-DE/settings/es_settings.xml' % APP,
                       SETTINGS)
            self.write('data/homebrew/%s/es-de/ES-DE/custom_systems/es_systems.xml'
                       % APP, SYSTEMS)
            self.write('data/homebrew/%s/playlists/nes.lpl' % APP, PLAYLIST)
            self.write('data/prosperoeden/config/prosperoeden.json', EDEN)
            self.write('data/eglantineps5/config/eglantineps5.json', EGLANTINE)
        self.log = os.path.join(data, 'storage-map.log')

    def cleanup(self):
        shutil.rmtree(self.root, ignore_errors=True)

    def write(self, relative, text):
        path = os.path.join(self.root, relative)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w') as f:
            f.write(text)

    def write_map(self, text):
        with open(self.map_path, 'w') as f:
            f.write(text)

    def read(self, relative):
        with open(os.path.join(self.root, relative)) as f:
            return f.read()

    def read_map(self):
        with open(self.map_path) as f:
            return f.read()

    def run(self, sizes=SIZES, expect=0):
        result = subprocess.run(
            [self.binary], capture_output=True, text=True, timeout=30,
            env=dict(os.environ, STORAGE_MAP_ROOT=self.root,
                     STORAGE_MAP_SIZES=sizes))
        check('exit code', result.returncode, expect)
        return result.stdout.strip().splitlines()

    def log_lines(self):
        with open(self.log) as f:
            return f.read().splitlines()


def case_unchanged(binary):
    t = Tree(binary)
    try:
        check('unchanged: answer', t.run(), ['storage-map unchanged'])
        check('unchanged: cfg', t.read('data/homebrew/%s/config/retroarch.cfg' % APP), CFG)
        check('unchanged: map', t.read_map(), MAP)
        check('unchanged: log', len(t.log_lines()), 1)
    finally:
        t.cleanup()


def case_move_rewrites_all_configs(binary):
    t = Tree(binary)
    try:
        # HD-240G (240 GB) and HD-500G (500 GB) trade mounts.
        swapped = '0=200.05,1=100.83,2=400.09,3=800.17'
        lines = t.run(swapped)
        check('move: move line', 'storage-map move DRV-C /mnt/usb2 -> /mnt/usb0'
              in lines, True)
        check('move: summary', lines[-1],
              'storage-map set moves=2 files=6 paths=7 map=2')
        cfg_rel = 'data/homebrew/%s/config/retroarch.cfg' % APP
        check('move: cfg', t.read(cfg_rel),
              CFG.replace('/mnt/usb2/retroarch', '/mnt/usb0/retroarch'))
        check('move: settings',
              t.read('data/homebrew/%s/es-de/ES-DE/settings/es_settings.xml' % APP),
              SETTINGS.replace('/mnt/usb2', '/mnt/usb0'))
        check('move: systems',
              t.read('data/homebrew/%s/es-de/ES-DE/custom_systems/es_systems.xml' % APP),
              SYSTEMS.replace('/mnt/usb2', '/mnt/usb0'))
        check('move: playlist',
              t.read('data/homebrew/%s/playlists/nes.lpl' % APP),
              PLAYLIST.replace('/mnt/usb2', '/mnt/usb0'))
        check('move: eden', t.read('data/prosperoeden/config/prosperoeden.json'),
              EDEN.replace('/mnt/usb2', '/mnt/usb0'))
        check('move: eglantine',
              t.read('data/eglantineps5/config/eglantineps5.json'),
              EGLANTINE.replace('/mnt/usb2', '/mnt/usb0'))
        check('move: map', t.read_map(),
              MAP.replace('DRV-C       200      /mnt/usb2',
                          'DRV-C       200      /mnt/usb0').replace(
                              'DRV-B       400      /mnt/usb0',
                              'DRV-B       400      /mnt/usb2'))
        # Second run sees the new mounts as stable.
        check('move: second run', t.run(swapped), ['storage-map unchanged'])
    finally:
        t.cleanup()


def case_swap(binary):
    mapping = '''# swap
DRV-X   300   /mnt/usb0
DRV-Y   100   /mnt/usb1
'''
    files = '''a=/mnt/usb0/alpha
b=/mnt/usb1/beta
'''
    t = Tree(binary, mapping, files=False)
    try:
        t.write('data/prosperoeden/config/prosperoeden.json', files)
        lines = t.run('0=100.05,1=300.05')
        check('swap: moves', [l for l in lines if l.startswith('storage-map move')],
              ['storage-map move DRV-X /mnt/usb0 -> /mnt/usb1',
               'storage-map move DRV-Y /mnt/usb1 -> /mnt/usb0'])
        check('swap: config', t.read('data/prosperoeden/config/prosperoeden.json'),
              'a=/mnt/usb1/alpha\nb=/mnt/usb0/beta\n')
        check('swap: map', t.read_map(),
              '# swap\nDRV-X   300   /mnt/usb1\nDRV-Y   100   /mnt/usb0\n')
    finally:
        t.cleanup()


def case_absent_drive(binary):
    t = Tree(binary)
    try:
        # Only two volumes are plugged.
        check('absent: answer', t.run('0=400.09,1=100.83'), ['storage-map unchanged'])
        check('absent: cfg', t.read('data/homebrew/%s/config/retroarch.cfg' % APP), CFG)
        check('absent: map', t.read_map(), MAP)
    finally:
        t.cleanup()


def case_map_without_dev(binary):
    mapping = '''# first run with an unknown mount
DRV-NEW  777   -
'''
    t = Tree(binary, mapping, files=False)
    try:
        lines = t.run('0=777.0')
        check('no_dev: no move', lines, ['storage-map unchanged'])
        check('no_dev: map gains last_dev', t.read_map(),
              '# first run with an unknown mount\nDRV-NEW 777 /mnt/usb0\n')
    finally:
        t.cleanup()


def case_missing_map(binary):
    t = Tree(binary, mapping=None, files=False)
    try:
        check('no_map: answer', t.run(), ['storage-map no_map'])
    finally:
        t.cleanup()


def main():
    tempdir = tempfile.mkdtemp(prefix='storage-map-build-')
    binary = os.path.join(tempdir, 'storage_map')
    try:
        built = subprocess.run(
            ['cc', '-Wall', '-Wextra', '-Werror', '-std=c11',
             '-D_POSIX_C_SOURCE=200809L', '-DARIEL_HOST_BUILD=1',
             '-o', binary, SOURCE],
            capture_output=True, text=True)
        if built.returncode != 0:
            print(built.stderr)
            return 1
        for case in (case_unchanged, case_move_rewrites_all_configs, case_swap,
                     case_absent_drive, case_map_without_dev, case_missing_map):
            case(binary)
    finally:
        shutil.rmtree(tempdir, ignore_errors=True)

    if failures:
        for failure in failures:
            print('FAIL ' + failure)
        return 1
    print('storage_map: ok')
    return 0


if __name__ == '__main__':
    sys.exit(main())
