# Bakery 1.97 on AMD (Vulkan ray tracing)

This package replaces one file of Bakery: `optix.6.0.0.dll`, the Nvidia library that Bakery's
lightmapper uses to reach the GPU. The replacement does the same work through Vulkan ray tracing.
No Bakery script is changed.

Requirements: 64-bit Windows, a current graphics driver, and a GPU with hardware ray tracing
(AMD RX 6000 or newer, Intel Arc, Nvidia RTX). It is meant for the RX 6700 XT first.

## Install

1. Import Bakery first, if it is not in the project yet.
2. In Unity, choose **Assets > Import Package > Custom Package** and select
   `BakeryVulkan-AMD-v0.5.0.unitypackage`. Keep every item ticked and click **Import**.
   This overwrites Bakery's `optix.6.0.0.dll`. Your backup is the Bakery package itself.
   (By hand instead: with Unity closed, copy the DLL from the zip into
   `Assets/Editor/x64/Bakery/`, and leave the `.meta` file as it is.)
3. Run **Bakery > Utilities > Detect optimal settings**
   (it can be under **Tools > Bakery**).
4. The result should be:
   - RTX ray-tracing: **yes**
   - Non-RTX ray-tracing: no
   - OptiX 5.1, 6.0 and 7.2 denoisers: no
   - OpenImageDenoise: **yes**
   - OpenImageDenoise2 (CUDA): no
5. Click **Set recommended as default**, not OK. OK shows the result without applying it.
6. Bake a small scene first.

If Bakery says "This scene has RTX disabled", choose **Always enable**.

## Settings that must stay this way

- **RTX mode: on.** The non-RTX mode uses a different Nvidia library, which is not replaced.
- **Denoiser: OpenImageDenoise.** It runs on the CPU. The OptiX denoisers and
  OpenImageDenoise2 (CUDA) need an Nvidia card.
- **Terrain optimization: off.** Bakery itself does not support it in RTX mode, and the bake stops with
  "Error 1281". "Set recommended as default" does not turn it off in a scene that already exists:
  set **Settings mode** to **Advanced**, open **Performance**, untick **Terrain optimization**, and
  repeat this for each scene with a terrain.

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

Close Unity and open it again, then import `BakeryVulkan-AMD-v0.4.0.unitypackage` (or `-v0.3.0`, `-v0.2.0`, `-v0.1.0`). It puts the
earlier DLL back in the same place. The log file shows which version ran: "BakeryVulkan 0.5.0", "BakeryVulkan 0.4.0"
and so on.

In the git repository, the tags `v0.1.0` to `v0.5.0` are these versions.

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

Import Bakery's own package again with only `optix.6.0.0.dll` ticked, then delete
`Assets/BakeryVulkan`. You can also delete `%LOCALAPPDATA%\BakeryVulkan`.

## What was tested

Bakery's own unmodified lightmapper was run with this library on a software Vulkan device, because
no AMD card was available. An earlier version was confirmed working by its first user on an RX 6700 XT.
That user
reports that version 0.3.0 stopped the stutter there, and version 0.4.0 ran there without errors. Version 0.5.0 has not run on a
real AMD GPU yet, so the time it saves is not measured.

- Version 0.5.0 gives byte-identical files to the earlier versions in 23 test passes (33 files), also when the memory that
  Bakery fills starts with garbage. It also passed with every allocation of the DLL guarded against
  overruns and use after free.
- `tests/native` runs the DLL's code under AddressSanitizer, and makes Vulkan calls and allocations fail one at a time.
- A terrain of 24.5 million triangles bakes with a simulated limit of 2 GB for one block. Version 0.2.0 fails there.

- Bakery's built-in hardware test gives a file identical to the reference that ships with Bakery.
- Sun, sky, point, spot, area (plain and textured), cookie, cubemap and batched lights, bounce light, AO, cutout shadows
  and light filters match an independent ray tracer within noise. Cloud shadows match less strictly.
- Directional, RNM, SH and L2 outputs run without errors, but most of their values were not checked.
- Compositing and the OpenImageDenoise step give correct results.
- Not tested: subsurface scattering, baked LODs, and network baking.

## Third-party licenses

The DLL contains code from these projects. Their license texts are in `licenses` in the repository, and in
`Assets/BakeryVulkan` in the Unity package.

- glslang 15.1.0, including the Khronos SPIR-V headers
- Vulkan-Headers 1.3.296
- GCC 13.2.0 runtime libraries (libstdc++, libgcc)
- MinGW-w64 11.0.1 runtime and winpthreads
