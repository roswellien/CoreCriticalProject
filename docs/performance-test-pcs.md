# Performance test PCs

The two PCs used to measure performance, and how to name them in release notes and
announcements. A frame rate means little without the hardware and settings behind it.

## Hardware

Read from Windows and the graphics drivers on January 1, 2027.

| | AMD test PC | NVIDIA test PC |
| --- | --- | --- |
| Processor | AMD Ryzen 7 9700X (8 cores, 16 threads) | Intel Core i5-14600K (14 cores, 20 threads) |
| Graphics card | AMD Radeon RX 9070, 16 GB | NVIDIA GeForce RTX 5070, 12 GB |
| Graphics driver | AMD Software 26.12.1 | 610.88 |
| Memory | 32 GB DDR5-6000 | 32 GB DDR5-6000 |
| Drive type | NVMe SSD | NVMe SSD |
| Windows | 11 Pro, 10.0.26300 | 11 Pro, 10.0.26300 |
| Power plan | High performance | High performance |
| Screen | 3440×1440, 144 Hz | 2560×1080, 75 Hz |

The two screens have different sizes, so the same mission draws fewer pixels on the
NVIDIA PC. **Don't compare one PC's frame rate with the other's.** Compare an old and a
new build on the same PC.

If a part or driver changes, update this table in the same pull request as the first
figures measured with it. Check the live values first; drivers update themselves.

## Settings to state with every figure

- **Resolution:** the size the mission is drawn at, from the `Mission target swap` line in
  `mw3.log`, not the screen's size. Its `extent` is the size before anti-aliasing and can
  be slightly smaller than the screen: 2560×1072 on the 2560×1080 one.
- **Anti-aliasing:** off, FXAA, 2x SSAA or 4x SSAA. FXAA is one setting without levels. 2x
  SSAA draws twice as many pixels, by doubling the width; 4x also doubles the height.
- **Texture filtering:** normally 16x, the highest.
- **Frame limit:** VSync off, or the figure measures the screen instead of the game.
- **Workload:** the mission, and how many runs each build had.

## Wording for release notes

Put this under the `### Performance` heading. Replace every X with a measured value, and
leave out a PC that wasn't measured:

```text
### Performance

- **AMD PC:** X to X fps in campaign mission X-X (version X to X).
- **NVIDIA PC:** X to X fps in the same mission.
- **Test PCs:** AMD is a Ryzen 7 9700X with a Radeon RX 9070 at 3440×1440. NVIDIA is a Core i5-14600K with a GeForce RTX 5070 at 2560×1080. Both have 32 GB of memory and used FXAA and 16x texture filtering.
```

Change the settings in the last bullet to the ones used. Say so if a gain shows up only
with some settings, for example only with anti-aliasing off, and don't round a result up.

The Discord announcement repeats these bullets. It leaves out bullets that don't fit, so
put the test PC bullet before any less important ones.
