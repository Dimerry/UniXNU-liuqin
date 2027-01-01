# TurnipMetal for `liuqin`

A Metal driver that compiles Metal straight to Adreno instructions, for `liuqin`'s Adreno 730: the user-space half of what `drivers/LiuqinGpu` is in the kernel.

**It has drawn the desktop since start 21** (2026-12-27, `reports/ram-starts.md`) and is in the installer's image. It is loaded with `gpu-turnip=1`, which `scripts/build-mac.sh` adds, from an image that was packed with it (below); otherwise the `m2v` backend of `board.toml` draws.

From [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos), `userland/metal` and `tests/metal`, first at `c5dee36` (0.15.0). Its [docs/METAL.en.md](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/c5dee36/docs/METAL.en.md) explains the design. File names are kept, so a later version can be compared.

**Now at 0.17.0** (`8ba1bacd`), which adds to 0.15.0: OpenGL and OpenCL on the GPU (`backend/windows.cc`, `driver/GLDrawable.mm`; the kernel keeps the windows' surfaces), Metal 4 (`driver/metal4`), indirect command buffers that shaders write, 8 x 8 matrices, more exact functions of math, blurs that stay out of memory and reads no longer marked as non-uniform (Mesa 0022, `eb3a33f6`), and red and blue in their places where a pass does not draw (Mesa 0020).

Left out: Mesa 0024, which lets a job of another hardware ring in between two dispatches. There is one ring here, and it would only make the command processor wait. So are the two rings and the shares of GPU time themselves, see `drivers/LiuqinGpu`.

- `driver/`: Metal's side, on the system's own base classes (`_MTLDevice` and others).
- `backend/`: Adreno's side. Mesa's Turnip as a library, with the patches in `mesa/`.
- `compiler/`: `libAdrenoCompiler.dylib`, which macOS's Metal compiler service loads: AIR, NIR, machine code.
- `shader_abi.h`: what the compiler and the driver agree on. The kernel's calls are in `drivers/LiuqinGpu/core/gpu_abi.h`.
- `tests/`: below.

## What differs from the source

| | OnePlus Pad 2 Pro | here |
|---|---|---|
| Chip | Adreno 830, `0x44050001` | Adreno 730, `0x07030002`; Mesa has its hardware's differences |
| How a frame gets to the panel | The display controller reads the compositor's surface, compressed | The panel shows one place in memory, on its side. A thread in WindowServer (`backend/screen.cc`) takes each frame from the display driver, waits for the job that draws it, and turns it with a compute shader (`turn()` in `backend/builtin_shaders.cc`). A second thread copies the frames of an external display, upright, into one of that display's two buffers (`package/ExternalFrames.h`) |
| Compressed surfaces | The compositor's and the layers of programs | The layers of programs. The compositor's frames are plain rows (`SurfacePixels.h`): the CPU copies a frame when the GPU cannot, and reads those |
| Indirect command buffers of draws | Packets that the third level of command buffers runs | The Adreno 730 has two levels. Its CP firmware (`a730_sqe.fw`, read with Mesa's disassembler) takes a call from the second for the level of draw states, which these draws need. The packets are an entry of the pass's own stream (Mesa 0027), and the registers in `shader_abi.h` are those of this GPU |
| The time when a command buffer ends | After `CP_BARRIER` | After the wait alone, as Turnip does it before the 8xx: the CP of the 730 does not know that packet and stands still at it. The backend's test refuses the packets that this CP refuses |
| Build | Linux, their own toolchain | A Mac with Xcode, `scripts/build-turnip-metal.py` |

The display driver hands frames out with `patches/gopframebuffer/0002`; what the GPU refuses or fails to turn, it copies with the CPU, as before. `package/ShengExternalDisplay.cpp` does the same with an external display's, and waits a quarter of a second for the GPU.

## Build and pack

On a Mac; `scripts/build-turnip-metal.py --help` lists the tools. Mesa and LLVM are fetched the first time, pinned in `build/sources.json`.

```bash
python3 scripts/build-turnip-metal.py WORK
```

`LIUQIN_TURNIP_METAL=WORK/TurnipMetal.bundle` in the environment of `scripts/package.sh` puts the result into the image, in `/Library/GPUBundles` beside the `m2v` plug-in. The kernel names the one macOS loads.

Each kind of pass of the compositor is drawn the way that took less of the GPU's time, straight into memory or in tile memory: `driver/DrawingChoice.h` tries both a few times and now and then again, sooner when the way in use takes another time than it did. Mesa patch 0030 lets the driver ask for one of them.

With `gpu-passes=1` in the boot arguments the driver also measures the compositor (`driver/PassLog.mm`): every half minute WindowServer logs what its passes and compute jobs took, as `Adreno passes: …`, with the slowest command buffer's passes apart, and for the slowest of them what each shader took: the draws of one encoder in 23 are timed one by one. With `gpu-passes=2`, after the first 30 seconds it draws ten seconds as Turnip wants, ten straight into memory and ten in tile memory, in turn, so the desktop is uneven. It ends after forty minutes. Each line also names the large textures its pass reads, their size, pixel format and layout (`rows`, `tiled`, `compressed`, `copied`). Read it with `log show --info --predicate 'eventMessage CONTAINS "Adreno passes"'`.

## Tests

- `scripts/check-metal-driver.py`: waits between encoders, the end of command buffers, events, pipeline variants, the conformance program's own parts.
- `tests/backend/run.py` (`METAL_MESA_SOURCE`, a Mesa checkout, and `OUT`): the backend against a kernel in memory, and the turning shader, whose every pixel is compared in the three frame formats.
- `tests/compiler/check_libraries.py`, on the Mac that built the driver: compiles every function of Metal libraries for the tablet's GPU. Of the 25,570 vertex, fragment and compute functions in macOS 27.3's libraries (`26C5035r`) 21,423 compile, all 33 of SkyLight's among them. The rest want tiles, ray tracing, instructions of newer Apple GPUs, or something the compiler service puts in before. For the libraries of macOS 26.5 the Adreno 830 gives the same answers but for 16 functions that build ray tracing structures. One function (`MIBox_Transpose` of MPSImage) fails Mesa's own check of its registers, on both GPUs.
- `tests/driver_contract.py`, with the shared cache of macOS 27.3 (`26C5035r`) and the linked `TurnipMetal`: every method the system's Metal requires of the driver's objects is there, inherited, or refused by name, with the argument types the system uses, and everything the driver imports exists.
- `tests/compiler`, on Linux with Mesa's software driver: every test passed on 1 January 2027. `test_read_ahead.py` covers `compiler/read_ahead.cpp`, which lets parameters that only some pixels need be read once for a draw.
- `tests/conformance`: run on the tablet in start 29. Of 232 results 227 passed. One failure, a draw that reads what the draw before it wrote, was the missing blocks in the touch keyboard and in web icons; Mesa patch 0029 mends it, and the owner saw both drawn right in start 31. Of four in the SIMD-group operations three are real faults and not mended yet. Not run again since. Of 21 pictures compared with a Mac's, 20 were the same.

## Licences

BSD-2-Clause-Patent (`LICENSE`), except the Mesa patches and the files marked MIT, which have Mesa's licence. Three of the patches name their sources: `0006` from [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) (Leo Zhang), `0007` and `0010` from [Droid-VM/UniXNU](https://github.com/Droid-VM/UniXNU) (HuJK), and `0007` also from [Thxsry/unixnu-elden](https://github.com/Thxsry/unixnu-elden). The compiler contains the bitcode reader of LLVM 21.1.8 (Apache-2.0 WITH LLVM-exception), unchanged.
