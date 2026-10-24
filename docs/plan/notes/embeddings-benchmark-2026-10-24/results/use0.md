## Use 0: duplicate code

| quantity | value |
|---|---|
| files (.cc, .h) under dcfs/ and bench/ | 167 |
| function definitions extracted | 2513 |
| dropped: gtest TEST/TEST_F bodies | 859 |
| dropped: fewer than 10 tokens | 287 |
| functions compared | 1367 |
| pairs compared | 933661 |
| ground-truth pairs found in the corpus | 23 |

### The baselines as threshold detectors

| detector | threshold | pairs flagged | truth flagged |
|---|---|---|---|
| winnowing | 0.5 | 3376 | 10/23 |
| call-jaccard | 0.75 | 148 | 1/23 |

### Ground-truth recall and precision@20

| method | truth in top 20 | truth in top 50 | truth in top 100 | precision@20 (truth only) | precision@20 (truth + hand labels) | embedding seconds |
|---|---|---|---|---|---|---|
| winnowing | 0/23 | 1/23 | 1/23 | 0/20 | 17/20 (0 unlabelled) |  |
| call-jaccard | 0/23 | 1/23 | 1/23 | 0/20 | 9/20 (0 unlabelled) |  |
| granite-embedding-30m-english | 3/23 | 4/23 | 4/23 | 3/20 | 4/20 (0 unlabelled) | 696.9 |
| unixcoder-base | 3/23 | 3/23 | 3/23 | 3/20 | 4/20 (0 unlabelled) | 1159.8 |
| bge-small-en-v1.5 | 3/23 | 3/23 | 3/23 | 3/20 | 4/20 (0 unlabelled) | 1150.4 |

### Rank of each ground-truth pair (1 = most similar of 933661)

| family | pair | winnowing | call-jaccard | granite-embedding-30m-english | unixcoder-base | bge-small-en-v1.5 | flagged by a baseline detector |
|---|---|---|---|---|---|---|---|
| fork-exec-wait | bench/process.cc:66:DcfsProcess::Start ~ dcfs/subprocess.cc:49:RunProgram | 23440 | 17098 | 239118 | 56019 | 44102 | - |
| fork-exec-wait | bench/process.cc:66:DcfsProcess::Start ~ dcfs/testonly/process.cc:34:RunCommand | 76073 | 102255 | 244700 | 207390 | 105757 | - |
| errno-of | dcfs/backing.cc:80:ErrnoOf ~ dcfs/backing_test.cc:98:ErrnoOf | 954 | 889112 | 18 | 2 | 5 | winnowing |
| errno-of | dcfs/backing.cc:80:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 954 | 889112 | 18 | 2 | 5 | winnowing |
| errno-of | dcfs/backing.cc:80:ErrnoOf ~ dcfs/testonly/trace_recorder.cc:91:ErrnoOf | 32198 | 889112 | 439 | 677 | 634 | - |
| mount-id | dcfs/backing.cc:359:MountId ~ dcfs/file_handle.cc:67:MountIdFromStatx | 21546 | 597710 | 953 | 1701 | 556 | - |
| getdents | dcfs/backing.cc:488:ReadDirNames ~ dcfs/testonly/files.h:48:ListDirectory | 3518 | 2099 | 2594 | 706 | 2025 | - |
| errno-of | dcfs/backing_test.cc:98:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 954 | 889112 | 18 | 2 | 5 | winnowing |
| errno-of | dcfs/backing_test.cc:98:ErrnoOf ~ dcfs/testonly/trace_recorder.cc:91:ErrnoOf | 32198 | 889112 | 439 | 677 | 634 | - |
| errno-of | dcfs/dir_cache_fs_test.cc:563:ErrnoOf ~ dcfs/testonly/trace_recorder.cc:91:ErrnoOf | 32198 | 889112 | 439 | 677 | 634 | - |
| stat-columns | dcfs/metadata_cache.cc:198:DecodeAttr ~ dcfs/metadata_cache.cc:241:GetStub | 9686 | 4211 | 5036 | 931 | 3784 | - |
| read-to-eof | dcfs/proc_file.cc:25:ReadProcFile ~ dcfs/startup_channel.cc:38:ReadReport | 1144 | 253 | 1024 | 848 | 1059 | winnowing |
| read-to-eof | dcfs/proc_file.cc:25:ReadProcFile ~ dcfs/startup_channel_test.cc:25:ReadAll | 5708 | 17851 | 11711 | 19287 | 8542 | - |
| read-to-eof | dcfs/proc_file.cc:25:ReadProcFile ~ dcfs/subprocess.cc:25:ReadAll | 1144 | 253 | 2232 | 1100 | 1069 | winnowing |
| read-to-eof | dcfs/proc_file.cc:25:ReadProcFile ~ dcfs/testonly/files.h:26:ReadAll | 1817 | 3276 | 3795 | 3245 | 4087 | winnowing |
| wait-status | dcfs/startup_channel.cc:30:DescribeWaitStatus ~ dcfs/testonly/process.cc:27:DescribeWaitStatus | 115 | 220 | 48 | 191 | 340 | winnowing |
| read-to-eof | dcfs/startup_channel.cc:38:ReadReport ~ dcfs/startup_channel_test.cc:25:ReadAll | 4515 | 8547 | 3094 | 7883 | 1886 | - |
| read-to-eof | dcfs/startup_channel.cc:38:ReadReport ~ dcfs/subprocess.cc:25:ReadAll | 39 | 30 | 213 | 572 | 468 | winnowing, call-jaccard |
| read-to-eof | dcfs/startup_channel.cc:38:ReadReport ~ dcfs/testonly/files.h:26:ReadAll | 1536 | 642 | 2165 | 1821 | 3054 | winnowing |
| read-to-eof | dcfs/startup_channel_test.cc:25:ReadAll ~ dcfs/subprocess.cc:25:ReadAll | 4515 | 8547 | 5141 | 25384 | 5252 | - |
| read-to-eof | dcfs/startup_channel_test.cc:25:ReadAll ~ dcfs/testonly/files.h:26:ReadAll | 6748 | 540 | 5608 | 22061 | 6977 | - |
| read-to-eof | dcfs/subprocess.cc:25:ReadAll ~ dcfs/testonly/files.h:26:ReadAll | 1536 | 642 | 3132 | 4210 | 5019 | winnowing |
| fork-exec-wait | dcfs/subprocess.cc:49:RunProgram ~ dcfs/testonly/process.cc:34:RunCommand | 32577 | 4760 | 16541 | 3450 | 21698 | - |

### granite-embedding-30m-english: its top 20 pairs the baseline misses

Baseline finds = top 50 of winnowing or of call-jaccard. Precision@20 on the
rest: 3/20 truth only, 3/20 with hand labels (0 unlabelled).

Against the threshold detectors instead (any pair they flag is theirs): 0/20
truth only, 0/20 with hand labels (0 unlabelled).

| # | pair | cosine | label |
|---|---|---|---|
| 1 | bench/dm_delay.cc:99:Exists ~ dcfs/fsck_test.cc:191:Exists | 1.000 | trivial |
| 2 | dcfs/dir_cache_fs_test.cc:4701:Send ~ dcfs/fuse_request_channel_test.cc:277:Send | 1.000 | no |
| 3 | dcfs/metadata_cache_test.cc:47:TestDeviceId ~ dcfs/migrate_test.cc:40:TestDeviceId | 1.000 | trivial |
| 4 | dcfs/backing_test.cc:165:Path ~ dcfs/dir_cache_fs_test.cc:752:Path | 1.000 | trivial |
| 5 | dcfs/backing_test.cc:165:Path ~ dcfs/mounts_below_test.cc:49:Path | 1.000 | trivial |
| 6 | dcfs/dir_cache_fs_test.cc:752:Path ~ dcfs/mounts_below_test.cc:49:Path | 1.000 | trivial |
| 7 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:151:void | 1.000 | trivial |
| 8 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:157:void | 1.000 | trivial |
| 9 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:184:void | 1.000 | trivial |
| 10 | dcfs/dir_cache_fs_test.cc:151:void ~ dcfs/dir_cache_fs_test.cc:157:void | 1.000 | trivial |
| 11 | dcfs/dir_cache_fs_test.cc:151:void ~ dcfs/dir_cache_fs_test.cc:184:void | 1.000 | trivial |
| 12 | dcfs/dir_cache_fs_test.cc:157:void ~ dcfs/dir_cache_fs_test.cc:184:void | 1.000 | trivial |
| 13 | dcfs/asan_runtime_test.cc:12:Escape ~ dcfs/ubsan_runtime_test.cc:15:Escape | 1.000 | trivial |
| 14 | dcfs/dir_cache_fs_test.cc:567:AppendBytes ~ dcfs/fuse_request_channel_test.cc:153:AppendBytes | 1.000 | trivial |
| 15 | dcfs/dir_cache_fs_test.cc:567:AppendBytes ~ dcfs/session_loop_test.cc:83:Append | 1.000 | trivial |
| 16 | dcfs/fuse_request_channel_test.cc:153:AppendBytes ~ dcfs/session_loop_test.cc:83:Append | 1.000 | trivial |
| 17 | dcfs/backing.cc:80:ErrnoOf ~ dcfs/backing_test.cc:98:ErrnoOf | 1.000 | truth |
| 18 | dcfs/backing.cc:80:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 1.000 | truth |
| 19 | dcfs/backing_test.cc:98:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 1.000 | truth |
| 20 | dcfs/metadata_cache.cc:53:Blob ~ dcfs/migrate.cc:31:AsBlob | 1.000 | trivial |

Ground-truth pairs the baseline finds and granite-embedding-30m-english ranks
below 50: dcfs/startup_channel.cc:38:ReadReport ~ dcfs/subprocess.cc:25:ReadAll
(rank 213)

### unixcoder-base: its top 20 pairs the baseline misses

Baseline finds = top 50 of winnowing or of call-jaccard. Precision@20 on the
rest: 3/20 truth only, 3/20 with hand labels (0 unlabelled).

Against the threshold detectors instead (any pair they flag is theirs): 0/20
truth only, 2/20 with hand labels (0 unlabelled).

| # | pair | cosine | label |
|---|---|---|---|
| 1 | dcfs/metadata_cache_test.cc:47:TestDeviceId ~ dcfs/migrate_test.cc:40:TestDeviceId | 1.000 | trivial |
| 2 | dcfs/backing.cc:80:ErrnoOf ~ dcfs/backing_test.cc:98:ErrnoOf | 1.000 | truth |
| 3 | dcfs/backing.cc:80:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 1.000 | truth |
| 4 | dcfs/backing_test.cc:98:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 1.000 | truth |
| 5 | dcfs/dir_cache_fs_test.cc:4701:Send ~ dcfs/fuse_request_channel_test.cc:277:Send | 1.000 | no |
| 6 | dcfs/metadata_cache.cc:53:Blob ~ dcfs/migrate.cc:31:AsBlob | 1.000 | trivial |
| 7 | dcfs/metadata_cache.cc:53:Blob ~ dcfs/migrate_test.cc:36:Blob | 1.000 | trivial |
| 8 | dcfs/migrate.cc:31:AsBlob ~ dcfs/migrate_test.cc:36:Blob | 1.000 | trivial |
| 9 | dcfs/asan_runtime_test.cc:12:Escape ~ dcfs/ubsan_runtime_test.cc:15:Escape | 1.000 | trivial |
| 10 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:151:void | 1.000 | trivial |
| 11 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:157:void | 1.000 | trivial |
| 12 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:184:void | 1.000 | trivial |
| 13 | dcfs/dir_cache_fs_test.cc:151:void ~ dcfs/dir_cache_fs_test.cc:157:void | 1.000 | trivial |
| 14 | dcfs/dir_cache_fs_test.cc:151:void ~ dcfs/dir_cache_fs_test.cc:184:void | 1.000 | trivial |
| 15 | dcfs/dir_cache_fs_test.cc:157:void ~ dcfs/dir_cache_fs_test.cc:184:void | 1.000 | trivial |
| 16 | dcfs/fuse_request_channel_test.cc:260:Send ~ dcfs/fuse_request_test.cc:143:Send | 1.000 | no |
| 17 | dcfs/dir_cache_fs_test.cc:567:AppendBytes ~ dcfs/fuse_request_channel_test.cc:153:AppendBytes | 1.000 | trivial |
| 18 | dcfs/dir_cache_fs_test.cc:567:AppendBytes ~ dcfs/session_loop_test.cc:83:Append | 1.000 | trivial |
| 19 | dcfs/fuse_request_channel_test.cc:153:AppendBytes ~ dcfs/session_loop_test.cc:83:Append | 1.000 | trivial |
| 20 | dcfs/dir_cache_fs_test.cc:1015:if ~ dcfs/dir_cache_fs_test.cc:1191:if | 1.000 | no |

Ground-truth pairs the baseline finds and unixcoder-base ranks below 50:
dcfs/startup_channel.cc:38:ReadReport ~ dcfs/subprocess.cc:25:ReadAll (rank 572)

### bge-small-en-v1.5: its top 20 pairs the baseline misses

Baseline finds = top 50 of winnowing or of call-jaccard. Precision@20 on the
rest: 3/20 truth only, 3/20 with hand labels (0 unlabelled).

Against the threshold detectors instead (any pair they flag is theirs): 0/20
truth only, 2/20 with hand labels (0 unlabelled).

| # | pair | cosine | label |
|---|---|---|---|
| 1 | dcfs/metadata_cache_test.cc:47:TestDeviceId ~ dcfs/migrate_test.cc:40:TestDeviceId | 1.000 | trivial |
| 2 | dcfs/dir_cache_fs_test.cc:567:AppendBytes ~ dcfs/fuse_request_channel_test.cc:153:AppendBytes | 1.000 | trivial |
| 3 | dcfs/dir_cache_fs_test.cc:567:AppendBytes ~ dcfs/session_loop_test.cc:83:Append | 1.000 | trivial |
| 4 | dcfs/fuse_request_channel_test.cc:153:AppendBytes ~ dcfs/session_loop_test.cc:83:Append | 1.000 | trivial |
| 5 | dcfs/backing.cc:80:ErrnoOf ~ dcfs/backing_test.cc:98:ErrnoOf | 1.000 | truth |
| 6 | dcfs/backing.cc:80:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 1.000 | truth |
| 7 | dcfs/backing_test.cc:98:ErrnoOf ~ dcfs/dir_cache_fs_test.cc:563:ErrnoOf | 1.000 | truth |
| 8 | dcfs/metadata_cache.cc:53:Blob ~ dcfs/migrate.cc:31:AsBlob | 1.000 | trivial |
| 9 | dcfs/metadata_cache.cc:53:Blob ~ dcfs/migrate_test.cc:36:Blob | 1.000 | trivial |
| 10 | dcfs/migrate.cc:31:AsBlob ~ dcfs/migrate_test.cc:36:Blob | 1.000 | trivial |
| 11 | dcfs/dir_cache_fs_test.cc:4701:Send ~ dcfs/fuse_request_channel_test.cc:277:Send | 1.000 | no |
| 12 | dcfs/dir_cache_fs_test.cc:1015:if ~ dcfs/dir_cache_fs_test.cc:1191:if | 1.000 | no |
| 13 | dcfs/asan_runtime_test.cc:12:Escape ~ dcfs/ubsan_runtime_test.cc:15:Escape | 1.000 | trivial |
| 14 | dcfs/backing_test.cc:165:Path ~ dcfs/dir_cache_fs_test.cc:752:Path | 1.000 | trivial |
| 15 | dcfs/backing_test.cc:165:Path ~ dcfs/mounts_below_test.cc:49:Path | 1.000 | trivial |
| 16 | dcfs/dir_cache_fs_test.cc:752:Path ~ dcfs/mounts_below_test.cc:49:Path | 1.000 | trivial |
| 17 | dcfs/fuse_request_channel_test.cc:260:Send ~ dcfs/fuse_request_test.cc:143:Send | 1.000 | no |
| 18 | bench/dm_delay.cc:99:Exists ~ dcfs/fsck_test.cc:191:Exists | 1.000 | trivial |
| 19 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:151:void | 1.000 | trivial |
| 20 | dcfs/dir_cache_fs_test.cc:145:void ~ dcfs/dir_cache_fs_test.cc:157:void | 1.000 | trivial |

Ground-truth pairs the baseline finds and bge-small-en-v1.5 ranks below 50:
dcfs/startup_channel.cc:38:ReadReport ~ dcfs/subprocess.cc:25:ReadAll (rank 468)

### winnowing: its top 20 pairs

| # | pair | score | label |
|---|---|---|---|
| 1 | dcfs/dir_cache_fs.cc:1169:DirCacheFS::Mknod ~ dcfs/dir_cache_fs.cc:1185:DirCacheFS::Mkdir | 1.000 | dup |
| 2 | dcfs/dir_cache_fs.cc:1169:DirCacheFS::Mknod ~ dcfs/dir_cache_fs.cc:1324:DirCacheFS::Symlink | 1.000 | dup |
| 3 | dcfs/dir_cache_fs.cc:1185:DirCacheFS::Mkdir ~ dcfs/dir_cache_fs.cc:1324:DirCacheFS::Symlink | 1.000 | dup |
| 4 | dcfs/testonly/trace_recorder.cc:964:TraceRecorder::ResolveCommitted ~ dcfs/testonly/trace_recorder.cc:1104:TraceRecorder::PopulateCommitted | 1.000 | pattern |
| 5 | dcfs/dir_cache_fs_test.cc:1494:QueueInit ~ dcfs/dir_cache_fs_test.cc:1512:QueueInterrupt | 1.000 | pattern |
| 6 | dcfs/testonly/trace_recorder.cc:753:TraceRecorder::GetattrEnd ~ dcfs/testonly/trace_recorder.cc:772:TraceRecorder::LookupEnd | 1.000 | dup |
| 7 | dcfs/testonly/trace_recorder.cc:753:TraceRecorder::GetattrEnd ~ dcfs/testonly/trace_recorder.cc:840:TraceRecorder::RefreshEnd | 1.000 | dup |
| 8 | dcfs/testonly/trace_recorder.cc:753:TraceRecorder::GetattrEnd ~ dcfs/testonly/trace_recorder.cc:856:TraceRecorder::SyncEnd | 1.000 | dup |
| 9 | dcfs/testonly/trace_recorder.cc:772:TraceRecorder::LookupEnd ~ dcfs/testonly/trace_recorder.cc:840:TraceRecorder::RefreshEnd | 1.000 | dup |
| 10 | dcfs/testonly/trace_recorder.cc:772:TraceRecorder::LookupEnd ~ dcfs/testonly/trace_recorder.cc:856:TraceRecorder::SyncEnd | 1.000 | dup |
| 11 | dcfs/testonly/trace_recorder.cc:840:TraceRecorder::RefreshEnd ~ dcfs/testonly/trace_recorder.cc:856:TraceRecorder::SyncEnd | 1.000 | dup |
| 12 | dcfs/fuse_request.cc:33:AppendDirEntries ~ dcfs/fuse_request.cc:51:AppendDirEntriesPlus | 1.000 | dup |
| 13 | dcfs/metadata_cache.cc:1256:FillAttr ~ dcfs/metadata_cache.cc:1268:FillXattrs | 1.000 | dup |
| 14 | dcfs/metadata_cache.cc:1256:FillAttr ~ dcfs/metadata_cache.cc:1298:FillSymlink | 1.000 | dup |
| 15 | dcfs/metadata_cache.cc:1268:FillXattrs ~ dcfs/metadata_cache.cc:1298:FillSymlink | 1.000 | dup |
| 16 | dcfs/metadata_cache.cc:375:ChildrenComplete ~ dcfs/metadata_cache.cc:385:IsDirComplete | 1.000 | dup |
| 17 | dcfs/syscalls.cc:406:symlink ~ dcfs/syscalls.cc:436:rename | 1.000 | pattern |
| 18 | dcfs/metadata_cache_test.cc:93:CountRows ~ dcfs/migrate_test.cc:55:CountRows | 1.000 | dup |
| 19 | dcfs/syscalls.cc:80:setfsuid ~ dcfs/syscalls.cc:92:setfsgid | 1.000 | dup |
| 20 | dcfs/fuse_request.cc:320:FuseRequest::ReplyDirs ~ dcfs/fuse_request.cc:328:FuseRequest::ReplyDirsPlus | 1.000 | dup |

### call-jaccard: its top 20 pairs

| # | pair | score | label |
|---|---|---|---|
| 1 | dcfs/dir_cache_fs_test.cc:919:Create ~ dcfs/dir_cache_fs_test.cc:1091:Tmpfile | 1.000 | dup |
| 2 | dcfs/dir_cache_fs_test.cc:897:Open ~ dcfs/dir_cache_fs_test.cc:1119:CopyFileRange | 1.000 | pattern |
| 3 | dcfs/testonly/trace_recorder.cc:964:TraceRecorder::ResolveCommitted ~ dcfs/testonly/trace_recorder.cc:1104:TraceRecorder::PopulateCommitted | 1.000 | pattern |
| 4 | dcfs/dir_cache_fs_test.cc:1494:QueueInit ~ dcfs/dir_cache_fs_test.cc:1512:QueueInterrupt | 1.000 | pattern |
| 5 | dcfs/metadata_cache.cc:241:GetStub ~ dcfs/metadata_cache.cc:398:Readlink | 1.000 | pattern |
| 6 | dcfs/testonly/trace_recorder.cc:753:TraceRecorder::GetattrEnd ~ dcfs/testonly/trace_recorder.cc:772:TraceRecorder::LookupEnd | 1.000 | dup |
| 7 | dcfs/testonly/trace_recorder.cc:753:TraceRecorder::GetattrEnd ~ dcfs/testonly/trace_recorder.cc:840:TraceRecorder::RefreshEnd | 1.000 | dup |
| 8 | dcfs/testonly/trace_recorder.cc:753:TraceRecorder::GetattrEnd ~ dcfs/testonly/trace_recorder.cc:856:TraceRecorder::SyncEnd | 1.000 | dup |
| 9 | dcfs/testonly/trace_recorder.cc:772:TraceRecorder::LookupEnd ~ dcfs/testonly/trace_recorder.cc:840:TraceRecorder::RefreshEnd | 1.000 | dup |
| 10 | dcfs/testonly/trace_recorder.cc:772:TraceRecorder::LookupEnd ~ dcfs/testonly/trace_recorder.cc:856:TraceRecorder::SyncEnd | 1.000 | dup |
| 11 | dcfs/testonly/trace_recorder.cc:840:TraceRecorder::RefreshEnd ~ dcfs/testonly/trace_recorder.cc:856:TraceRecorder::SyncEnd | 1.000 | dup |
| 12 | dcfs/dir_cache_fs_test.cc:1150:Write ~ dcfs/dir_cache_fs_test.cc:1165:Ioctl | 1.000 | pattern |
| 13 | dcfs/testonly/invariant_checker.cc:69:HasDirtyRow ~ dcfs/testonly/invariant_checker.cc:84:HasMutationRow | 1.000 | dup |
| 14 | dcfs/metadata_cache.cc:414:XattrsComplete ~ dcfs/metadata_cache.cc:1532:CountDirty | 1.000 | pattern |
| 15 | dcfs/metadata_cache.cc:375:ChildrenComplete ~ dcfs/metadata_cache.cc:385:IsDirComplete | 1.000 | dup |
| 16 | dcfs/metadata_cache.cc:375:ChildrenComplete ~ dcfs/metadata_cache.cc:414:XattrsComplete | 1.000 | pattern |
| 17 | dcfs/metadata_cache.cc:375:ChildrenComplete ~ dcfs/metadata_cache.cc:868:DirEpoch | 1.000 | pattern |
| 18 | dcfs/metadata_cache.cc:375:ChildrenComplete ~ dcfs/metadata_cache.cc:1532:CountDirty | 1.000 | pattern |
| 19 | dcfs/metadata_cache.cc:385:IsDirComplete ~ dcfs/metadata_cache.cc:414:XattrsComplete | 1.000 | pattern |
| 20 | dcfs/metadata_cache.cc:385:IsDirComplete ~ dcfs/metadata_cache.cc:868:DirEpoch | 1.000 | pattern |

