# Bakery 1.97 on AMD (Vulkan ray tracing)

This package replaces one file of Bakery: `optix.6.0.0.dll`, the Nvidia library that Bakery's
lightmapper uses to reach the GPU. The replacement does the same work through Vulkan ray tracing.
No Bakery script is changed.

Requirements: 64-bit Windows, a current graphics driver, and a GPU with hardware ray tracing
(AMD RX 6000 or newer, Intel Arc, Nvidia RTX). It is meant for the RX 6700 XT first.

## Install

1. Import Bakery first, if it is not in the project yet.
2. In Unity, choose **Assets > Import Package > Custom Package** and select
   `BakeryVulkan-AMD-v0.2.0.unitypackage`. Keep every item ticked and click **Import**.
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
- **Terrain optimization: off.** Bakery itself does not support it in RTX mode.

## If something goes wrong

- Send `%LOCALAPPDATA%\BakeryVulkan\log.txt` and `Assets/Editor/x64/Bakery/.ftracelog.txt`.
- The first bake compiles shaders for each kind of light, so it starts slower than later ones.
- To force a certain GPU, set the environment variable `BAKERYVK_DEVICE` to part of its name,
  for example `6700`.
- A Bakery update can put the Nvidia file back. Import this package again after an update.

## Going back to the previous version

Import `BakeryVulkan-AMD-v0.1.0.unitypackage` again. It puts the previous DLL back in the same place.
Restart Unity afterwards. The log file shows which version ran: "BakeryVulkan 0.2.0" or "BakeryVulkan 0.1.0".

In the git repository, tag `v0.1.0` is the previous version and `v0.2.0` is this one.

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
no AMD card was available. The previous version was confirmed working by its first user. Version 0.2.0 has
not run on a real AMD GPU or inside Unity yet.

- Version 0.2.0 gives byte-identical files to the previous version in 23 test passes (33 files).

- Bakery's built-in hardware test gives a file identical to the reference that ships with Bakery.
- Sun, sky, point, spot, area (plain and textured), cookie, cubemap and batched lights, bounce light, AO, cutout shadows
  and light filters match an independent ray tracer within noise. Cloud shadows match less strictly.
- Directional, RNM, SH and L2 outputs run without errors, but most of their values were not checked.
- Compositing and the OpenImageDenoise step give correct results.
- Not tested: subsurface scattering, baked LODs, and network baking.
