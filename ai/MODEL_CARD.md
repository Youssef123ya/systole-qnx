# Systole rhythm classifier - model card

**Version:** `systole-mlp-20261126` - 54 -> 32 -> 16 -> 6 multilayer perceptron, 2390 parameters,
float32, compiled into `aiclassd` as `src/core/model.c`.

## Intended use
Advisory rhythm labelling on the Systole QNX patient-monitor demo. The classifier runs in `aiclassd`
under `SCHED_SPORADIC` (2 ms budget every 20 ms) and can only produce a **low-priority advisory**
("possible atrial fibrillation"). It cannot raise, delay or silence any safety alarm; those come
from the deterministic rule engine in `vitalsd`. **Not a medical device. Not for clinical use.**

## Data
Synthetic ECG from `src/core/ecgmodel.c` (the same C code that runs on QNX), produced by
`tools/gen_dataset`: 400 simulated patients, each in 7 rhythm runs (normal, desaturation,
AFib, VT, bradycardia, tachycardia, motion artifact), 30800 windows of 8 s (+2 s detector
warm-up) taken every 3 s. Patient-level split: 280 train / 60 validation / 60 test
patients, so every test window comes from a patient the model never saw.

Features (54): RR-interval statistics and Poincare descriptors, QRS width/amplitude, P-wave presence
and consistency, T-Q segment activity, band powers and spectral shape, signal-quality measures and
beat-template correlation - see `src/core/features.c`.

## Results (test patients)
Accuracy **100.0 %** (train 100.0 %, validation 100.0 %).

| class | precision | recall | F1 | windows |
|---|---|---|---|---|
| NSR | 1.000 | 1.000 | 1.000 | 1320 |
| AFib | 1.000 | 1.000 | 1.000 | 660 |
| VT | 1.000 | 1.000 | 1.000 | 660 |
| Brady | 1.000 | 1.000 | 1.000 | 660 |
| Tachy | 1.000 | 1.000 | 1.000 | 660 |
| Artifact | 1.000 | 1.000 | 1.000 | 660 |

Confusion matrix:

| true \ predicted | NSR | AFib | VT | Brady | Tachy | Artifact |
|---|---|---|---|---|---|---|
| **NSR** | 1320 | 0 | 0 | 0 | 0 | 0 |
| **AFib** | 0 | 660 | 0 | 0 | 0 | 0 |
| **VT** | 0 | 0 | 660 | 0 | 0 | 0 |
| **Brady** | 0 | 0 | 0 | 660 | 0 | 0 |
| **Tachy** | 0 | 0 | 0 | 0 | 660 | 0 |
| **Artifact** | 0 | 0 | 0 | 0 | 0 | 660 |

## Limitations
- Trained only on synthetic signals; real ECG has morphologies, noise and pathologies the model has never seen.
- One lead, 250 Hz, adult rate ranges; no paediatrics, pacing, bundle-branch blocks or ectopy classes.
- Classifies 8 s windows; rhythm transitions inside a window are ambiguous.
- Asystole, VF and lead-off are intentionally left to the rule engine (no beats to classify).
