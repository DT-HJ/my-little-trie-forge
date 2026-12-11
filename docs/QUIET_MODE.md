# Quiet mode (external controller + startup parameters)

[中文](QUIET_MODE.zh.md) · [README](../README.md)

Quiet mode = running long, non-urgent tasks in the background with lower resource use, yielding resources immediately when the user has other heavy work, and resuming when the load ends.

MLTF itself **does not monitor load and does not manage tasks**. It only provides the ability to "run according to parameters"; an external controller detects whole-machine load and switches parameters. Task progress (which requests completed) is saved by the caller; MLTF keeps no checkpoints.

## Parameters available for limiting resources

These parameters are set at **startup**. The duty percent, the dispatch pause, the request concurrency and the memory limit can additionally be changed at runtime through `/admin/profile` (see "Runtime adjustment" below); changing the others (for example `--max-context` or `--idle-reclaim-percent`) requires restarting the service.

| Parameter | Resource limited | Quiet-mode suggestion |
|---|---|---|
| `--gpu-duty-percent N` | GPU duty cycle (1–100). After each command the engine pauses `command time × (100−N)/N`, at most 250 ms per pause | `20`–`30` |
| `--max-concurrent-requests` | Concurrent requests (1–4) | `1` |
| `--max-context` | Maximum context, which decides KV usage | Shrink to what the task needs |
| `--max-memory` | Engine memory ceiling (cannot go below the weights, about 31 GiB) | As needed |
| `--idle-reclaim-percent` | After 30 idle seconds, free empty KV once host memory use reaches this percent | `30` |

`--gpu-duty-percent` was added for quiet mode: nice/QoS have essentially no effect on Metal compute, so only making the engine pause itself actually slows the GPU down. The pause after each command is `command time × (100−N)/N`, but **a single pause is capped at 250 ms**: measurements showed that when pauses are too long the GPU drops its clocks, the next command's wall time inflates about 9×, and the formula then computes an even longer pause — a vicious cycle (at N=25, 256 tokens took about 4 minutes, only 0.9 tok/s). With the cap, decode command wall time is back to about 95 ms. So the effective duty-cycle floor for the decode phase is about 28% (a 95 ms command paired with a 250 ms pause); below N=28 it does not get slower.

The price of the cap: **the longer a command, the more it is truncated, and the more its actual GPU share exceeds N**. For example at N=25 a 2-second prefill rests only 250 ms, so within that window the effective GPU share is about 89% (2000/2250). The pause rule itself always stays proportional (`wall × (100−N)/N`, capped at 250 ms); making long commands rest exactly proportionally would require chunking prefill while duty < 100, which is out of scope for the current implementation.

## What the controller does (switching means restarting; use `/admin/profile` below if you don't want to restart)

1. The controller periodically reads whole-machine CPU, GPU (`ioreg` AGXAccelerator `Device Utilization %`) and memory pressure (`memory_pressure -Q`).
2. **Entering heavy load**: stop the MLTF service (`mltf service stop` or `launchctl bootout`); the ~30 GiB of weights and the GPU are fully released.
3. **Load below the threshold for N seconds** (with hysteresis to avoid flapping): start the service with quiet parameters, e.g. `mltf serve --gpu-duty-percent 25 --max-concurrent-requests 1 --idle-reclaim-percent 30`, then let clients keep sending the unfinished requests (requests can use `priority: "background"`).
4. Interrupted requests are resent by the client after the restart; completed ones are skipped by the client.
5. When judging, exclude the GPU/CPU usage caused by MLTF itself, otherwise quiet mode treats itself as heavy load. For example, sample only while the service is stopped or between requests, or use process-level CPU usage.

The cost: every switch reloads the model (tens of seconds) and the in-memory prefix cache is lost (configuring `--ssd-root` keeps part of it).

## Runtime adjustment: `/admin/profile`

Change resource usage at any time without restarting or reloading the model. External applications (scripts measuring temperature and memory use) call it directly:

```sh
# Inspect: requested is what you set, applied is what the engine actually uses
curl -s http://127.0.0.1:8000/admin/profile

# Throttle to 30% and drop the request concurrency to 1
curl -s -X POST http://127.0.0.1:8000/admin/profile \
  -d '{"gpu_duty_percent": 30, "max_concurrent_requests": 1}'

# Pause dispatching new commands (running commands finish; requests are not
# cancelled); resume afterwards
curl -s -X POST http://127.0.0.1:8000/admin/profile -d '{"paused": true}'
curl -s -X POST http://127.0.0.1:8000/admin/profile -d '{"paused": false}'

# From the next request on, the memory limit becomes 48G; null or "auto"
# returns to the startup ceiling
curl -s -X POST http://127.0.0.1:8000/admin/profile -d '{"memory_limit": "48G"}'

# Free empty KV memory immediately
curl -s -X POST http://127.0.0.1:8000/admin/profile -d '{"reclaim_now": true}'
```

| Setting | Values | When it applies |
|---|---|---|
| `gpu_duty_percent` | 1–100 | Immediately |
| `paused` | true / false | Immediately; while paused, requests queue as usual and timeouts still run per `--request-timeout` |
| `max_concurrent_requests` | 1–4 | Immediately; running requests are unaffected; requires `--max-concurrent-requests` at startup, otherwise 409 |
| `memory_limit` | bytes, a size like `"48G"`, `null` | **Only when all requests have finished and the engine is idle**; the next request uses the new value; lowering it also evicts cached prefixes beyond the limit |
| `reclaim_now` | `true` | Also runs once after the engine becomes idle |

Constraints:

- `memory_limit` can only be adjusted between "what the weights need at minimum" and the startup `--max-memory`. The startup value is the ceiling (the memory pool is planned around it); raising it above the ceiling is rejected (400) and needs a restart. For maximum flexibility, start with the largest value you can accept.
- With concurrency above 1, "idle" means all requests have finished; while requests keep arriving, `memory_limit` and `reclaim_now` stay queued. `applied.memory_limit_pending_bytes` shows the queued value.
- The lower bound of `memory_limit` is the engine's minimum required memory, i.e. `memory_floor_bytes` in `applied` (fixed runtime + one active state cell + one KV extent, computed by the memory planner). Setting it lower is rejected (400, the response names the minimum); the native side also clamps the applied value to that floor, as a second guard.
- Values changed at runtime are lost after a restart; the startup parameters take over again.
- The interface is HTTP: it needs the key when `--api-key` is set; without it, only localhost access is accepted. All values are validated; invalid values return 400 and change nothing.
- The engine side exchanges settings through a private temporary directory created by the service process (0700 permissions, removed at exit); no new native protocol frames are added.

## Measurements (M3 Max 128 GB, Qwen3.8-27B q8c, context 8K, concurrency 1)

The same request (256 tokens, temperature 0); generation speed is the median of 3 runs:

| `--gpu-duty-percent` | Generation speed | Relative to 100% |
|---:|---:|---:|
| 100 (unthrottled) | 26.0 tok/s | 100% |
| 50 | 15.4 tok/s | 59% |
| 25 (with the 250 ms pause cap) | 8.7 tok/s | 33% |

Note: `ioreg`'s `Device Utilization %` reads 88–99% at all three settings and cannot measure throttling; GPU power and temperature were not measured (they need `powermetrics`, which requires sudo). What is verified is only that "the same task gets slower and the GPU has idle gaps"; no power-saving claim can follow from this.

## Verification

- `python3 -m unittest tests.test_gpu_duty_percent`: argument parsing and pass-through.
- `tests/engine_contract.cpp` (run by `make check`): C++ contract checks for the duty-pause formula, the 250 ms cap, the wake-up injection rules (an elapsed window wakes the loop once immediately) and the idle-reclaim default.
- `python3 -m unittest tests.test_runtime_profile`: the `/admin/profile` controller — validation, the memory-floor (`memory_floor_bytes`) rejection and the applied-file publication.
- Measurements: the same request at `--gpu-duty-percent` 100/50/25 compared for generation speed and GPU utilization; see the PR description.
