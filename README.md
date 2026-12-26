# mARScom Apps

The application and API host for [mARScom](https://github.com/Alex-Pennington/mARScom). The host serves JSON lines and WebSockets on loopback, runs message workflows and owns the station's persistent application data.

The [Phase 9 verifier](https://github.com/Alex-Pennington/mARScom/blob/main/verify-phase9.sh) exercises this host with Network. Both stations in a zero-airtime `--loopback-pair` wake dispatch when work arrives. A nonzero simulated bit rate keeps scheduled polling. No controller or physical modem mode opts in.

## Build the appliance

Check out [Network 666586f](https://github.com/Alex-Pennington/mARScom-network/tree/666586fe42e57ff54a366a5343c86ec6de0ab712) and [Contracts 53e5229](https://github.com/Alex-Pennington/mARScom-contracts/tree/53e5229) beside this checkout. Use Linux with Python 3.10+, CMake 3.20+, a C++17 compiler, SQLite, OpenSSL 3, Expat and zlib development files. From this checkout, choose a new source directory and run

```sh
python3 -B assemble.py ../mARScom-network ../mARScom-contracts ../apps-source
cmake -S ../apps-source -B ../apps-build -DCMAKE_BUILD_TYPE=Release
cmake --build ../apps-build -j4
ctest --test-dir ../apps-build -j2 --output-on-failure
```

This creates a complete appliance source tree from the three children. Edit source here and regenerate in a fresh directory. The 47 [operator pages](guide), their STE cards in `guide/ste/` when there are any, and the [form library](appliance/forms) are embedded during the build. The applications include appliance-core, appliance-cli, pna-keymaster and pna-cipher-check.

## Ownership and checks

| Area | Application source | Representative checks |
|---|---|---|
| Session state, activity and duty | [Inbox](appliance/src/api_inbox.cpp), [Ops](appliance/src/ops.cpp.in), training | test_inbox, test_ops, test_training |
| ACP 126, 127 and 201, compose and receive | [Formats](appliance/docs/formats.md), acp126, acp127, acp201, compose, received | test_acp127, test_compose, test_received, test_templates |
| File transfers | [File blocks](appliance/src/filemsg.cpp), ACP 127 send_file and get_file | test_acp127_ops, [paired API probe](verification/workflows.py) |
| BBS and forms | [BBS engine](appliance/src/bbs.cpp.in), api_bbs, forms, api_forms | test_bbs, test_bbs_migrate, test_forms |
| Voice | [Codec2 payloads](voice/tools/gale_voice.py), MELPe adapter, voice_leg, FLAC and recordings | test_gale_voice.py, voice_chain_test.py, test_flac, test_capture_audio, test_voice_no_decoder |
| Storage | [Store](appliance/src/store.cpp), SQLite statements, records, settings and store modes | test_core, test_records, test_firststart, test_badday |
| Host | [API](appliance/src/api_server.cpp), line_server, web_server, CLI, [API guide](appliance/docs/api.md) | test_core_api, test_web, test_roundtrip, layer_dependencies |

[Assembly](assemble.py) inserts Network's 14 policy sections into four application templates at named markers. Network retains the route, retry, forwarding and receipt decisions. Apps supplies the SQLite implementation to the assembled host. Its headers must match Network's compatibility copy. Only one Store implementation is compiled into the host. Network still carries the Phase 5 copy for standalone tests. The shared interface is the existing Store API, so changes to it require coordinated review.

Contracts supplies the command schema and layer checks. Coordinate page changes with the contract digests and the [Web client](https://github.com/Alex-Pennington/mARScom-web). The voice paths are an overlay for the integrated tools tree. Station retains transmit authorization. Modem provides waveform processing. Codec executables and external MELPe libraries are separate dependencies.

## Release evidence

The [index verifier](https://github.com/Alex-Pennington/mARScom/blob/main/verify-phase6.sh) checks a disposable assembly against Phase 5. Run it from the index with a fresh destination. Set PHASE6_BUILD=1 to build and exercise the API or PHASE6_FULL=1 to include the simulator and Codec2 replays. The [native results](verification/native.csv), [file and form probe](verification/workflows.json), [voice tests](verification/voice.log), [speech replay](verification/codec2.log) and [Phase 1 comparison](verification/results/comparison.csv) are retained here. The release host uses the original fixture Git metadata for executable comparison. A standalone export may report an unknown build ID.

## Source and license

Derived from [Phoenix f1e2d40](https://github.com/Alex-Pennington/phoenix_nest_mars/tree/f1e2d4024907cf46389875acc77d6846b5e70cc2/src/appliance-core) and [Greybeard 9e790b6](https://github.com/Alex-Pennington/greybeard-ale-public/tree/9e790b613d5d88330b50681082e6b70f83ca57d8) through the Phase 5 assembly. The test_capture_audio source adds the standard algorithm header for std::sort. Scrubbed training fixtures preserve their line lengths, original byte patterns and provenance notes. The 47 pages retain the Phase 2 reconciliation. See [GPLv3](LICENSE) and source notices.

### Local status sampling

Use `appliance-cli --port 4100 status --count 10` to read ten successive live JSON replies on one connection. The CLI sends each request after reading the preceding response, stops on error and never retries. The range is 1–1000. A batch occupies one worker, so close unused clients promptly. For a single sample the existing `status` command is unchanged. Each line listener continues to allow eight active sockets and 16 queued sockets.

### Deferrable work on shared Linux CPUs

When separate CPUs are unavailable, launch **only nonessential, independent background writers** with the idle policy. Keep the API, radio controller, safety processes and any dependency they wait on at their normal scheduling policy. The setting applies to the launched child and its descendants. It cannot reprioritize unrelated tenants.

```sh
python3 appliance/packaging/cpu-plan.py --foreground 0,1 --background 0,1 --idle background -- /path/to/deferrable-job
```

Linux SCHED_IDLE can delay a job indefinitely under continuous normal-priority load. Never use it for deadline work, a lock holder the foreground depends on or required station services. Use separate cores or the existing batch policy for work requiring forward progress.

## Checks on a pull request

Every pull request and push to main starts the `suite` workflow. It assembles the suite from the index pins with your commit in place of this repository's pin, and runs what `tools/harness.py select` picks for the changed paths. Apps changes always run the Web checks against the core built from your commit, the contracts gate, the core ctest and the core-services units. A check that fails runs again on the base commit: only a failure the base does not have turns the run red, and the others are listed by name as KNOWN. A change that needs a second repository names it in the pull request body, for example `Suite-With: mARScom-contracts@pull/12`. To run one part by hand, see [Pull requests in the harness guide](https://github.com/Alex-Pennington/mARScom-station/blob/main/docs/harness.md#pull-requests).
