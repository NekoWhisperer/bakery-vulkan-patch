# Bakery 1.97 on AMD (Vulkan ray tracing)

This package replaces four files of Bakery:

- `optix.6.0.0.dll` (RTX mode) and `optix.1.dll` (non-RTX mode), the Nvidia libraries that Bakery's lightmappers use to
  reach the GPU. Both replacements are the same DLL, which does the work through Vulkan ray tracing.
- `OIDN2.dll` and `cudart64_91.dll`, which Bakery's OpenImageDenoise2 denoiser uses. Both replacements are the same small
  DLL. It hands the images to an official Open Image Denoise build, which can use AMD GPUs. Two builds are included in
  the folders `oidn-2.4.1` and `oidn-2.5.1`, for older and newer AMD drivers.

No Bakery script is changed.

Requirements: 64-bit Windows, a current graphics driver, and a GPU with hardware ray tracing
(AMD RX 6000 or newer, Intel Arc, Nvidia RTX). It is meant for the RX 6700 XT first.

## Install

1. Import Bakery first, if it is not in the project yet.
2. In Unity, choose **Assets > Import Package > Custom Package** and select
   `BakeryVulkan-AMD-v0.7.0.unitypackage`. Keep every item ticked and click **Import**.
   This overwrites the four Bakery files named above. Your backup is the Bakery package itself.
   (By hand instead: with Unity closed, copy the four DLLs and the two `oidn` folders from the zip into
   `Assets/Editor/x64/Bakery/`, and leave the `.meta` files as they are.)
3. Run **Bakery > Utilities > Detect optimal settings**
   (it can be under **Tools > Bakery**).
4. The result should be:
   - RTX ray-tracing: **yes**
   - Non-RTX ray-tracing: **yes**
   - OptiX 5.1, 6.0 and 7.2 denoisers: no
   - OpenImageDenoise: **yes**
   - OpenImageDenoise2 (CUDA): **yes** (it no longer needs CUDA, but Bakery still shows that name)
5. Click **Set recommended as default**, not OK. OK shows the result without applying it.
   When Bakery asks whether your GPU has RT cores, answer **Yes**.
6. Bake a small scene first.

If Bakery says "This scene has RTX disabled", choose **Always enable**.

## Settings that must stay this way

- **Denoiser: OpenImageDenoise or OpenImageDenoise2**, see below. The OptiX denoisers need an Nvidia card.
- **RTX mode and Terrain optimization: never both on.** Bakery itself does not support that, and the bake stops with
  "Error 1281". Use RTX mode, unless you want Terrain optimization (see below). Both are per scene, and "Set
  recommended as default" does not change them in a scene that already exists: set **Settings mode** to **Advanced**
  and open **Performance**.

## Denoiser

- **OpenImageDenoise2** is meant to run on the AMD GPU (RX 6000 or newer). The driver must bring AMD's HIP runtime:
  `C:\Windows\System32\amdhip64_7.dll` or `amdhip64_6.dll`. If the GPU cannot be used or fails, it continues on the CPU.
  `log.txt` says which one it was: `Denoiser: runs on AMD GPU "..."` or `Denoiser: runs on the CPU "..."`.
- **OpenImageDenoise** is Bakery's own older version (1.2.0). It always runs on the CPU, and this package does not change it.
- To make OpenImageDenoise2 use the CPU, set the environment variable `BAKERYVK_DENOISER` to `cpu`.
- To choose one: the **Denoiser** setting in Bakery's Render Lightmap window. It is stored per scene.
- On a PC with an Nvidia card, the OptiX 7 denoiser stops working with this package, because it needs the original `cudart64_91.dll`.

## Terrain optimization

For scenes with large terrains. Bakery then hands over a height map instead of millions of triangles, so each step
starts much sooner and needs far less video memory. Tracing rays against the terrain itself can be slower, so
compare both ways once for your scene.

- First, if you come from version 0.5.0 or older: run **Bakery > Utilities > Detect optimal settings** again, check that it says
  "Non-RTX ray-tracing: yes", and click **OK**. Without this, Bakery turns RTX mode back on when you click Render, and
  after "Always enable" it does so without asking.
- To use it: **Settings mode: Advanced**, open **Performance**, tick **Terrain optimization**. Bakery turns RTX mode
  off by itself. This also asks to export the scene again, so keep "Export geometry and maps" ticked.
- To go back: tick **RTX mode**. Bakery turns Terrain optimization off by itself.
- Limits of Bakery: painted terrain holes are ignored, and a terrain cannot be part of a Bakery lightmap group.
- Bakery's terrain programs treat slopes as much steeper than they are, which darkens bounced light and moves sample
  points. This package corrects that, so the result matches RTX mode.

## If something goes wrong

- Send `%LOCALAPPDATA%\BakeryVulkan\log.txt` and `Assets/Editor/x64/Bakery/.ftracelog.txt`.
- The first bake compiles shaders for each kind of light, so it starts slower than later ones.
- To force a certain GPU, set the environment variable `BAKERYVK_DEVICE` to part of its name,
  for example `6700`.
- A Bakery update can put the Nvidia file back. Import this package again after an update.

## GPU priority

Bakery's **GPU priority** slider decides how much the bake gives way to the rest of the PC:

| Setting | Length of one piece of GPU work | Pieces given to the GPU at once | Desktop first |
|---|---|---|---|
| Very low | about 8 ms | 1 | yes |
| Low | about 16 ms | 1 | yes |
| High | about 40 ms | 2 | no |
| Very high | about 120 ms | 3 | no |

"Desktop first" only works if the driver supports it. Use **Low** while you work on the PC, and **High** when
you don't. "Very high" can make the PC stutter. "Very low" also cuts lightmaps into 32x32 pixel tiles, which can
make the bake much slower. The setting applies from the next time you click Render.

`log.txt` has one line for each step with its duration, the priority, and the longest piece of GPU work.

## Going back to an earlier version

Close Unity and open it again, then import `BakeryVulkan-AMD-v0.6.0.unitypackage` (or `-v0.5.0`, `-v0.4.0`, `-v0.3.0`, `-v0.2.0`, `-v0.1.0`). It puts the
earlier DLL back in the same place. The log file shows which version ran: "BakeryVulkan 0.7.0", "BakeryVulkan 0.6.0"
and so on. Versions before 0.6.0 only have RTX mode, so turn it on before you go back.
Set the denoiser back to **OpenImageDenoise** first, because versions before 0.7.0 do not support OpenImageDenoise2.

In the git repository, the tags `v0.1.0` to `v0.7.0` are these versions.

## What changed in version 0.7.0

- Bakery's OpenImageDenoise2 denoiser works without an Nvidia card, on an AMD GPU or on the CPU.
- Lightmapping is unchanged.

## What changed in version 0.6.0

- Bakery's non-RTX mode works, and with it Terrain optimization. Ordinary meshes still use the triangle hardware there.
- RTX mode is unchanged.

## What changed in version 0.5.0

- Bakery starts its lightmapper again for every step, and each start prepares the whole scene again. That
  preparation now reserves a few large blocks of video memory instead of three for each part of a mesh, and the GPU
  copies large meshes straight from the memory that Bakery fills. This cuts time in which the GPU waits.
- The log shows the time for starting Vulkan, for the scene, for copying buffers, and for closing.

The GPU still waits while Bakery starts a step, reads and writes its files, and denoises on the CPU.

## What changed in version 0.4.0

- Bakery's GPU priority setting works again. Version 0.3.0 treated every setting like Low.
- If system memory ran out while a shader file was read, the lightmap could be wrong without an error.
  Now the bake stops with an error.

## What changed in version 0.3.0

- GPU work is sent in pieces of about 16 ms instead of 150 ms, starting with small ones, and with low
  priority if the driver allows it. A launch needs one submission where it needed several.
- Meshes are split into ray tracing structures of at most 500000 triangles, which are then compacted.
  Large terrains need less video memory, no longer depend on one very large block of it, and are not
  prepared in one long piece of GPU work.
- Memory bugs are fixed: leaks, use after free and crashes, almost all after a failed call or when memory runs out.
- The log says which call was rejected, and how much memory was wanted and free when it runs out.

## What changed in version 0.2.0

- Vulkan is loaded only from the Windows system folder. A fake `vulkan-1.dll` next to Bakery is ignored.
- Cached shader files carry a checksum. A damaged one is ignored and rebuilt.
- Damaged `.ptx` files give an error. Before, some of them could hang the lightmapper.
- When a shader file is damaged or missing, the bake stops with an error instead of crashing.
- The cache folder works with non-English Windows user names. If there is no private folder, nothing is cached.

What it does not protect against: the DLL is not signed, and anyone who can write to the Bakery folder
can replace the DLL itself. The checksums detect damage, not deliberate tampering.

## Uninstall

Import Bakery's own package again with only `optix.6.0.0.dll`, `optix.1.dll`, `OIDN2.dll` and `cudart64_91.dll` ticked, then delete
`Assets/BakeryVulkan` and the folders `oidn-2.4.1` and `oidn-2.5.1` in `Assets/Editor/x64/Bakery`. You can also delete `%LOCALAPPDATA%\BakeryVulkan`.

## What was tested

Bakery's own unmodified lightmapper was run with this library on a software Vulkan device, because
no AMD card was available. An earlier version was confirmed working by its first user on an RX 6700 XT.
That user
reports that version 0.3.0 stopped the stutter there, and that version 0.5.0 cut a bake with a 34 million triangle terrain from 24 to 17
minutes. No result from a real AMD GPU is known yet for Terrain optimization (version 0.6.0) and for OpenImageDenoise2 (version 0.7.0).

- In RTX mode, version 0.7.0 gives byte-identical files to the earlier versions in 23 test passes (33 files), also when the memory that
  Bakery fills starts with garbage. It also passed with every allocation of the DLL guarded against
  overruns and use after free.
- In non-RTX mode, 22 light and mixing passes match RTX mode. On a test terrain, sun, sky, AO, bounce light and
  sample points match a bake of the same terrain as a mesh.
- OpenImageDenoise2 was run on the CPU only, with both included builds. Color, shadow mask and SH lightmaps come out as with
  Bakery's OpenImageDenoise. A simulated GPU failure continues on the CPU with the same result.
- `tests/native` runs the DLL's code under AddressSanitizer, and makes Vulkan calls and allocations fail one at a time.
- A terrain of 24.5 million triangles bakes with a simulated limit of 2 GB for one block. Version 0.2.0 fails there.

- Bakery's built-in hardware test gives a file identical to the reference that ships with Bakery.
- Sun, sky, point, spot, area (plain and textured), cookie, cubemap and batched lights, bounce light, AO, cutout shadows
  and light filters match an independent ray tracer within noise. Cloud shadows match less strictly.
- Directional, RNM, SH and L2 outputs run without errors, but most of their values were not checked.
- Compositing and the OpenImageDenoise step give correct results.
- Not tested: subsurface scattering, baked LODs, and network baking.

## Third-party licenses

The DLLs contain code from these projects. Their license texts are in `licenses` in the repository, and in
`Assets/BakeryVulkan` in the Unity package.

- glslang 15.1.0, including the Khronos SPIR-V headers
- Vulkan-Headers 1.3.296
- GCC 13.2.0 runtime libraries (libstdc++, libgcc)
- MinGW-w64 11.0.1 runtime and winpthreads

The folders `oidn-2.4.1` and `oidn-2.5.1` hold unchanged files of the official Windows builds of Open Image Denoise
(https://github.com/RenderKit/oidn, Apache License 2.0) and oneTBB. `tools/get_oidn.sh` downloads them again.
