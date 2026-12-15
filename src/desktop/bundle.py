#!/usr/bin/env python3
"""Package a cross-compiled VALEDOOM executable for macOS, including its icon."""
import argparse
import plistlib
import re
import shutil
import struct
import subprocess
import zlib
from pathlib import Path


PNG = b'\x89PNG\r\n\x1a\n'


def macho_version(data):
    """Use the deployment target the linker actually wrote into this binary."""
    if len(data) < 32 or data[:4] != b'\xcf\xfa\xed\xfe' or struct.unpack_from('<I', data, 12)[0] != 2:
        raise ValueError('Expected a 64-bit Mach-O executable')
    count, size = struct.unpack_from('<II', data, 16)
    pos, end = 32, 32 + size
    for _ in range(count):
        if end > len(data) or pos + 8 > end:
            raise ValueError('Truncated Mach-O load commands')
        command, length = struct.unpack_from('<II', data, pos)
        if length < 8 or pos + length > end:
            raise ValueError('Invalid Mach-O load command')
        if command == 0x24 and length >= 16:  # LC_VERSION_MIN_MACOSX
            minimum = struct.unpack_from('<I', data, pos + 8)[0]
        elif command == 0x32 and length >= 24:  # LC_BUILD_VERSION
            platform, minimum = struct.unpack_from('<II', data, pos + 8)
            if platform != 1:
                raise ValueError('Expected a macOS executable')
        else:
            pos += length
            continue
        return f'{minimum >> 16}.{(minimum >> 8) & 255}.{minimum & 255}'
    raise ValueError('Mach-O executable has no macOS deployment target')


def favicon_rows(data):
    """Decode the project's square, non-interlaced RGBA8 PNG without Pillow."""
    if data[:8] != PNG or data[8:16] != b'\0\0\0\rIHDR' or len(data) < 33:
        raise ValueError('Expected a PNG favicon')
    width, height = struct.unpack_from('>II', data, 16)
    if not 0 < width == height <= 4096 or data[24:29] != b'\x08\x06\0\0\0':
        raise ValueError('Expected a square, non-interlaced 8-bit RGBA favicon')
    pos, compressed = 8, bytearray()
    while True:
        if pos + 12 > len(data):
            raise ValueError('Truncated PNG')
        length, kind = struct.unpack_from('>I4s', data, pos)
        end = pos + 8 + length
        if end + 4 > len(data) or zlib.crc32(data[pos + 4:end]) != struct.unpack_from('>I', data, end)[0]:
            raise ValueError('Corrupt PNG chunk')
        if kind == b'IDAT':
            compressed.extend(data[pos + 8:end])
        if kind == b'IEND':
            break
        pos = end + 4
    stride = 4 * width + 1
    decoder = zlib.decompressobj()
    raw = decoder.decompress(compressed, stride * height + 1)
    if not decoder.eof or len(raw) != stride * height:
        raise ValueError('Invalid PNG scanline data')

    rows = []
    prev = bytes(stride - 1)
    for pos in range(0, len(raw), stride):
        method, row = raw[pos], bytearray(raw[pos + 1:pos + stride])
        if method > 4:
            raise ValueError('Invalid PNG filter')
        for i in range(len(row)):
            left = row[i - 4] if i >= 4 else 0
            up = prev[i]
            if method == 4:  # Paeth
                corner = prev[i - 4] if i >= 4 else 0
                a, b = abs(up - corner), abs(left - corner)
                c = abs(left + up - 2 * corner)
                predictor = left if a <= b and a <= c else up if b <= c else corner
            else:
                predictor = (0, left, up, (left + up) // 2)[method]
            row[i] = (row[i] + predictor) & 255
        rows.append(row)
        prev = row
    return rows


def png_chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))


def icon_bytes(favicon):
    rows = favicon_rows(favicon)
    body = bytearray()
    # One PNG per physical resolution. Retina variants share the same pixels.
    for size, names in [(16, [b'icp4']), (32, [b'icp5', b'ic11']), (64, [b'icp6', b'ic12']),
                        (128, [b'ic07']), (256, [b'ic08', b'ic13']), (512, [b'ic09', b'ic14']),
                        (1024, [b'ic10'])]:
        # Sample at pixel centres to keep the pixel-art edges sharp.
        index = [(2 * i + 1) * len(rows) // (2 * size) for i in range(size)]
        pixels = b''.join(b'\0' + b''.join(rows[y][4*x:4*x+4] for x in index) for y in index)
        header = struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0)
        image = PNG + png_chunk(b'IHDR', header) + png_chunk(b'IDAT', zlib.compress(pixels, 9)) + png_chunk(b'IEND', b'')
        for name in names:
            body += struct.pack('>4sI', name, len(image) + 8) + image
    return struct.pack('>4sI', b'icns', len(body) + 8) + body


def create_bundle(binary, favicon, version, output):
    release = re.fullmatch(r'v?([0-9]+\.[0-9]+\.[0-9]+)(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?', version)
    if not release:
        raise ValueError('Expected a release version such as 1.0.0')
    if output.suffix != '.app':
        raise ValueError('Output must be an .app directory')
    minimum = macho_version(binary.read_bytes())
    icon = icon_bytes(favicon.read_bytes())
    contents = output / 'Contents'
    executable = contents / 'MacOS' / 'VALEDOOM'
    resources = contents / 'Resources'
    executable.parent.mkdir(parents=True, exist_ok=True)
    resources.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(binary, executable)
    executable.chmod(0o755)
    (resources / 'AppIcon.icns').write_bytes(icon)
    info = {
        'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleIdentifier': 'com.github.flameshikari.valedoom',
        'CFBundleName': 'VALEDOOM',
        'CFBundleDisplayName': 'VALEDOOM',
        'CFBundleExecutable': executable.name,
        'CFBundlePackageType': 'APPL',
        'CFBundleIconFile': 'AppIcon.icns',
        'CFBundleShortVersionString': release[1],
        'CFBundleVersion': release[1],
        'LSMinimumSystemVersion': minimum,
        'NSHighResolutionCapable': True,
        'NSPrincipalClass': 'NSApplication',
        'NSAppTransportSecurity': {'NSAllowsLocalNetworking': True},
        'NSMicrophoneUsageDescription': 'VALEDOOM uses the guitar input for tuning, input monitoring and calibration.',
    }
    (contents / 'Info.plist').write_bytes(plistlib.dumps(info))
    (contents / 'PkgInfo').write_bytes(b'APPL????')
    codesign = shutil.which('codesign')
    if codesign:
        subprocess.run([codesign, '--force', '--sign', '-', output.resolve()], check=True)
        subprocess.run([codesign, '--verify', '--deep', '--strict', output.resolve()], check=True)
    return output


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('executable', type=Path)
    parser.add_argument('png', type=Path)
    parser.add_argument('version')
    parser.add_argument('output', type=Path, metavar='OUTPUT.app')
    args = parser.parse_args()
    print(create_bundle(args.executable, args.png, args.version, args.output))
