# Changelog

What changed in each version, the newest first. How to go back to an earlier one is in `README.md`.

## 1.0.2

- The settings window has a button **Credits and licenses** at the bottom. It shows who made this tool and which projects it includes, and opens their
  license texts.

## 1.0.1

- Bakes with many samples per pixel are much faster. Bounce light, ambient occlusion, sky and most lights were cut into pieces of a few hundred pixels to
  keep them short, which left most of the graphics card idle. Now a piece covers many pixels and a few samples, and the next piece goes on from there.
  Area lights still work the old way.
- With **Log verbosity** set to "Everything", `log.txt` also says how many launches ran a few samples at a time.

## 1.0.0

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

## 0.11.1

- The question about replacing files says so if the package is older than the installed files.
- **Files in use** also adds and removes the folders `oidn-2.4.1` and `oidn-2.5.1`. With the original files, nothing of BakeryVulkan stays in
  Bakery's folder.
- If files are missing or damaged, one message lists all of them and asks you to import the package again. If only copies in Bakery's folder
  are affected, the tool repairs them itself. **Test the denoisers** checks all files too.
- `log.txt` no longer has the full path of the project in the one line that had it, so it does not show your Windows user name.
- `README.md` has a list of what does not work.
- For developers: test builds and beta versions, see "Building it on GitHub" in `README.md`.

## 0.11.0

- The version numbers have three parts now. The versions 0.1.0 to 0.10.0 were called 2 to 11 before.
- The window and the Console warn if Unity still runs the scripts of another version after an import.
- **Test the denoisers** and **Open log folder** are near the top of the window. The folder also opens if there is no log yet.
- For developers: the version number is only in the file `VERSION`, and the repository has no compiled files any more.

## 0.10.0

- `nvcuda.dll` could be left out if the tool of version 0.8.0 was still loaded while version 0.9.0 was imported. The tool now adds a missing
  `nvcuda.dll` without a question, and the window says so if it is not there.
- After "Keep version 0.8.0" or closing that question, a newer package did not ask again. Now each new version asks once.
- The window has a button that puts all files in place again. It does not need the saved originals.
- The window has a button **Test the denoisers**, which says why a denoiser does not work. Bakery's detection only says "no".

## 0.9.0

- OpenImageDenoise and OpenImageDenoise2 work with Bakery 1.98 and newer (tested with 1.987.1).
- Bakery Real-Time Preview (a separate add-on) works. Before, it stopped with "Error 1287: unsupported texture format 282".
  A sun without a cloud shadow is no longer missing there. That is a mistake in the programs of the preview, which this package corrects.
- After an update, the tool deletes files that only older versions of this package had, if you have not changed them. So far there are none.
- Lightmapping is unchanged.

## 0.8.0

- The window **Vulkan settings** in the Bakery menu.
- The original files are saved, and you can switch back to them. The package no longer overwrites files of Bakery itself.
- With several cards, the fastest one is used. Before, it was the dedicated card with the most memory.
- The log has only errors, unless you ask for everything. Each error has the time, the version and the card.
- The denoiser uses the same card as the lightmapper, if it can.
- Lightmapping is unchanged.

## 0.7.0

- Bakery's OpenImageDenoise2 denoiser works without an Nvidia card, on an AMD GPU or on the CPU.
- Lightmapping is unchanged.

## 0.6.0

- Bakery's non-RTX mode works, and with it Terrain optimization. Ordinary meshes still use the triangle hardware there.
- RTX mode is unchanged.

## 0.5.0

- Bakery starts its lightmapper again for every step, and each start prepares the whole scene again. That
  preparation now reserves a few large blocks of video memory instead of three for each part of a mesh, and the GPU
  copies large meshes straight from the memory that Bakery fills. This cuts time in which the GPU waits.
- The log shows the time for starting Vulkan, for the scene, for copying buffers, and for closing.

The GPU still waits while Bakery starts a step, reads and writes its files, and denoises on the CPU.

## 0.4.0

- Bakery's GPU priority setting works again. Version 0.3.0 treated every setting like Low.
- If system memory ran out while a shader file was read, the lightmap could be wrong without an error.
  Now the bake stops with an error.

## 0.3.0

- GPU work is sent in pieces of about 16 ms instead of 150 ms, starting with small ones, and with low
  priority if the driver allows it. A launch needs one submission where it needed several.
- Meshes are split into ray tracing structures of at most 500000 triangles, which are then compacted.
  Large terrains need less video memory, no longer depend on one very large block of it, and are not
  prepared in one long piece of GPU work.
- Memory bugs are fixed: leaks, use after free and crashes, almost all after a failed call or when memory runs out.
- The log says which call was rejected, and how much memory was wanted and free when it runs out.

## 0.2.0

- Vulkan is loaded only from the Windows system folder. A fake `vulkan-1.dll` next to Bakery is ignored.
- Cached shader files carry a checksum. A damaged one is ignored and rebuilt.
- Damaged `.ptx` files give an error. Before, some of them could hang the lightmapper.
- When a shader file is damaged or missing, the bake stops with an error instead of crashing.
- The cache folder works with non-English Windows user names. If there is no private folder, nothing is cached.
