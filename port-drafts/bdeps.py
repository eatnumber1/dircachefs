import re
FIX = {
 'absl/base/no_destructor.h':'@absl//absl/base:no_destructor','absl/base/nullability.h':'@absl//absl/base:nullability',
 'absl/cleanup/cleanup.h':'@absl//absl/cleanup',
 'absl/algorithm/container.h':'@absl//absl/algorithm:container','absl/container/btree_map.h':'@absl//absl/container:btree',
 'absl/container/btree_set.h':'@absl//absl/container:btree','absl/container/flat_hash_map.h':'@absl//absl/container:flat_hash_map',
 'absl/container/flat_hash_set.h':'@absl//absl/container:flat_hash_set',
 'absl/status/status.h':'@absl//absl/status','absl/status/status_macros.h':'@absl//absl/status:status_macros',
 'absl/status/status_matchers.h':'@absl//absl/status:status_matchers','absl/status/statusor.h':'@absl//absl/status:statusor',
 'absl/strings/str_format.h':'@absl//absl/strings:str_format','gmock/gmock.h':'@googletest//:gtest_main','gtest/gtest.h':'@googletest//:gtest_main',
 're2/re2.h':'@re2','simdjson.h':'@simdjson'}
def dep(h, special):
    if h in special: return special[h]
    if h in FIX: return FIX[h]
    if h.startswith('absl/strings/'): return '@absl//absl/strings'
    if h.startswith('absl/time/'): return '@absl//absl/time'
    if h == 'bedrock/fd.h': return '//bedrock:syscalls'
    p, _, n = h.rpartition('/')
    return '//%s:%s' % (p, n[:-2])
def deps(files, own, pkg, special={}):
    out = set()
    for f in files:
        for h in re.findall(r'^#include "([^"]+)"', open(f).read(), re.M):
            d = dep(h, special)
            if d.startswith('//' + pkg + ':'): d = d[len(pkg)+2:]
            if d not in own: out.add(d)
    rank = lambda d: (0 if d[0]==':' else 1 if d[0]=='/' else 2, d.replace(':','!'))
    return '    deps = [\n' + ''.join('        "%s",\n' % d for d in sorted(out, key=rank)) + '    ],\n'
