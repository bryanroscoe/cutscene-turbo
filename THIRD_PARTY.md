# Third-Party Libraries (Pinned & Permissive)

1. **MinHook** (`third_party/minhook/`)
   - License: BSD-2-Clause
   - Author: Tsuda Kageyu (v1.3.3 era; includes HDE32/HDE64)
   - Source: vendored from `DarRahman/Final-Fantasy-Resonance-Turbo@445fa66466d04d665867b357900d8603a62efee7`

2. **Sonic** (`third_party/sonic/`)
   - License: Apache-2.0
   - Repository: https://github.com/waywardgeek/sonic
   - Pinned commit: `b93885dcb70aae50c6f76b0fe4e0868f029a077e`

3. **Signalsmith Stretch** (`third_party/signalsmith-stretch/signalsmith-stretch.h`)
   - License: MIT
   - Repository: https://github.com/Signalsmith-Audio/signalsmith-stretch
   - Pinned commit: `88061fd4eda56a2353c5d65c74aa3f4ccf76f9da`

4. **Signalsmith Linear** (`third_party/signalsmith-stretch/signalsmith-linear/`)
   - License: MIT
   - Repository: https://github.com/Signalsmith-Audio/linear
   - Pinned commit: `7bb1c8f36794d6980080ce817c91f8da8fe56a66`

5. **Bungee** (`third_party/bungee/`)
   - License: MPL-2.0 (weak file-level copyleft; see `third_party/bungee/LICENSE`)
   - Repository: https://github.com/bungee-audio-stretch/bungee
   - Pinned commit: `f52feafedd8e7423982daba1a9a48f7ddfd76f85`
   - Local change: `src/Stretcher.cpp` handles channels that cancel each other in `analyseGrain`

6. **PFFFT** (`third_party/bungee/pffft/`)
   - License: BSD-like / FFTPACKv5 (see license header in `third_party/bungee/pffft/pffft.h`)
   - Repository: https://github.com/bungee-audio-stretch/pffft
   - Pinned commit: `02fe7715a5bf8bfd914681c53429600f94e0f536`

7. **Eigen (`Eigen/Core` subset)** (`third_party/bungee/eigen/`)
   - License: MPL-2.0 (see `third_party/bungee/eigen/COPYING.MPL2`)
   - Repository: https://github.com/eigenteam/eigen-git-mirror
   - Pinned commit: `c29c800126982c561e8d0b9255dc65474cd98de3`
