# Preserved disk-count evidence

Verbatim COST lines and device snapshots from the investigation of
`//test/qemu:fault_ace_mixed_test_ext4` on 2026-11-11 in lane-20.
These are excerpts of captures made while the tests ran, not new test runs.
Serial line terminators are normalized to LF. The first four unmodified
runs' COST lines were overwritten before preservation and are unavailable;
no replacement measurements are presented as those runs.

## COST lines

Instrumented baseline, serial-4561.log:

```text
COST cpu_us=4952111 reads=5422 writes=4470 sectors_read=72480 sectors_written=59416 flushes=1340 dcfs_reads=751 dcfs_writes=630 dcfs_read_bytes=18001920 dcfs_write_bytes=15736832
```

Instrumented baseline, serial-4564.log:

```text
COST cpu_us=5013758 reads=5418 writes=4479 sectors_read=72448 sectors_written=59360 flushes=1350 dcfs_reads=751 dcfs_writes=629 dcfs_read_bytes=18001920 dcfs_write_bytes=15708160
```

Instrumented baseline, serial-4754.log:

```text
COST cpu_us=4827459 reads=5417 writes=4488 sectors_read=72440 sectors_written=59440 flushes=1357 dcfs_reads=751 dcfs_writes=624 dcfs_read_bytes=18001920 dcfs_write_bytes=15708160
```

Readahead off, serial-7118.log:

```text
COST cpu_us=5626611 reads=5428 writes=4472 sectors_read=71832 sectors_written=59368 flushes=1345 dcfs_reads=751 dcfs_writes=625 dcfs_read_bytes=18001920 dcfs_write_bytes=15708160
```

Readahead off, serial-7119.log:

```text
COST cpu_us=5684260 reads=5428 writes=4473 sectors_read=71832 sectors_written=59440 flushes=1344 dcfs_reads=751 dcfs_writes=624 dcfs_read_bytes=18001920 dcfs_write_bytes=15708160
```

Readahead off, serial-7311.log:

```text
COST cpu_us=4854707 reads=5434 writes=4502 sectors_read=71880 sectors_written=59408 flushes=1373 dcfs_reads=751 dcfs_writes=633 dcfs_read_bytes=18001920 dcfs_write_bytes=15736832
```

Cache sync, serial-9611.log:

```text
COST cpu_us=4943610 reads=5519 writes=5473 sectors_read=74816 sectors_written=68352 flushes=1562 dcfs_reads=801 dcfs_writes=945 dcfs_read_bytes=19005440 dcfs_write_bytes=17764352
```

Cache sync, serial-9613.log:

```text
COST cpu_us=5025590 reads=5522 writes=5499 sectors_read=74840 sectors_written=68368 flushes=1586 dcfs_reads=799 dcfs_writes=954 dcfs_read_bytes=18997248 dcfs_write_bytes=17776640
```

Cache sync, serial-9804.log:

```text
COST cpu_us=5056116 reads=5520 writes=5469 sectors_read=74824 sectors_written=68304 flushes=1560 dcfs_reads=801 dcfs_writes=950 dcfs_read_bytes=19005440 dcfs_write_bytes=17764352
```

Restored run, surviving Bazel test.log:

```text
COST cpu_us=4699716 reads=5430 writes=4498 sectors_read=72544 sectors_written=59384 flushes=1372 dcfs_reads=751 dcfs_writes=635 dcfs_read_bytes=18001920 dcfs_write_bytes=15736832
```

## Differing boundaries

First boundary, serial-9611.log:

```text
INVESTIGATION event create handle lookup crash / crash
7:0 rbytes=258048 wbytes=0 rios=63 wios=0 dbytes=0 dios=0
253:0 rbytes=258048 wbytes=0 rios=63 wios=0 dbytes=0 dios=0
7:1 rbytes=4214784 wbytes=4661248 rios=137 wios=249 dbytes=0 dios=0
253:1 rbytes=4214784 wbytes=5357568 rios=137 wios=288 dbytes=0 dios=0
```

First boundary, serial-9613.log:

```text
INVESTIGATION event create handle lookup crash / crash
7:0 rbytes=258048 wbytes=0 rios=63 wios=0 dbytes=0 dios=0
253:0 rbytes=258048 wbytes=0 rios=63 wios=0 dbytes=0 dios=0
7:1 rbytes=4210688 wbytes=4673536 rios=136 wios=253 dbytes=0 dios=0
253:1 rbytes=4210688 wbytes=5369856 rios=136 wios=292 dbytes=0 dios=0
```

Second boundary, serial-9611.log:

```text
INVESTIGATION event unlink listing crash3 listing / crash3
7:0 rbytes=589824 wbytes=0 rios=144 wios=1 dbytes=0 dios=0
253:0 rbytes=589824 wbytes=0 rios=144 wios=1 dbytes=0 dios=0
7:1 rbytes=10543104 wbytes=10477568 rios=329 wios=552 dbytes=0 dios=0
253:1 rbytes=10543104 wbytes=11784192 rios=329 wios=620 dbytes=0 dios=0
```

Second boundary, serial-9613.log:

```text
INVESTIGATION event unlink listing crash3 listing / crash3
7:0 rbytes=589824 wbytes=0 rios=144 wios=1 dbytes=0 dios=0
253:0 rbytes=589824 wbytes=0 rios=144 wios=1 dbytes=0 dios=0
7:1 rbytes=10534912 wbytes=10489856 rios=327 wios=555 dbytes=0 dios=0
253:1 rbytes=10534912 wbytes=11796480 rios=327 wios=623 dbytes=0 dios=0
```
