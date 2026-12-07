# RUST

Il plugin della ruggine di INFEED, terzo del bundle con FORGE KICK e BOUNCE. Una manopola sola, **Rust**, fa passare il kick per tre stadi che si sommano. VST3 e AU per macOS (Apple Silicon e Intel).

| Stadio | Dove | Cosa fa |
|---|---|---|
| Ossidazione | 0 → ~35% | Il metallo si opacizza: alte che si spengono, saturazione calda e asimmetrica, una lamiera accordata sulla Key che vibra sotto il colpo |
| Corrosione | ~30 → ~70% | La superficie si bucherella: micro-buchi nella forma d'onda, distorsione ruvida (metà morbida, metà dura), grana che segue il segnale e respira col colpo |
| Sgretolamento | ~60 → 100% | Il ferro si sbriciola: dopo il punch la coda si spezza in frammenti (buchi, pezzi che si ripetono, pezzi che calano) e un bitcrush che cambia a ogni colpo |

Oltre ai tre stadi, la catena ha quattro moduli in più da accendere e spegnere. La manopola Rust fa da macro su tutti i moduli accesi, e ognuno ha la sua quantità:

| Modulo | Zona della manopola | Cosa fa |
|---|---|---|
| Hollow | 5 → 60% | Tubo arrugginito: risonatore a pettine accordato sulla Key (un'ottava sopra) |
| Fold | 15 → 80% | Lamiera piegata: wavefolder a seno con anti-aliasing, armoniche metalliche |
| Bite | 35 → 100% | Raddrizzatore: aggiunge l'ottava sopra e morde |
| Rattle | 25 → 90% | Bullone allentato: un ronzio che compare solo sui picchi del colpo |

Ordine in catena: Ossidazione → Hollow → Fold → Bite → Corrosione → Rattle → Sgretolamento, più la lamiera dell'Ossidazione in parallelo.

- **Sub Lock** (Off, 60, 90, 120 Hz; di default 90 Hz): crossover Linkwitz-Riley 24 dB/ott. La ruggine lavora solo sopra, il sub torna intatto e mono anche a Rust 100%.
- **Ogni colpo arrugginisce in modo diverso** (drive, polarizzazione, densità dei buchi, bitcrush e frammenti cambiano a ogni kick).
- **Il punch regge**: i primi ~22 ms di ogni colpo non si sbriciolano mai.
- **Volume stabile**: mentre giri Rust il livello resta quello del kick pulito, e i picchi non superano quelli dell'originale.
- **Latenza zero**. Con Rust a 0 (o tutti i moduli spenti) l'uscita è identica all'ingresso, bit per bit.

## Controlli

| Controllo | Cosa fa |
|---|---|
| Rust | La ruggine, dai tre stadi in su |
| Age | Fa arrugginire il kick da solo lungo la durata scelta, sempre di più, poi ricomincia (a trasporto attivo) |
| Age Length | 4, 8, 16, 32, 64 battute |
| Key | Nota della lamiera (Ossidazione) e del tubo (Hollow) |
| Sub Lock | Sotto questa frequenza il kick resta pulito, in fase e mono |
| Moduli (7) | Acceso/spento e quantità per ognuno |
| Mix | Pulito / arrugginito (40-60% = ruggine in parallelo) |
| Output | Volume d'uscita |

Preset: INFEED Rust, Light Oxide, Corroded, Crumbling, Full Chain, Hollow Pipe, Folded Steel, Rattle & Bite, Rust Build 16, Rust Build 32, Parallel Rust, Full Range (senza Sub Lock), Clean.

## Test

```
clang++ -std=c++17 -O2 -o /tmp/et tests/engine_test.cpp && /tmp/et /tmp/rust
cmake -B build -DRUST_TESTS=ON && cmake --build build --target RustPluginTest
```

GitHub Actions esegue i test e compila a ogni push su `main`; gli zip finiscono nel ramo `bin`.

Basato su JUCE (licenza AGPLv3 per uso non commerciale/open source).
