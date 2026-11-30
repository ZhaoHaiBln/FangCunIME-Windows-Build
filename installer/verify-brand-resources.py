#!/usr/bin/env python3
"""Verify pristine ink-brand payloads in real Windows PE resources (stdlib only).

python installer/verify-brand-resources.py --ico tsf/res/fangcun.ico \
    --tauri dist/FangCunSettings.exe --tsf dist/FangCunTSF.dll
Optional --setup out/FangCunIME-0.6.11-win64-setup.exe checks the bootstrap too.
--portable file.zip checks both application binaries without extracting files.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys
from zipfile import ZipFile

CANONICAL_ICO_SHA256 = '84144a531aa344fdd2a3e6874656ee2083e9b2b595d21ea48747efc15b2142ad'
MAIN_SIZES = (16, 20, 24, 32, 48, 256)
STATUS_SIZES = (16, 20, 24, 32)
STATUS_ICONS = (
    (101, 'zh.ico', 'b2576da468ceded106b1e77b0d3c8ca32de7d1728d0ab111432ad0d9add8b7f2'),
    (102, 'en_light.ico', '98b9d449eaa78f8c749afac3b162a4bf59b0279ebbe4c0f5ab99f51de9c24b1b'),
    (103, 'en_dark.ico', 'fdbfe51609abe9755b7be1af963d1f8acec61390c879155bd01af3da2b4b27c7'),
)
WIZARDS = {55: '2dc9f91439826fbb77b1f9e3ed70094477faf2c504ab8f455aa3eaac585767fe',
           110: '1b4e4b32ba75c8381d13a520be8269746558205113838703461443ac2cd1affc'}


def require(value, message):
    if not value:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def unpack(fmt, data, offset):
    require(0 <= offset <= len(data) - struct.calcsize(fmt), 'Truncated icon/PE structure')
    return struct.unpack_from(fmt, data, offset)


def ico_frames(data, digest, sizes):
    require(sha(data) == digest, 'Expected ICO is not the pristine 9d35e8a ink brand')
    reserved, kind, count = unpack('<HHH', data, 0)
    require(reserved == 0 and kind == 1 and count == len(sizes), 'Unexpected canonical ICO directory')
    frames = {}
    for i in range(count):
        w, h, _, _, planes, bits, length, offset = unpack('<BBBBHHII', data, 6 + i * 16)
        size = (w or 256, h or 256)
        require(offset + length <= len(data), 'Truncated ICO frame')
        frames[size] = (planes, bits, data[offset:offset + length])
    require(set(frames) == {(x, x) for x in sizes}, 'Missing canonical ICO sizes')
    return frames


def pe_resources(data):
    require(data[:2] == b'MZ', 'Not a PE executable')
    pe, = unpack('<I', data, 0x3c)
    require(data[pe:pe + 4] == b'PE\0\0', 'Invalid PE signature')
    count, = unpack('<H', data, pe + 6)
    opt_size, = unpack('<H', data, pe + 20)
    opt = pe + 24
    magic, = unpack('<H', data, opt)
    require(magic in (0x10b, 0x20b), 'Unsupported PE optional header')
    directory = opt + (96 if magic == 0x10b else 112)
    resource_rva, resource_length = unpack('<II', data, directory + 16)
    require(resource_rva and resource_length, 'PE has no resources')
    sections = []
    for i in range(count):
        virtual_size, address, raw_size, raw_pointer = unpack('<IIII', data, opt + opt_size + i * 40 + 8)
        sections.append((address, raw_size, raw_pointer))
    def raw(rva, length=1):
        for address, size, pointer in sections:
            if address <= rva and rva + length <= address + size:
                result = pointer + rva - address
                require(result + length <= len(data), 'PE resource outside file')
                return result
        raise ValueError('PE resource RVA is outside raw sections')
    base = raw(resource_rva)
    def name(value):
        if value & 0x80000000:
            at = base + (value & 0x7fffffff)
            length, = unpack('<H', data, at)
            return data[at + 2:at + 2 + length * 2].decode('utf-16le')
        return value
    result = {}
    def walk(relative, path):
        require(len(path) <= 3, 'Unexpected PE resource depth')
        at = base + relative
        named, ids = unpack('<HH', data, at + 12)
        for i in range(named + ids):
            key, target = unpack('<II', data, at + 16 + i * 8)
            key = name(key)
            if not path and key not in (3, 14):
                continue
            next_path = path + (key,)
            if target & 0x80000000:
                walk(target & 0x7fffffff, next_path)
            else:
                require(len(next_path) == 3, 'Unexpected resource leaf')
                rva, length, _, _ = unpack('<IIII', data, base + target)
                offset = raw(rva, length)
                result[next_path] = data[offset:offset + length]
    walk(0, ())
    return result


def check_pe(label, data, expected, required, group_id=None):
    resources = pe_resources(data)
    groups, diagnostics = [], []
    for (kind, name, language), group in resources.items():
        if kind != 14 or group_id is not None and name != group_id:
            continue
        reserved, icon_type, count = unpack('<HHH', group, 0)
        require(reserved == 0 and icon_type == 1, 'Invalid RT_GROUP_ICON')
        matched, mismatched, sizes = [], [], []
        for i in range(count):
            w, h, _, _, planes, bits, length, icon_id = unpack('<BBBBHHIH', group, 6 + i * 14)
            size = (w or 256, h or 256)
            sizes.append(list(size))
            payload = resources.get((3, icon_id, language))
            if payload is None:
                choices = {blob for (t, ident, _), blob in resources.items() if t == 3 and ident == icon_id}
                require(len(choices) == 1, 'Missing or ambiguous RT_ICON payload')
                payload = choices.pop()
            require(length == len(payload), 'RT_GROUP_ICON length does not match RT_ICON')
            if size in expected and expected[size] == (planes, bits, payload):
                matched.append(size[0])
            elif size[0] in required:
                mismatched.append(size[0])
        diagnostics.append({'group': name, 'language': language, 'sizes': sizes, 'matchedSizes': matched, 'mismatchedSizes': mismatched})
        if set(required) <= set(matched) and not mismatched:
            groups.append(diagnostics[-1])
    require(groups, f'{label}: no pristine ink-brand icon group matches sizes {required}; groups={diagnostics}')
    return {'file': label, 'bytes': len(data), 'sha256': sha(data), 'matchedGroups': groups, 'rtGroupIconRtIconPayloadsMatch': True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ico', type=Path, required=True)
    parser.add_argument('--tauri', type=Path)
    parser.add_argument('--tauri-group', type=int, default=32512, help='Tauri default application icon resource ID')
    parser.add_argument('--tsf', type=Path)
    parser.add_argument('--tsf-group', type=int, default=100, help='Stable IDI_FANGCUN resource ID, not registration ordinal 0')
    parser.add_argument('--setup', type=Path)
    parser.add_argument('--setup-group', default='MAINICON', help='Inno Setup bootstrap icon resource name')
    parser.add_argument('--portable', type=Path)
    parser.add_argument('--sizes', nargs='+', type=int, default=[16, 24, 32, 48])
    parser.add_argument('--wizard-dir', type=Path, default=Path(__file__).resolve().parent / 'brand')
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    result = {'ok': False, 'canonicalIcoSha256': CANONICAL_ICO_SHA256, 'requiredSizes': args.sizes, 'checks': []}
    try:
        expected = ico_frames(args.ico.read_bytes(), CANONICAL_ICO_SHA256, MAIN_SIZES)
        for size, digest in WIZARDS.items():
            path = args.wizard_dir / f'wizard-small-{size}.png'
            data = path.read_bytes()
            require(sha(data) == digest and data[:8] == b'\x89PNG\r\n\x1a\n', 'Wizard image differs from pristine artwork: ' + str(path))
            require(unpack('>II', data, 16) == (size, size), 'Wrong wizard image dimensions')
        result['wizardPngsPristine'] = True
        def verify_binary(label, payload, group):
            result['checks'].append(check_pe(label, payload, expected, args.sizes, group))
            if group == args.tsf_group:
                for identifier, filename, digest in STATUS_ICONS:
                    status = ico_frames((args.ico.parent / filename).read_bytes(), digest, STATUS_SIZES)
                    result['checks'].append(check_pe(
                        f'{label}:{filename}', payload, status, STATUS_SIZES, identifier,
                    ))

        for path, group in ((args.tauri, 32512), (args.tsf, args.tsf_group), (args.setup, 'MAINICON')):
            if path:
                verify_binary(str(path), path.read_bytes(), group)
        if args.portable:
            with ZipFile(args.portable) as archive:
                for basename, group in (('FangCunSettings.exe', 32512), ('FangCunTSF.dll', args.tsf_group)):
                    names = [name for name in archive.namelist() if Path(name).name == basename]
                    require(len(names) == 1, 'Missing/duplicate portable member: ' + basename)
                    verify_binary(str(args.portable) + '!' + names[0], archive.read(names[0]), group)
        require(result['checks'], 'Supply --tauri/--tsf, --setup or --portable')
        result['ok'] = True
    except (ValueError, OSError, struct.error) as error:
        result['error'] = str(error)
    output = json.dumps(result, ensure_ascii=False, indent=2) + '\n'
    if args.report:
        args.report.write_text(output)
    print(output, end='')
    return 0 if result['ok'] else 1


if __name__ == '__main__':
    sys.exit(main())
