# Systole: a real-time patient monitor on QNX 8.0

Systole is a bedside patient monitor built as a set of small QNX processes. A virtual ECG/SpO₂ sensor driver,
a hard real-time safety loop, an on-device AI classifier, a supervisor and a web "central station" all run on
**QNX 8.0**. It is built with the QNX SDP 8.0 toolchain and runs on an x86_64 QEMU target.

The point of the project is one claim, which you can test from the dashboard: **when the machine is
overloaded, misbehaving software crashes, or the AI runs away, the life-critical alarms still fire on time.**
Systole runs the *same* detection code twice: once as `vitalsd` (SCHED_FIFO 60) and once as `shadowd`
(normal priority). Then it breaks the machine on purpose.

> Category: **Robotics & Medical**. Synthetic patient, for demonstration only: **not a medical device**.

**Demo video (2:41):** [youtu.be/VM0V7WJkpkU](https://youtu.be/VM0V7WJkpkU). Every shot is the live system on the
QNX 8.0 target: the CPU storm, killing and freezing the safety loop, the AI runaway and a sensor fault.

![Systole dashboard](docs/dashboard.png)

## What it shows

| Fault you inject | What happens (measured on the QEMU target) |
|---|---|
| **CPU storm**: 4 threads spin on every core at priority 15 for 15 s, then the patient goes into ventricular tachycardia | `vitalsd` raises the VT alarm **4.5–4.8 s** after the rhythm change (2 s of that is the rule's onset delay). `shadowd`, running the identical code at normal priority, is starved for the whole storm (**longest gap 15.0 s**) and raises the same alarm **11.9–18.0 s** late, only after the storm ends. The safety loop's longest gap stays **13.5 ms**, with 0 samples lost. |
| **kill -9 the safety loop** | `supervisord`'s reaper turns the death into a pulse and respawns it: **back in 13.4 ms**. |
| **Freeze the safety loop** (SIGSTOP) | The 10 ms heartbeat watchdog notices after **65 ms**, kills it and respawns it: **back in 14.1 ms**. |
| **Kill the sensor driver** | Respawned in **27 ms**; sample indexes stay continuous, and readers reconnect to `/dev/ecg0` by themselves. |
| **Sensor fault** (no samples for 3 s) | Technical alarm "ECG sensor not responding" in **~100 ms**; it clears when data returns. |
| **AI runaway**: the classifier spins on every core | QNX `SCHED_SPORADIC` caps it at 2 ms of CPU per 20 ms at priority 55, then demotes it to priority 5. The safety loop's data wait stays at p99 **3.6 ms**, with 0 samples lost. |

All numbers come from `deploy/fault_test.sh` and the dashboard, on a QNX 8.0 VM (QEMU/KVM, 4 vCPUs) running
inside WSL2 on an Intel i5-12400F desktop. Nested virtualisation adds 2–3 ms of timer jitter; real hardware is tighter.

## Architecture

```mermaid
flowchart LR
  subgraph QNX["QNX 8.0 target"]
    ECG["ecgsimd<br/>virtual sensor driver<br/>resmgr /dev/ecg0<br/>250 Hz clock, FIFO 62"]
    V["vitalsd<br/>safety loop, FIFO 60<br/>10 ms timer pulse<br/>QRS + rules + /dev/vitals"]
    S["shadowd<br/>same binary,<br/>normal priority 10"]
    AI["aiclassd<br/>54-feature MLP<br/>SCHED_SPORADIC 55/5<br/>2 ms per 20 ms"]
    SUP["supervisord, FIFO 63<br/>spawn + reaper + watchdog<br/>name_attach systole_ctl"]
    GW["gatewayd, RR 40<br/>HTTP + SSE 25 fps"]
    B[("shared board<br/>POSIX shm + seqlocks")]
    ECG -- "read() = MsgSend" --> V
    ECG -- "read() = MsgSend" --> S
    ECG -- waveform ring --> B
    V --> B
    S --> B
    AI --> B
    B --> GW
    GW -- "MsgSend: commands" --> SUP
    SUP -- "posix_spawn / SIGKILL" --> ECG
    SUP -. heartbeats .- B
  end
  Browser["Browser dashboard"] <-- "HTTP / Server-Sent Events" --> GW
```

* **ecgsimd** is a QNX resource manager at `/dev/ecg0`. A `SCHED_FIFO 62` thread, woken every 4 ms by a timer
  pulse, generates the synthetic patient (ECG lead II, pleth, SpO₂) and appends each sample to a shared ring.
  Each `open()` gets its own cursor. `read()` returns a binary frame with every sample since the last read
  (scatter-gather `MsgReplyv`) and reports samples the reader lost. `write()` takes text commands:
  `echo "scenario afib" > /dev/ecg0`.
* **vitalsd** is the safety loop: `SCHED_FIFO 60`, memory locked, woken every 10 ms. It runs a streaming
  Pan-Tompkins QRS detector, vital-sign tracking, a VF detector and a deterministic alarm engine, and publishes
  with a seqlock. `cat /dev/vitals` prints its live status. Started as `shadowd`, the same binary runs at
  normal priority for the comparison.
* **aiclassd** classifies the last 8 s of ECG into 6 rhythms (NSR, AFib, VT, bradycardia, tachycardia,
  artifact) with a 2,390-parameter MLP. It only feeds a **low-priority advisory**. It cannot raise, delay or
  silence a safety alarm. It abstains when there are no beats, the lead is off, or the window spans a sensor
  restart.
* **supervisord** creates the board, spawns everything with `posix_spawn` at its scheduling class and
  restarts crashes. Its reaper thread turns `waitpid()` into pulses, and a 10 ms heartbeat watchdog kills
  frozen processes. It also serves the control channel `systole_ctl` (`name_attach` + `MsgReceive`).
* **gatewayd** is an HTTP/1.1 + Server-Sent Events server written for QNX. It serves the embedded dashboard and
  streams one JSON frame every 40 ms. It only reads the board, so a slow browser can never delay an alarm.
* **Tools:** `systolectl` (commands, `watch`, `events`), `systole-top` (a console dashboard on the target),
  and `loadgen` (the CPU storm, which always stops by itself after at most 20 s).

### Scheduling map

| Priority | Thread | Policy |
|---:|---|---|
| 63 | supervisord (reaper, watchdog, control channel) | FIFO |
| 62 | ecgsimd sample clock (250 Hz) | FIFO |
| 60 | vitalsd safety loop (10 ms) | FIFO |
| 55 → 5 | aiclassd (2 ms budget / 20 ms, then demoted) | SPORADIC |
| 40 | gatewayd dashboard server | RR |
| 25 | systole-top | FIFO |
| 21 | QNX io-sock network stack (system) | |
| 15 | loadgen CPU storm | FIFO |
| 10 | shadowd: the same safety code without real-time priority | OTHER |

## Evidence of QNX use

| QNX technology | Where | Why |
|---|---|---|
| Resource manager framework (`resmgr_attach`, `iofunc_*`, custom OCB, `MsgReplyv`) | `src/ecgsimd/main.c` (`io_read`, `io_write`), `src/vitalsd/main.c` (`/dev/vitals`) | The sensor is a real driver with a POSIX file interface. |
| Native message passing (`name_attach`, `name_open`, `MsgSend`, `MsgReceive`, `MsgReply`, `MsgError`) | `src/supervisord/main.c`, `src/qnx/ctl.c` | Control channel. The server runs at the client's priority (priority inheritance). |
| Pulses and timers (`ChannelCreate(_NTO_CHF_PRIVATE)`, `SIGEV_PULSE_INIT`, `timer_create`, `MsgReceivePulse`, `MsgSendPulse`) | `src/qnx/rt.c` (`rt_timer_start`), `src/supervisord/main.c` (reaper, watchdog) | Every periodic activity is pulse-driven. A process death becomes a pulse. |
| Real-time scheduling (`SCHED_FIFO`, `SCHED_RR`) | `src/qnx/rt.c`, every daemon | Deterministic sampling and alarm loop. |
| Sporadic server (`SCHED_SPORADIC`, `sched_ss_*`) | `src/qnx/rt.c` (`rt_set_sporadic`), `src/aiclassd/main.c` | Budget-limited AI that cannot starve anything that matters. |
| Spawning with scheduling attributes (`posix_spawn`, `POSIX_SPAWN_SETSCHEDULER`) | `src/supervisord/main.c` (`spawn_comp`) | Each component starts in its scheduling class. |
| `procmgr_daemon`, `_syspage_ptr`, `mlockall` | `src/supervisord/main.c`, `src/qnx/rt.c` | Daemonising, CPU discovery, no page faults in RT loops. |
| System logger (`slog2_register`, `slog2c`) | `src/qnx/log.c` | `slog2info -b systole` on the target. |
| POSIX shared memory + seqlocks | `src/qnx/board.c`, `include/systole/common.h` | Single-writer sections that readers can never block. |
| QNX toolchain (`qcc -V12.2.0,gcc_ntox86_64`), `mkqnximage`, QEMU target | `Makefile`, `deploy/qemu/vm.sh` | Build and run on QNX 8.0. |

On the target, `pidin` shows the scheduling classes directly (`62f`, `60f`, `55s`, `10o` ...).

## Signal processing and AI

* **Patient model** (`src/core/ecgmodel.c`): each beat is built from Gaussian P-Q-R-S-T waves, with baseline
  wander, muscle noise and mains hum. There are 10 scenarios: normal, AFib (irregular RR, f-waves, no P),
  VT (fast, wide), VF (chaotic), brady, tachy, asystole, desaturation, motion artifact and lead-off, plus a
  pleth pulse and SpO₂. Seeded, so the same patient appears on Linux and on QNX.
* **QRS detector** (`src/core/qrs.c`): streaming Pan-Tompkins at 250 Hz, with peak confirmation over ±100 ms,
  T-wave rejection and search-back. On 20 synthetic patients per rhythm: sensitivity 99.2–99.8 %, positive
  predictivity 100 %, and QRS width of 35–49 ms for narrow complexes versus 93 ms for ventricular ones.
* **Alarm engine** (`src/core/alarms.c`): priorities and onset delays follow the spirit of IEC 60601-1-8/2-27.
  In tests, every alarm type fires for 10 of 10 patients: asystole ≤ 4.0 s, VT ≤ 5.5 s, VF ≤ 10.1 s,
  lead-off 1.0 s. A minute of normal rhythm × 10 patients produces no false alarms.
* **AI** (`ai/train.py`, `src/core/features.c`, `src/core/mlp.c`): 54 features cover RR statistics, Poincaré
  descriptors, QRS morphology, P-wave consistency, T-Q activity, band powers, spectral shape and signal
  quality. The MLP is 54 → 32 → 16 → 6. It is trained with numpy on 30,800 windows from 400 simulated
  patients, split by patient (280/60/60). The training data comes from **the same C code that runs on QNX**
  (`tools/gen_dataset`), so there is no train/serve skew. Test accuracy on unseen synthetic patients is
  100 %; synthetic rhythms are easy, real ECG is not. See [ai/MODEL_CARD.md](ai/MODEL_CARD.md).

## Build and run

Tested with **QNX SDP 8.0** (qcc 12.2.0, `gcc_ntox86_64`), target **QEMU x86_64** created by `mkqnximage`,
on an **Ubuntu 24.04** host (WSL2 on Windows 11 works).

1. **Get QNX SDP 8.0.** Use the free non-commercial license at <https://www.qnx.com/products/everywhere/>,
   then install the SDP into `~/qnx800` with QNX Software Center.
2. **Install host tools:**
   ```bash
   sudo apt install build-essential python3-numpy qemu-system-x86 qemu-utils bridge-utils net-tools dnsmasq-base socat
   ```
3. **Test the portable core on Linux:**
   ```bash
   make test            # 56 checks: detector, alarms, features, model
   make model           # optional: regenerate the dataset and retrain the AI
   ```
4. **Cross-compile for QNX:**
   ```bash
   source ~/qnx800/qnxsdp-env.sh
   make qnx             # build/qnx-x86_64/bin/{ecgsimd,vitalsd,aiclassd,supervisord,gatewayd,...}
   ```
5. **Create and boot the QNX 8.0 VM** (as root, for the bridge/TAP/DHCP):
   ```bash
   sudo deploy/qemu/vm.sh build
   sudo deploy/qemu/vm.sh start        # prints the VM's IP, e.g. 172.31.1.78
   ```
6. **Deploy and start Systole** on the target:
   ```bash
   make deploy TARGET=root@172.31.1.78
   ```
7. **Open the dashboard** at `http://172.31.1.78:8080`. From Windows with WSL2, forward the port first:
   `socat TCP-LISTEN:8080,fork,reuseaddr TCP:172.31.1.78:8080`, then open `http://localhost:8080`.

On the target:

```sh
cat /dev/vitals                      # live status straight from the safety loop
echo "scenario vtach" > /dev/ecg0    # talk to the sensor driver directly
systolectl status | events 20 | watch
systolectl load on 15                # CPU storm (stops by itself)
systolectl kill vitalsd              # or: freeze vitalsd, sensor fault 3000, ai runaway on
systole-top                          # console dashboard
on -p 25 /data/systole/bin/fault_test.sh   # the scripted fault run behind the numbers above
/data/systole/bin/test_core          # the 56 unit tests, on QNX
```

## Repository layout

```
include/systole/   shared headers (board, protocol, RT helpers, signal processing)
src/core/          portable C: patient model, QRS detector, vitals, alarms, features, MLP, model weights
src/qnx/           QNX layer: shared board, pulse timers + scheduling, slog2, control-channel client
src/<daemon>/      ecgsimd, vitalsd, aiclassd, supervisord, gatewayd, loadgen, systolectl, systole-top
web/               dashboard (embedded into gatewayd by tools/embed_web.py)
ai/                training script, model card, metrics
tools/             dataset generator, waveform dump, web embedder
tests/             unit and scenario tests (run on Linux and on QNX)
deploy/            deploy script, target start script, fault-injection run, QEMU VM helper
```

## Limitations

* The patient is synthetic. The detector, alarms and AI have never seen real ECG.
* Timing numbers come from a VM inside WSL2 (nested virtualisation). The architecture, not those absolute
  numbers, is the point.
* This is a demonstration, **not a medical device**, and not for clinical use.

## License

MIT, see [LICENSE](LICENSE). Built for the QNX Global Hackathon (November–December 2026); all code was written
during the submission period.
