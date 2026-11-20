command: python3 -I tools/agents/bazel_gate.py bazel test --test_output=errors //tools/agents:model_chain_test //tools/agents:api_route_test //tools/agents:admission_test //tools/agents:foreman_test //tools/agents:cost_model_test //tools/agents:quota_share_test //tools/agents:dashboard_test //tools:repo_shape_test //tools:style_checks_test //formal:admission_grant_pace_test
cwd: /home/russ/Sources/dircachefs/lanes/lane-175
code: 9e008310f with the round-4 changes uncommitted
exit: 0
date: 2026-11-20T09:49:52-08:00
---
INFO: Invocation ID: bf72acb7-2e79-4492-9b4b-b125312077c4
Computing main repo mapping: 
Loading: 
Loading: 0 packages loaded
Analyzing: 10 targets (0 packages loaded, 0 targets configured)
Analyzing: 10 targets (0 packages loaded, 0 targets configured)

INFO: Analyzed 10 targets (0 packages loaded, 0 targets configured).
[102 / 103] 9 / 10 tests; Testing //tools:repo_shape_test; 1s linux-sandbox
[102 / 103] 9 / 10 tests; Testing //tools:repo_shape_test; 11s linux-sandbox
[102 / 103] 9 / 10 tests; Testing //tools:repo_shape_test; 22s disk-cache, linux-sandbox
INFO: Found 10 test targets...
INFO: Elapsed time: 23.023s, Critical Path: 22.39s
INFO: 2 processes: 19 action cache hit, 1 internal, 2 linux-sandbox.
INFO: Build completed successfully, 2 total actions
//formal:admission_grant_pace_test                              (cached) PASSED in 28.2s
//tools:style_checks_test                                       (cached) PASSED in 11.8s
//tools/agents:admission_test                                   (cached) PASSED in 4.9s
//tools/agents:api_route_test                                   (cached) PASSED in 2.9s
//tools/agents:cost_model_test                                  (cached) PASSED in 2.3s
//tools/agents:dashboard_test                                   (cached) PASSED in 4.3s
//tools/agents:foreman_test                                     (cached) PASSED in 217.8s
//tools/agents:model_chain_test                                 (cached) PASSED in 3.2s
//tools/agents:quota_share_test                                 (cached) PASSED in 0.6s
//tools:repo_shape_test                                                  PASSED in 22.3s

Executed 1 out of 10 tests: 10 tests pass.
There were tests whose specified size is too big. Use the --test_verbose_timeout_warnings command line option to see which ones these are.
