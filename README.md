# Bakery on AMD (Vulkan ray tracing)

Idea, direction and testing by NekoWhisperer. Code by Claude (Anthropic's AI).

This is an unofficial project. It is not made, endorsed or supported by the developer of Bakery, NVIDIA, AMD or Intel.
Some files have the same names as NVIDIA's because Bakery loads them by name. They are independent replacements and
contain no NVIDIA code. All product names belong to their owners.

You need your own copy of Bakery. This repository and its packages contain no files of Bakery or Nvidia.

Made for Bakery 1.97 to 1.987.1. This package replaces four files of Bakery and adds a fifth one:

- `optix.6.0.0.dll` (RTX mode) and `optix.1.dll` (non-RTX mode), the Nvidia libraries that Bakery's lightmappers use to
  reach the GPU. Both replacements are the same DLL, which does the work through Vulkan ray tracing.
- `OIDN2.dll` and `cudart64_91.dll`, which Bakery's OpenImageDenoise2 denoiser uses. Both replacements are the same small
  DLL. It hands the images to an official Open Image Denoise build, which can use AMD GPUs. Two builds are included in
  the folders `oidn-2.4.1` and `oidn-2.5.1`, for older and newer AMD drivers. They stay in `Assets/BakeryVulkan/Files`.
- `nvcuda.dll`, the same small DLL once more. The denoisers of Bakery 1.98 and newer do not start without this file,
  which normally comes with Nvidia's driver. Bakery then says that your CPU does not support OpenImageDenoise.

A window in the Bakery menu switches between these files and the original ones. No Bakery script is changed.

Requirements: 64-bit Windows, a current graphics driver, and a GPU with hardware ray tracing
(AMD RX 6000 or newer, Intel Arc, Nvidia RTX). It is meant for the RX 6700 XT first.

## What does not work

On AMD and Intel cards:

- **Caustics** and **Trace instances** need OptiX 9, which comes only with Nvidia's driver.
- **OptiX 9 ray tracing:** "Detect optimal settings" says **no**. Bakery uses its OptiX 6 lightmapper instead, which runs through Vulkan.
- **The OptiX denoisers.** Use OpenImageDenoise or OpenImageDenoise2.

Not at all:

- Cards without ray tracing hardware, such as the RX 5000 series.
- Anything other than 64-bit Windows.

On a PC with an Nvidia card, while these files are in use:

- The OptiX denoisers need the original files.
- OpenImageDenoise2 runs on the CPU with Bakery 1.98 or newer.

Limits of Bakery itself:

- Terrain optimization ignores painted terrain holes, and a terrain cannot be part of a Bakery lightmap group.
- RTX mode and Terrain optimization cannot both be on.

Not tested yet, so it may or may not work:

- Intel Arc and Nvidia RTX cards.
- Subsurface scattering, baked LODs and network baking.
- Directional, RNM, SH and L2 lightmaps bake without errors, but most of their values were not checked.
- On a real AMD card: Terrain optimization, the speed test of the cards, and Bakery Real-Time Preview.

## Install

1. Import Bakery first, if it is not in the project yet.
2. In Unity, choose **Assets > Import Package > Custom Package** and select
   `BakeryVulkan-<version>.unitypackage`. Keep every item ticked and click **Import**.
   When Unity asks whether to use BakeryVulkan, click **Use BakeryVulkan**. If you had an older version, it asks whether
   to replace it: click **Use version** with the new number.
   The original files are saved first, in `Assets/BakeryVulkan/Originals~`. Unity ignores that folder.
   (By hand instead: with Unity closed, copy the folder `Assets` from the zip over the one in your project. Back up the
   four original DLLs first, and leave the `.meta` files as they are. Delete `nvcuda.dll` if you put the originals back.)
3. Run **Bakery > Utilities > Detect optimal settings**
   (it can be under **Tools > Bakery**).
4. The result should be:
   - RTX ray-tracing: **yes** (Bakery 1.98 and newer list this as OptiX 6.0. OptiX 9.0 is **no**, see below.)
   - Non-RTX ray-tracing: **yes**
   - OptiX 5.1, 6.0 and 7.2 denoisers: no
   - OpenImageDenoise: **yes**
   - OpenImageDenoise2 (CUDA): **yes** (it no longer needs CUDA, but Bakery still shows that name)
5. Click **Set recommended as default**, not OK. OK shows the result without applying it.
   Then run this detection again after each update of Bakery, because it stores the results.
   When Bakery asks whether your GPU has RT cores, answer **Yes**.
6. Bake a small scene first.

If Bakery says "This scene has RTX disabled", choose **Always enable**.

## The settings window

**Bakery > Vulkan settings** (it can be under **Tools > Bakery**). It is locked while Bakery is baking. A change counts from the next bake on.

- **Files in use:** BakeryVulkan, or the original files, which need an Nvidia card. All files change together, or none
  if something goes wrong. With the original files, `nvcuda.dll` is removed, so that it cannot hide the one from Nvidia's driver.
  Only the contents of the four DLLs change, so the asset IDs (GUIDs) stay the same. If a Bakery update or
  import puts the original files back, the tool saves them and asks which ones to use.
- **No saved originals?** That happens if version 0.7.0 or older was installed first, because it overwrote them. You only
  need them to go back to the original files. Import only `optix.6.0.0.dll`, `optix.1.dll`, `OIDN2.dll` and `cudart64_91.dll`
  from Bakery's own package. The tool saves them and asks which files to use.
- **Graphics card selection:** Automatic uses the fastest card. With several cards, a speed test of about a second per card runs
  once, and again after a driver update. A card that fails the test is not used automatically. If a card that you chose is
  missing, the choice is automatic, and the log says so.
- **OpenImageDenoise2 runs on:** the GPU, or always the CPU.
- **Log verbosity:** errors only, or everything. Choose "Everything" before you send a log about speed.

The settings are in `%LOCALAPPDATA%\BakeryVulkan\settings.txt` and count for every project. "Files in use" is different: it
is stored per project.

## Settings that must stay this way

- **Denoiser: OpenImageDenoise or OpenImageDenoise2**, see below. The OptiX denoisers need an Nvidia card.
- **RTX mode and Terrain optimization: never both on.** Bakery itself does not support that, and the bake stops with
  "Error 1281". Use RTX mode, unless you want Terrain optimization (see below). Both are per scene, and "Set
  recommended as default" does not change them in a scene that already exists: set **Settings mode** to **Advanced**
  and open **Performance**.

## Denoiser

- **OpenImageDenoise2** is meant to run on the AMD GPU (RX 6000 or newer). The driver must bring AMD's HIP runtime:
  `C:\Windows\System32\amdhip64_7.dll` or `amdhip64_6.dll`. If the GPU cannot be used or fails, it continues on the CPU.
  An error in `log.txt` says so. With **Log verbosity** set to "Everything", it also says `Denoiser: runs on AMD GPU "..."`.
  **Test the denoisers** shows what it really ran on: `Works on GPU`, `Works on CPU`, or `Works on CPU (fallback)` if the
  graphics card could not be used.
- **OpenImageDenoise** is Bakery's own older version (1.2.0). It always runs on the CPU, and this package does not change it.
- To choose one: the **Denoiser** setting in Bakery's Render Lightmap window. It is stored per scene.
- On a PC with an Nvidia card, the OptiX denoisers need the original files. The OptiX 7 denoiser needs only `cudart64_91.dll` of them.
  With BakeryVulkan's files and Bakery 1.98 or newer, OpenImageDenoise2 runs on the CPU on such a PC.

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

## Bakery Real-Time Preview

The add-on uses the same DLL, so there is nothing to set up. Leave **Enable caustics** off, see below.

## OptiX 9 (Bakery 1.98 and newer)

Bakery 1.98 added a second RTX lightmapper, `ftraceRTX9.exe`. It loads OptiX 9 from Nvidia's driver in the Windows folder, not from a file
in Bakery's folder, so this package cannot replace it there. Bakery notices that it does not run and uses the OptiX 6 lightmapper, which runs
on Vulkan. Only the features that Bakery ties to OptiX 9 are missing: caustics and "Trace instances".

## If something goes wrong

- Send `%LOCALAPPDATA%\BakeryVulkan\log.txt` and `Assets/Editor/x64/Bakery/.ftracelog.txt`.
- "denoiserOIDN error: Unknown error (-1073741515)" means that a DLL is missing, most likely `nvcuda.dll` in `Assets/Editor/x64/Bakery`.
  Click **Put BakeryVulkan's files in place again** in the settings window. If the file disappears again, an antivirus program may have removed it.
- After an update, a new button is missing in the settings window, or Bakery's detection still says "no" for OpenImageDenoise: Unity may
  still run the old scripts. Fix the red errors in the Console, if there are any. Then delete the folder `Assets/BakeryVulkan/Editor` and
  import the package again. From version 0.11.0 on, the window and the Console say so when this happens.
  To see why a denoiser fails, click **Test the denoisers** in the settings window.
- The first bake compiles shaders for each kind of light, so it starts slower than later ones.
- The environment variable `BAKERYVK_DEVICE` with a part of a card's name, for example `6700`, overrides the window.
  `BAKERYVK_DENOISER=cpu` and `BAKERYVK_LOG=debug` work too.
- If the window is missing from the menu, Unity could not compile it, usually because another script has an error. See the Console.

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

With **Log verbosity** set to "Everything", `log.txt` has one line for each step with its duration, the priority, and the longest piece of GPU work.

## Going back to an earlier version

Import the package of the earlier version over this one, and choose **Roll back** when Unity asks. Up to version 0.11.1 the question has other
words, but does the same. Your settings, your lightmaps and Bakery's original files do not change. To return to the newer version, import its
package again.

This works back to version 0.11.1. For an older one, first delete the folder `Assets/BakeryVulkan/Editor`, or this version offers to replace the older one again. For version 0.11.0 or older, also
delete `oidn-2.4.1` and `oidn-2.5.1` in `Assets/BakeryVulkan/Files`, because those versions need them in Bakery's folder. Close Unity and
open it again, then import the package of the earlier version. With **Log verbosity** set to "Everything", it shows which version ran, for example
"BakeryVulkan 0.11.0". Versions before 0.6.0
only have RTX mode, so turn it on before you go back. Set the denoiser back to **OpenImageDenoise** before you go to a
version before 0.7.0.

The versions 0.1.0 to 0.10.0 were test versions with the simple numbers 2 to 11. Their packages, their logs and the settings window still
show those numbers: version 0.10.0 calls itself 11.0. In the git repository, each version has a tag such as `v0.10.0`.

## What changed in version 1.0.0

- The folders `oidn-2.4.1` and `oidn-2.5.1` stay in `Assets/BakeryVulkan/Files`, and OpenImageDenoise2 loads them from there. If an
  older version put them into Bakery's folder, the tool moves them back once.
- Importing an older package asks whether to roll back.
- Unity went on with the old scripts of this tool after an import, because the files of all packages had the same date. Now they have the date of
  the commit.
- The scripts of this tool are an assembly of their own (`BakeryVulkan.Editor.asmdef`), so Unity does not compile your other editor scripts again when
  only this tool changes.
- An open settings window shows the new version right after an update.
- If Unity still runs the old scripts of this tool after an import, the tool asks Unity once to compile them again.
- The question about replacing files also says so if a test build is older than the installed one. Test builds have a number for that.
- The label "OpenImageDenoise2 runs on" in the window is no longer cut off.
- The settings "Graphics card" and "Log" are now called "Graphics card selection" and "Log verbosity".
- **Test the denoisers** says what each denoiser can run on and what it really ran on, for example "OpenImageDenoise2 (GPU/CPU): Works on GPU".

## What changed in version 0.11.1

- The question about replacing files says so if the package is older than the installed files.
- **Files in use** also adds and removes the folders `oidn-2.4.1` and `oidn-2.5.1`. With the original files, nothing of BakeryVulkan stays in
  Bakery's folder.
- If files are missing or damaged, one message lists all of them and asks you to import the package again. If only copies in Bakery's folder
  are affected, the tool repairs them itself. **Test the denoisers** checks all files too.
- `log.txt` no longer has the full path of the project in the one line that had it, so it does not show your Windows user name.
- This file has a list of what does not work.
- For developers: test builds and beta versions, see "Building it on GitHub".

## What changed in version 0.11.0

- The version numbers have three parts now. The versions 0.1.0 to 0.10.0 were called 2 to 11 before.
- The window and the Console warn if Unity still runs the scripts of another version after an import.
- **Test the denoisers** and **Open log folder** are near the top of the window. The folder also opens if there is no log yet.
- For developers: the version number is only in the file `VERSION`, and the repository has no compiled files any more.

## What changed in version 0.10.0

- `nvcuda.dll` could be left out if the tool of version 0.8.0 was still loaded while version 0.9.0 was imported. The tool now adds a missing
  `nvcuda.dll` without a question, and the window says so if it is not there.
- After "Keep version 0.8.0" or closing that question, a newer package did not ask again. Now each new version asks once.
- The window has a button that puts all files in place again. It does not need the saved originals.
- The window has a button **Test the denoisers**, which says why a denoiser does not work. Bakery's detection only says "no".

## What changed in version 0.9.0

- OpenImageDenoise and OpenImageDenoise2 work with Bakery 1.98 and newer (tested with 1.987.1).
- Bakery Real-Time Preview (a separate add-on) works. Before, it stopped with "Error 1287: unsupported texture format 282".
  A sun without a cloud shadow is no longer missing there. That is a mistake in the programs of the preview, which this package corrects.
- After an update, the tool deletes files that only older versions of this package had, if you have not changed them. So far there are none.
- Lightmapping is unchanged.

## What changed in version 0.8.0

- The window **Vulkan settings** in the Bakery menu.
- The original files are saved, and you can switch back to them. The package no longer overwrites files of Bakery itself.
- With several cards, the fastest one is used. Before, it was the dedicated card with the most memory.
- The log has only errors, unless you ask for everything. Each error has the time, the version and the card.
- The denoiser uses the same card as the lightmapper, if it can.
- Lightmapping is unchanged.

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

Set **Files in use** to the original files, then delete `Assets/BakeryVulkan`. If the original files are not saved, delete
`Assets/BakeryVulkan` and `nvcuda.dll` in `Assets/Editor/x64/Bakery`. Then import the four files from Bakery's own package. You can also delete `%LOCALAPPDATA%\BakeryVulkan`.

## What was tested

Bakery's own unmodified lightmapper was run with this library on a software Vulkan device, because
no AMD card was available. NekoWhisperer confirmed an earlier version on an RX 6700 XT, and
reports that version 0.3.0 stopped the stutter there, and that version 0.5.0 cut a bake with a 34 million triangle terrain from 24 to 17
minutes. With test builds of version 1.0.0, NekoWhisperer reports that OpenImageDenoise2 runs on the RX 6700 XT, and saw no
problem with the brightness of a scene compared with a bake on an Nvidia card. That was a comparison by eye, with 111 texels per unit on Nvidia and 1 on
the RX 6700 XT, not a measurement of the lightmaps. No result from a real AMD GPU is known yet for Terrain optimization (version 0.6.0), the speed test
(version 0.8.0) and the preview (version 0.9.0).

- In RTX mode, version 1.0.0 gives byte-identical files to the earlier versions in 23 test passes (33 files). So did version 0.11.0, also when the memory that
  Bakery fills starts with garbage. It also passed with every allocation of the DLL guarded against
  overruns and use after free.
- In non-RTX mode, 22 light and mixing passes match RTX mode. On a test terrain, sun, sky, AO, bounce light and
  sample points match a bake of the same terrain as a mesh.
- OpenImageDenoise2 was run on the CPU only, with both included builds. Color, shadow mask and SH lightmaps come out as with
  Bakery's OpenImageDenoise. A simulated GPU failure continues on the CPU with the same result.
- Real-Time Preview was run with the lightmapper of Bakery 1.97 in both modes: sun shadow, sky and point light, a light change while
  it runs, HDR, AO, the picture in the scene view and its own window, and cloud shadows. Its other programs were only compiled. It was not tested inside Unity.
- Bakery 1.987.1: its RTX lightmapper and its programs for light are the same files as in 1.97. The other lightmapper, both denoisers, the
  preview and the steps of "Detect optimal settings" were run with it. OpenImageDenoise2 gives the same files as with 1.97.
- The choice of the card was tested with two software devices, also with one that fails.
- The window and the switching of files were tested outside Unity with stand-ins for Unity's functions. NekoWhisperer tested updates, the
  settings window and the denoiser test inside Unity.
- `tests/native` runs the DLL's code under AddressSanitizer, and makes Vulkan calls and allocations fail one at a time.
- A terrain of 24.5 million triangles bakes with a simulated limit of 2 GB for one block. Version 0.2.0 fails there.

- Bakery's built-in hardware test gives a file identical to the reference that ships with Bakery.
- Sun, sky, point, spot, area (plain and textured), cookie, cubemap and batched lights, bounce light, AO, cutout shadows
  and light filters match an independent ray tracer within noise. Cloud shadows match less strictly.
- Directional, RNM, SH and L2 outputs run without errors, but most of their values were not checked.
- Compositing and the OpenImageDenoise step give correct results.
- Not tested: subsurface scattering, baked LODs, and network baking.

## Building it

You only need this if you want to make the `.unitypackage` and the `.zip` yourself. Bakery, Unity and a graphics card are not needed for it.
The build runs on Ubuntu 24.04. On Windows, Ubuntu can run inside WSL (Windows Subsystem for Linux). It needs about 3 GB of free space
and downloads about 450 MB.

**1. Windows only: install Ubuntu.** This needs Windows 11, or Windows 10 version 2004 or newer. Open PowerShell as administrator, run this
command, and restart the PC if it asks for that:

```
wsl --install -d Ubuntu-24.04
```

Then open **Ubuntu 24.04** from the start menu. The first time, it asks you to choose a user name and a password. They are only for Ubuntu.
Type all commands below into this Ubuntu window. (Microsoft's guide: https://learn.microsoft.com/windows/wsl/install)

**2. Install the tools.** This is needed only once:

```
sudo apt update
sudo apt install -y git curl unzip python3 cmake ninja-build g++-mingw-w64-x86-64-posix binutils-mingw-w64-x86-64
```

**3. Download the source code.** Replace `<address>` with the address of this repository. In WSL, run this in Ubuntu's own home folder as
shown, not under `/mnt/c`, and don't copy a folder there that Git for Windows made, because it can change the line endings:

```
cd ~
git clone <address> bakery-vulkan
cd bakery-vulkan
```

This gives you the newest state. For a released version, also run `git checkout` with its tag. `git tag` lists the tags.

**4. Build.** The repository has no compiled DLLs, so a copy of it does not work in Unity before this step:

```
bash tools/build_release.sh
```

The first run takes several minutes, because it also downloads and builds the libraries. It checks that they are exactly the expected
versions. Later runs are faster.

**5. Get the files.** They are in the folder `out`: the `.unitypackage`, the `.zip`, and a text file with their SHA-256 checksums.
In WSL, `explorer.exe out` opens that folder in Windows. Continue with "Install" at the top.

With the same compiler version, two builds of the same commit give identical files, so you can compare the checksums with those of a release.

If you change the code:

- The version number is only in the file `VERSION`. The build puts it into the DLLs, the scripts for Unity and the file names.
- Your build gets a name such as `1.0.0-dev.52+ef64d73`: 52 is the number of commits up to this one, and `ef64d73` is the start of the commit's
  ID. If you have changes that are not committed, `.changed` follows. The tool in Unity uses the number to see which of two test builds is
  newer. That only works for builds of the same branch. The form is the one of [Semantic Versioning](https://semver.org).
  Only a commit with a version tag is built under the plain number. `python3 tools/build_release.py --version 1.0.0` sets the name by hand.

### Building it on GitHub

What starts the build decides which kind it is:

| | Test build | Beta version | Release |
|---|---|---|---|
| Started by | a push to `main`, a pull request, or by hand under **Actions** | a tag such as `v1.1.0-beta.1` | a tag such as `v1.1.0` |
| Version | `1.1.0-dev.52+ce818b1` | `1.1.0-beta.1` | `1.1.0` |
| Where the files are | on the page of the run under **Actions**, for 5 days | Releases, marked as pre-release | Releases |

The file `VERSION` has the version that is being worked on, here `1.1.0`. A tag with other numbers stops the build.
After the release `1.1.0`, test builds are called `1.1.1-dev` by themselves, so change `VERSION` only for the next release.

For the last two, the workflow `Release` makes a draft release, and its notes link the commit and the build run.
In a public repository it also signs where the files come from: `gh attestation verify <file> --repo <owner>/<repository>` checks that.
Test the files, then publish the draft. GitHub adds the source code as a
zip itself.

## License

Copyright 2026 NekoWhisperer. Licensed under the Apache License 2.0, see `LICENSE`. The third-party parts below keep
their own licenses.

## Third-party licenses

The DLLs contain code from these projects. Their license texts are in `licenses` in the repository, and in
`Assets/BakeryVulkan` in the Unity package.

- glslang 15.1.0, including the Khronos SPIR-V headers
- Vulkan-Headers 1.3.296
- GCC 13.2.0 runtime libraries (libstdc++, libgcc)
- MinGW-w64 11.0.1 runtime and winpthreads

The folders `oidn-2.4.1` and `oidn-2.5.1` hold unchanged files of the official Windows builds of Open Image Denoise
(https://github.com/RenderKit/oidn, Apache License 2.0) and oneTBB. `tools/build_release.py` downloads them again.
