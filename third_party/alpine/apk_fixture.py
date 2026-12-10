# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Signed Alpine fixtures: a throwaway RSA key, apks and indexes signed by it.

signature_test uses them in memory, and the F896 fixture mirror writes a
mirror of them under a directory (`python3 apk_fixture.py --out DIR ...`).
The key is deterministic and public: it signs nothing real.
"""

import argparse
import base64
import gzip
import hashlib
import io
import os
import random
import shutil
import sys
import tarfile

import apk

KEY_FILE = 'test@example.org-00000000.rsa.pub'


def _is_probable_prime(n, rng):
    if n < 4 or n % 2 == 0:
        return n in (2, 3)
    d, r = n - 1, 0
    while d % 2 == 0:
        d //= 2
        r += 1
    for _ in range(20):
        x = pow(rng.randrange(2, n - 1), d, n)
        if x in (1, n - 1):
            continue
        for _ in range(r - 1):
            x = pow(x, 2, n)
            if x == n - 1:
                break
        else:
            return False
    return True


def _random_prime(bits, rng):
    while True:
        n = rng.getrandbits(bits) | (1 << (bits - 1)) | 1
        if _is_probable_prime(n, rng):
            return n


def _der(tag, content):
    if len(content) < 0x80:
        length = bytes([len(content)])
    else:
        raw = len(content).to_bytes((len(content).bit_length() + 7) // 8,
                                    'big')
        length = bytes([0x80 | len(raw)]) + raw
    return bytes([tag]) + length + content


def _der_int(n):
    raw = n.to_bytes((n.bit_length() + 8) // 8, 'big')
    return _der(0x02, raw)


class TestKey:
    """A 1024-bit RSA key pair for tests (not secret, not for real use)."""

    def __init__(self):
        rng = random.Random(24)
        while True:
            p, q = _random_prime(512, rng), _random_prime(512, rng)
            e = 65537
            phi = (p - 1) * (q - 1)
            if p != q and phi % e != 0:
                break
        self.n = p * q
        self.d = pow(e, -1, phi)
        rsa_key = _der(0x30, _der_int(self.n) + _der_int(e))
        algorithm = _der(0x30, _der(0x06, bytes.fromhex('2a864886f70d010101'))
                         + _der(0x05, b''))
        spki = _der(0x30, algorithm + _der(0x03, b'\x00' + rsa_key))
        b64 = base64.b64encode(spki).decode('ascii')
        self.pem = ('-----BEGIN PUBLIC KEY-----\n' + b64 +
                    '\n-----END PUBLIC KEY-----\n')

    def size(self):
        return (self.n.bit_length() + 7) // 8

    def sign_block(self, block):
        """Signs an already padded block: private-key operation, no checks."""
        return pow(int.from_bytes(block, 'big'), self.d,
                   self.n).to_bytes(self.size(), 'big')

    def digest_info(self, signed, algorithm):
        prefix = {
            'sha1': '3021300906052b0e03021a05000414',
            'sha256': '3031300d060960864801650304020105000420',
        }[algorithm]
        return bytes.fromhex(prefix) + hashlib.new(algorithm, signed).digest()

    def sign(self, signed, algorithm='sha1'):
        digest = self.digest_info(signed, algorithm)
        return self.sign_block(b'\x00\x01' + b'\xff' *
                               (self.size() - len(digest) - 3) + b'\x00' +
                               digest)


KEY = TestKey()


def tar_gz(members):
    """Returns a gzip stream holding a tar of {name: bytes}."""
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w') as archive:
        for name, content in members.items():
            info = tarfile.TarInfo(name)
            info.size = len(content)
            archive.addfile(info, io.BytesIO(content))
    return gzip.compress(buf.getvalue(), mtime=0)


def signature(signed, algorithm='sha1'):
    """The signature tar (RSA, or RSA256 for sha256) of `signed`."""
    scheme = 'RSA' if algorithm == 'sha1' else 'RSA256'
    return tar_gz({f'.SIGN.{scheme}.{KEY_FILE}': KEY.sign(signed, algorithm)})


def make_apk(files=None, name='hello', version='1.0-r0'):
    """Returns the bytes of an .apk signed with the test key."""
    data = tar_gz(files or {'usr/share/hello': b'hello\n'})
    pkginfo = (f'pkgname = {name}\npkgver = {version}\ndatahash = '
               f'{hashlib.sha256(data).hexdigest()}\n').encode('ascii')
    control = tar_gz({'.PKGINFO': pkginfo})
    return signature(control) + control + data


def make_index(records, description='v3.99.0-1-gabc'):
    """Returns the bytes of an APKINDEX.tar.gz signed with the test key."""
    text = '\n\n'.join('\n'.join(f'{k}:{v}' for k, v in r.items())
                       for r in records) + '\n\n'
    body = tar_gz({
        'DESCRIPTION': description.encode('utf-8'),
        'APKINDEX': text.encode('utf-8')
    })
    return signature(body) + body


def flip(data, offset):
    return data[:offset] + bytes([data[offset] ^ 1]) + data[offset + 1:]


def write_mirror(out, branch, version, name='hello', repo='main'):
    """Writes `out`/BRANCH/REPO/x86_64/ holding one package at `version`: its
    apk and the index naming it, both signed by KEY. What an earlier call
    wrote under BRANCH is removed first, as Alpine's mirror drops a
    superseded build."""
    directory = os.path.join(out, branch, repo, 'x86_64')
    shutil.rmtree(os.path.join(out, branch), ignore_errors=True)
    os.makedirs(directory)
    package = make_apk(
        {f'usr/share/{name}': f'{name} {version}\n'.encode('ascii')},
        name, version)
    control = apk.split_streams(package)[1][0]
    record = {'C': apk.control_checksum(control), 'P': name, 'V': version,
              'o': name, 'A': 'x86_64'}
    for file, content in ((f'{name}-{version}.apk', package),
                          ('APKINDEX.tar.gz', make_index(
                              [record], f'{branch}.0-1-gfixture'))):
        with open(os.path.join(directory, file), 'wb') as f:
            f.write(content)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True)
    parser.add_argument('--branch', required=True)
    parser.add_argument('--version', required=True)
    parser.add_argument('--key', help='write the public key to this file')
    args = parser.parse_args(argv)
    write_mirror(args.out, args.branch, args.version)
    if args.key:
        os.makedirs(os.path.dirname(args.key), exist_ok=True)
        with open(args.key, 'w', encoding='ascii') as f:
            f.write(KEY.pem)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
