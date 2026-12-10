# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests that the Alpine package checks refuse what they must (step 24.1).

A tampered APKINDEX and a tampered .apk are refused (signature, control
checksum and data hash), a package missing from the branch fails with a
message naming it, and one real, signed Alpine package (the one
@alpine_busybox fetched) verifies against the checked-in keys, so the format
and the keys are what Alpine really uses. The other cases use packages signed
here with a throwaway RSA key (generated at run time; only the public half is
ever given to apk.py).
"""

import gzip
import hashlib
import io
import json
import os
import sys
import tarfile
import tempfile
import unittest

import apk
from apk_fixture import KEY, KEY_FILE, flip, make_apk, make_index
from apk_fixture import signature as _signature
from apk_fixture import tar_gz as _tar_gz


class VerifierTest(unittest.TestCase):
    """rsa_verify accepts exactly one encoding of a signature."""

    DATA = b'signed bytes'

    def verify(self, signature, algorithm='sha1'):
        return apk.rsa_verify(KEY.pem, algorithm, self.DATA, signature)

    def block(self, padding_byte=0xFF, block_type=1, algorithm='sha1',
              trailer=b'', pad_len=None, separator=b'\x00'):
        digest = KEY.digest_info(self.DATA, algorithm)
        if pad_len is None:
            pad_len = KEY.size() - len(digest) - 3 - len(trailer)
        return (b'\x00' + bytes([block_type]) + bytes([padding_byte]) * pad_len
                + separator + digest + trailer)

    def test_the_well_formed_signature_is_accepted(self):
        self.assertTrue(self.verify(KEY.sign_block(self.block())))

    def test_garbage_padding_behind_the_right_digest_is_refused(self):
        self.assertFalse(self.verify(KEY.sign_block(self.block(0xFE))))
        mixed = bytearray(self.block())
        mixed[5] = 0x00
        self.assertFalse(self.verify(KEY.sign_block(bytes(mixed))))

    def test_block_type_2_is_refused(self):
        self.assertFalse(self.verify(KEY.sign_block(self.block(block_type=2))))

    def test_trailing_garbage_after_the_digest_is_refused(self):
        # The classic forgery for lenient parsers: a short run of padding
        # and junk after the hash.
        self.assertFalse(self.verify(KEY.sign_block(
            self.block(trailer=b'\x01' * 20))))

    def test_a_missing_separator_is_refused(self):
        self.assertFalse(self.verify(KEY.sign_block(
            self.block(separator=b'\xff'))))

    def test_a_signature_of_the_wrong_hash_is_refused(self):
        self.assertFalse(self.verify(KEY.sign(b'other bytes')))
        self.assertFalse(self.verify(KEY.sign(self.DATA, 'sha256')))

    def test_a_signature_not_below_the_modulus_is_refused(self):
        good = int.from_bytes(KEY.sign(self.DATA), 'big')
        forged = (good + KEY.n).to_bytes(KEY.size() + 1, 'big')
        self.assertFalse(self.verify(forged))
        same_length = good + KEY.n
        if same_length.bit_length() <= KEY.size() * 8:
            self.assertFalse(self.verify(same_length.to_bytes(KEY.size(),
                                                              'big')))

    def test_sha256_signatures_are_accepted_and_checked(self):
        signature = KEY.sign(self.DATA, 'sha256')
        self.assertTrue(self.verify(signature, 'sha256'))
        self.assertFalse(self.verify(signature, 'sha1'))
        self.assertFalse(self.verify(flip(signature, 40), 'sha256'))

    def test_an_rsa256_signed_index_and_apk_are_verified(self):
        keys = {KEY_FILE: KEY.pem}
        body = _tar_gz({'DESCRIPTION': b'v3.99.0-1-gabc',
                        'APKINDEX': b'P:x\nV:1\n\n'})
        index = _signature(body, 'sha256') + body
        self.assertEqual(apk.parse_index(index, keys)[0]['P'], 'x')
        forged = _tar_gz({'DESCRIPTION': b'v3.99.0-1-gabc',
                          'APKINDEX': b'P:evil\nV:1\n\n'})
        with self.assertRaisesRegex(apk.ApkError, 'BAD SIGNATURE'):
            apk.parse_index(_signature(body, 'sha256') + forged, keys)


class StreamTest(unittest.TestCase):

    def test_a_stream_that_inflates_beyond_the_limit_is_refused(self):
        bomb = gzip.compress(b'\0' * (4 << 20), mtime=0)
        with self.assertRaisesRegex(apk.ApkError, 'larger than'):
            apk.split_streams(bomb, max_size=1 << 20)

    def test_a_stream_within_the_limit_is_accepted(self):
        data = gzip.compress(b'\0' * (1 << 20), mtime=0)
        self.assertEqual(len(apk.split_streams(data, max_size=1 << 20)[0][1]),
                         1 << 20)


class IndexTest(unittest.TestCase):

    def setUp(self):
        self.keys = {KEY_FILE: KEY.pem}
        self.records = [{
            'C': 'Q1x', 'P': 'hello', 'V': '1.2-r0', 'o': 'hello-origin'
        }]

    def test_signed_index_is_read(self):
        packages = apk.parse_index(make_index(self.records), self.keys)
        self.assertEqual([p['P'] for p in packages], ['hello'])

    def test_tampered_index_is_refused(self):
        index = make_index(self.records)
        streams = apk.split_streams(index)
        # Rebuild the second stream with one package's version changed, keep
        # the signature of the original.
        forged = _tar_gz({
            'DESCRIPTION': b'test',
            'APKINDEX': b'C:Q1x\nP:hello\nV:9.9-r0\n\n'
        })
        with self.assertRaisesRegex(apk.ApkError, 'BAD SIGNATURE'):
            apk.parse_index(streams[0][0] + forged, self.keys)

    def test_index_with_a_flipped_bit_is_refused(self):
        index = make_index(self.records)
        signature_length = len(apk.split_streams(index)[0][0])
        with self.assertRaises(apk.ApkError):
            apk.parse_index(flip(index, signature_length + 20), self.keys)

    def test_index_signed_by_an_unknown_key_is_refused(self):
        with self.assertRaisesRegex(apk.ApkError, 'not one of the'):
            apk.parse_index(make_index(self.records),
                            {'other-key.rsa.pub': KEY.pem})

    def test_truncated_index_is_refused(self):
        with self.assertRaises(apk.ApkError):
            apk.parse_index(make_index(self.records)[:-8], self.keys)


class BranchTest(unittest.TestCase):
    """The index is bound to the branch the repository names."""

    def setUp(self):
        self.keys = {KEY_FILE: KEY.pem}
        self.index = make_index([{'C': 'Q1x', 'P': 'a', 'V': '1'}])

    def run_index(self, branch, index=None):
        with tempfile.TemporaryDirectory() as tmp:
            key = os.path.join(tmp, KEY_FILE)
            with open(key, 'w') as f:
                f.write(KEY.pem)
            path = os.path.join(tmp, 'APKINDEX-main.tar.gz')
            with open(path, 'wb') as f:
                f.write(index or self.index)
            stderr, old = io.StringIO(), sys.stderr
            sys.stderr = stderr
            try:
                rc = apk.main([
                    'index', '--key', key, '--branch', branch, '--out',
                    os.path.join(tmp, 'index.json'), f'main={path}'
                ])
            finally:
                sys.stderr = old
            return rc, stderr.getvalue()

    def test_a_release_branch_is_accepted(self):
        self.assertEqual(self.run_index('v3.99')[0], 0)

    def test_rolling_and_alias_branches_are_refused(self):
        for branch in ('edge', 'latest-stable', 'v3', 'v3.99.1', '3.99',
                       'v3.99/../edge'):
            rc, err = self.run_index(branch)
            self.assertEqual(rc, 1, branch)
            self.assertIn('release branch', err)

    def test_an_index_of_another_branch_is_refused(self):
        other = make_index([{'C': 'Q1x', 'P': 'a', 'V': '1'}],
                           description='v3.98.4-12-gdef')
        rc, err = self.run_index('v3.99', other)
        self.assertEqual(rc, 1)
        self.assertIn('v3.98.4-12-gdef', err)
        self.assertIn('v3.99', err)

    def test_the_branch_must_be_followed_by_a_dot(self):
        # v3.9 must not accept the index of v3.99.
        rc, _ = self.run_index('v3.9')
        self.assertEqual(rc, 1)

    def test_an_index_without_a_description_is_refused(self):
        rc, err = self.run_index('v3.99', make_index([{'P': 'a', 'V': '1'}],
                                                     description=''))
        self.assertEqual(rc, 1)


class ApkTest(unittest.TestCase):

    def setUp(self):
        self.keys = {KEY_FILE: KEY.pem}

    def test_signed_apk_verifies(self):
        data = apk.verify_apk(make_apk(), self.keys)
        self.assertTrue(data)

    def test_tampered_data_is_refused(self):
        streams = apk.split_streams(make_apk())
        # The last stream is the data tar: the signature covers only the
        # control stream, the datahash covers the data.
        forged = _tar_gz({'usr/share/hello': b'evil\n'})
        with self.assertRaisesRegex(apk.ApkError, 'datahash'):
            apk.verify_apk(streams[0][0] + streams[1][0] + forged, self.keys)

    def test_tampered_control_is_refused(self):
        package = make_apk()
        streams = apk.split_streams(package)
        control = _tar_gz({'.PKGINFO': b'pkgname = evil\ndatahash = 0\n'})
        with self.assertRaisesRegex(apk.ApkError, 'BAD SIGNATURE'):
            apk.verify_apk(streams[0][0] + control + streams[2][0], self.keys)

    def test_control_not_matching_the_index_is_refused(self):
        with self.assertRaisesRegex(apk.ApkError, 'does not match the index'):
            apk.verify_apk(make_apk(), self.keys,
                           'Q1AAAAAAAAAAAAAAAAAAAAAAAAAA=')

    def test_control_matching_the_index_is_accepted(self):
        package = make_apk()
        checksum = apk.control_checksum(apk.split_streams(package)[1][0])
        self.assertTrue(apk.verify_apk(package, self.keys, checksum))

    def test_unpack_refuses_a_tampered_apk_and_extracts_nothing(self):
        package = make_apk()
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, 'p.apk')
            with open(path, 'wb') as f:
                f.write(flip(package, len(package) - 40))
            out = os.path.join(tmp, 'root')
            with self.assertRaises(apk.ApkError):
                apk.unpack(path, self.keys, '', out)
            self.assertFalse(os.path.exists(out))

    def test_absolute_symlinks_become_relative(self):
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode='w') as archive:
            link = tarfile.TarInfo('usr/bin/tool')
            link.type = tarfile.SYMTYPE
            link.linkname = '/usr/lib/tool'
            archive.addfile(link)
        data = gzip.compress(buf.getvalue(), mtime=0)
        pkginfo = (f'datahash = {hashlib.sha256(data).hexdigest()}\n'
                   ).encode('ascii')
        control = _tar_gz({'.PKGINFO': pkginfo})
        package = _signature(control) + control + data
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, 'p.apk')
            with open(path, 'wb') as f:
                f.write(package)
            root = os.path.join(tmp, 'root')
            apk.unpack(path, self.keys, '', root)
            os.makedirs(os.path.join(root, 'usr/lib'))
            with open(os.path.join(root, 'usr/lib/tool'), 'w') as f:
                f.write('x')
            self.assertEqual(apk.finish(root), [])
            self.assertEqual(
                os.readlink(os.path.join(root, 'usr/bin/tool')),
                '../lib/tool')

    def test_dangling_symlinks_are_removed(self):
        with tempfile.TemporaryDirectory() as tmp:
            os.symlink('/usr/lib/nowhere', os.path.join(tmp, 'link'))
            self.assertEqual(apk.finish(tmp), ['link'])
            self.assertFalse(os.path.lexists(os.path.join(tmp, 'link')))


def make_apk_with(members):
    """Returns a signed .apk whose data tar holds the given TarInfo members.

    members: a list of (TarInfo, bytes or None).
    """
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w') as archive:
        for info, content in members:
            archive.addfile(info, io.BytesIO(content) if content else None)
    data = gzip.compress(buf.getvalue(), mtime=0)
    pkginfo = (f'datahash = {hashlib.sha256(data).hexdigest()}\n'
               ).encode('ascii')
    control = _tar_gz({'.PKGINFO': pkginfo})
    return _signature(control) + control + data


def _member(name, kind='file', link='', size=0):
    info = tarfile.TarInfo(name)
    info.size = size
    info.mode = 0o644
    if kind == 'symlink':
        info.type, info.linkname = tarfile.SYMTYPE, link
    elif kind == 'hardlink':
        info.type, info.linkname = tarfile.LNKTYPE, link
    elif kind == 'chardev':
        info.type, info.devmajor, info.devminor = tarfile.CHRTYPE, 1, 3
    return info


class ExtractionTest(unittest.TestCase):
    """What a signed package may not do while it is unpacked.

    The signature proves who built the package, not that it is harmless:
    the extraction must stay inside its directory whatever the tar says.
    """

    def setUp(self):
        self.keys = {KEY_FILE: KEY.pem}
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = os.path.join(self.tmp.name, 'root')
        self.outside = os.path.join(self.tmp.name, 'outside')
        os.makedirs(self.outside)

    def unpack(self, members):
        path = os.path.join(self.tmp.name, 'p.apk')
        with open(path, 'wb') as f:
            f.write(make_apk_with(members))
        apk.unpack(path, self.keys, '', self.root)

    def assertRefused(self, members):
        before = sorted(os.listdir(self.outside))
        with self.assertRaises(apk.ApkError):
            self.unpack(members)
        self.assertEqual(sorted(os.listdir(self.outside)), before)

    def test_a_path_leaving_the_directory_is_refused(self):
        self.assertRefused([(_member('../outside/x', size=1), b'x')])

    def test_an_absolute_hard_link_is_refused(self):
        host_file = os.path.join(self.outside, 'host')
        with open(host_file, 'w') as f:
            f.write('host')
        self.assertRefused([
            (_member('x', 'hardlink', link=host_file), None),
            (_member('x', size=4), b'evil'),
        ])
        with open(host_file) as f:
            self.assertEqual(f.read(), 'host')

    def test_a_hard_link_leaving_the_directory_is_refused(self):
        self.assertRefused([(_member('x', 'hardlink', link='../outside/h'),
                             None)])

    def test_a_device_node_is_refused(self):
        self.assertRefused([(_member('dev/null', 'chardev'), None)])

    def test_a_relative_symlink_leaving_the_directory_is_refused(self):
        self.assertRefused([(_member('a/b', 'symlink',
                                     link='../../outside'), None)])

    def test_a_symlink_to_a_directory_cannot_be_written_through(self):
        self.assertRefused([
            (_member('d', 'symlink', link='../outside'), None),
            (_member('d/x', size=4), b'evil'),
        ])

    def test_an_absolute_symlink_becomes_relative_inside_the_tree(self):
        self.unpack([(_member('usr/bin/tool', 'symlink',
                              link='/usr/lib/tool'), None),
                     (_member('usr/lib/tool', size=1), b'x')])
        link = os.path.join(self.root, 'usr/bin/tool')
        self.assertEqual(os.readlink(link), '../lib/tool')
        apk.finish(self.root)
        self.assertTrue(os.path.exists(link))

    def test_finish_refuses_a_link_that_resolves_outside_the_tree(self):
        os.makedirs(self.root)
        os.symlink('../outside', os.path.join(self.root, 'escape'))
        with self.assertRaisesRegex(apk.ApkError, 'escape'):
            apk.finish(self.root)

    def test_finish_follows_chains_of_links(self):
        os.makedirs(os.path.join(self.root, 'a'))
        os.symlink('b', os.path.join(self.root, 'a', 'one'))
        os.symlink('../a/one', os.path.join(self.root, 'two'))
        os.symlink('../outside', os.path.join(self.root, 'a', 'b'))
        with self.assertRaises(apk.ApkError):
            apk.finish(self.root)


class RealPackageTest(unittest.TestCase):
    """A real Alpine package, signed by a key checked in under keys/."""

    def setUp(self):
        self.keys = apk.load_keys(KEY_FILES)
        with open(REAL_APK, 'rb') as f:
            self.package = f.read()

    def test_verifies(self):
        self.assertTrue(apk.verify_apk(self.package, self.keys))

    def test_tampered_copy_is_refused(self):
        streams = apk.split_streams(self.package)
        control_start = len(streams[0][0])
        with self.assertRaises(apk.ApkError):
            apk.verify_apk(flip(self.package, control_start + 20), self.keys)

    def test_tampered_data_segment_is_refused(self):
        streams = apk.split_streams(self.package)
        data_start = len(streams[0][0]) + len(streams[1][0])
        with self.assertRaises(apk.ApkError):
            apk.verify_apk(flip(self.package, data_start + 20), self.keys)

    def test_unknown_key_is_refused(self):
        with self.assertRaisesRegex(apk.ApkError, 'not one of the'):
            apk.verify_apk(self.package, {'unrelated.rsa.pub': KEY.pem})

    def test_wrong_key_content_is_refused(self):
        name = 'alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub'
        with self.assertRaisesRegex(apk.ApkError, 'BAD SIGNATURE'):
            apk.verify_apk(self.package, {name: KEY.pem})


class ResolveTest(unittest.TestCase):

    PACKAGES = [
        {'P': 'app', 'V': '1.0-r0', 'o': 'app', 'D': 'so:libx.so.1 /bin/sh',
         'repo': 'main'},
        {'P': 'libx', 'V': '2.0-r1', 'o': 'x', 'p': 'so:libx.so.1=1',
         'repo': 'main'},
        {'P': 'libx', 'V': '2.0-r10', 'o': 'x', 'p': 'so:libx.so.1=1',
         'repo': 'main'},
        {'P': 'lonely', 'V': '3.1', 'repo': 'community'},
    ]

    def test_missing_package_names_the_package_and_the_branch(self):
        with self.assertRaises(apk.ApkError) as cm:
            apk.resolve(self.PACKAGES, ['app', 'nonesuch'], 'v3.24', False)
        self.assertIn("'nonesuch'", str(cm.exception))
        self.assertIn('Alpine v3.24', str(cm.exception))

    def test_takes_the_highest_version(self):
        got = apk.resolve(self.PACKAGES, ['libx'], 'v3.24', False)
        self.assertEqual([p['V'] for p in got], ['2.0-r10'])

    def test_closure_follows_providers(self):
        got = apk.resolve(self.PACKAGES, ['app'], 'v3.24', True)
        self.assertEqual([p['P'] for p in got], ['app', 'libx'])

    def test_closure_fails_on_an_unprovided_dependency(self):
        packages = self.PACKAGES + [{'P': 'bad', 'V': '1', 'D': 'so:nope.so'}]
        with self.assertRaisesRegex(apk.ApkError, 'so:nope.so'):
            apk.resolve(packages, ['bad'], 'v3.24', True)

    def test_command_line_reports_a_missing_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            index = os.path.join(tmp, 'index.json')
            with open(index, 'w') as f:
                json.dump({'branch': 'v3.24', 'packages': self.PACKAGES}, f)
            stderr = io.StringIO()
            old = sys.stderr
            sys.stderr = stderr
            try:
                rc = apk.main(['resolve', '--index', index, '--name', 'zzz'])
            finally:
                sys.stderr = old
        self.assertEqual(rc, 1)
        self.assertIn("package 'zzz' is not in Alpine v3.24", stderr.getvalue())


if __name__ == '__main__':
    REAL_APK, *KEY_FILES = sys.argv[1:]
    # @alpine_busybox has no `closure`, so :apks is exactly one apk and
    # $(location) gives that file; a second apk would make Bazel fail.
    unittest.main(argv=sys.argv[:1])
