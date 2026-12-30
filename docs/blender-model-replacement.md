# Edit a model offline with Blender

**Extract → edit → save → launch.** Use `scsp-models.exe` and `version.dll` from the same build beside the game executable. Each model has its own `metadata.json`. Localify scans subfolders at startup and loads a model only if all its listed inputs are valid. A shared resource affects all outfits and performers that use it.

## Choose the models folder

The picker and plugin both default to `ModelExports` beside the game executable. To change it, set `"modelOverridePath": "D:/SCSP/Models"` in `scsp-config.json` and restart both programs. Relative paths such as `Mods/Outfits` start at the game folder. The picker’s **Change** button changes the export destination for that session only.

You can group models in subfolders. For example, both of these models are active with the default setting if their files pass validation.

```text
ModelExports/
  model_A/
    metadata.json
    source.scsp
    shoes.blend
  Outfits/
    model_B/
      metadata.json
      source.scsp
      dress.blend
      textures/
        dress.png
```

**Existing exports.** The old root `metadata.json` is ignored. With the game closed, back up the folder outside the scan tree. For each model, copy the **value** of its old model ID key into that model’s own `metadata.json`. The file should contain the single object with `parts`, `textures` and the model details, without the enclosing ID key. Keep the relative paths and archive keys intact. Do this before extracting more parts to retain earlier selections and custom bundle entries.

## 1. Extract a local copy

Use [uv](https://docs.astral.sh/uv/) on Windows. The first picker run may download its own Python, Blender 5.3 (`bpy`) and UnityPy environment. The converter runs offline at game startup. Edit with a Blender version that can open 5.3 projects.

### Browse models with SCSP Models

Run `scsp-models.exe` from the game folder. The game and Downloader can stay closed. The first scan can take several minutes. The picker indexes the local game cache and installed resources in `%LOCALAPPDATA%\SCSP Models`. Click **Rescan** after new downloads. Unchanged files reuse their index entries.

1. Choose **Outfits**, **Hair**, **Accessories**, **Faces**, **Other** or **Loose meshes**. Choose a character or **No ID** for entries without an identified character, including common outfits. Names are inferred from model codes. **Loose meshes** have no matching local prefab.
2. Select **Complete** to show models with all their referenced mesh parts available. **Partial** means some parts can be extracted. **Unavailable** means the picker found no supported local mesh for that entry. The picker doesn't download missing files.
3. Combine filters with a search such as `Mano glasses`, `11032 00_14` or `bodyskin`. Choose a result and click its preview to enlarge it. Press **Esc** or click the image to return. The checkboxes control extraction. Leave all enabled parts checked to extract the whole set of available meshes.
4. Click **Extract selected**, then **Open folder**. Each selected mesh becomes an editable `.blend` in `<models folder>\<model ID>`. Available PNGs are in `textures`. Extracting more parts updates only this model’s `metadata.json`.

Keep `source.scsp` with the model. It is a private archive of Unity templates needed to rebuild the original asset IDs, rig, material bindings, texture formats and mip chains. New exports write no `.unity3d` files. The model’s metadata lists relative `.blend` and `.png` paths. Keys identify archive members. Existing `.blend` and PNG files are preserved when extracting more parts. Keep the folder together when moving a model.

Old `.unity3d` paths still load directly. Re-extract a legacy selection to create Blender projects; previous files are not deleted. Back up old edits first, especially direct texture bundle edits: the PNG becomes the editable texture source. The loader ignores legacy `sourceSha256`, `sha256` and `sourceBytes` fields. You do not have to maintain them.

**Open Downloader job** switches to a retained job folder containing `manifest.json`. **Game files** returns to the installed resources and cache.

The preview uses the mesh UVs, local base-color textures and simple lighting. **Albedo** means all visible material slots have textures. **Partial color** means some slots use fallback shading. **Shaded** appears when there are no usable textures or the OpenGL preview is unavailable. The game can apply additional effects and change materials at runtime.

To build the [Rust and GPUI Community Edition picker](../utils/scsp-models/) from the repository root, run the following command and copy `utils\scsp-models\target\release\scsp-models.exe` beside the game executable. The picker includes the Python scripts.

```powershell
cargo build --release --locked --manifest-path utils/scsp-models/Cargo.toml
```

### Extract meshes only from the command line

- **If you know the cached mesh file**, use its full path as the source. You can copy it out while the game is running. A character prefab and its mesh usually live in separate files.
- **To pick a part by name**, select the correct variant for your game version in [SCSP Resource Downloader](https://github.com/patchouliwxy/SCSP-Resource-Downloader). Enable **ZIP 附带全部原始资源包（通常不需要）**. Use the local job directory containing `manifest.json` and `bundles/` as the source. The helper checks the bundle hashes and extracts supported meshes from the job. You can close Downloader after this step.

From the Localify repository, replace the two example paths in this command. Choose a work folder outside the game cache and the Localify models folder.

```powershell
uv run utils/scsp_mesh.py extract "C:\path\to\source" "C:\path\to\SONGforPRISM\ModelExports\my_accessory"
```

The last folder name supplies the model ID. Use letters, digits, underscores and hyphens. The command writes untextured `.blend` projects, templates and `metadata.json` together in that folder. Use the picker for linked materials and textures.

## 2. Edit with the game closed

Open a project normally. Use Edit Mode to move vertices or **Delete → Faces** and save the `.blend` in place. Blender can remove unused vertices; the converter uses the `scsp_id` attributes to map surviving points to Unity. Removed faces become zero-area triangles so animation and submesh ranges stay intact.

The material nodes preview base colors, not the game’s lighting. Use **Image → Save All Images** for texture paint or edit the linked PNGs externally. Saving the project alone does not save dirty image pixels. Keep their original dimensions and leave images unpacked.

## 3. Launch and verify

At startup the [loader](../src/tools/modelBundles.cpp) searches recursively for `metadata.json`. It ignores unlisted files and checks every recorded path relative to the folder containing that metadata. Inputs must be files in that folder or its `textures` subfolder. Blender projects and PNGs also require `source.scsp`. One headless `scsp-models.exe --prepare` run converts them to temporary Unity data using the [helper](../utils/scsp_mesh.py). It disables Blender script auto-execution. Only use trusted projects and templates.

Localify reads the results into memory and removes the temporary batch. The projects and metadata stay unchanged. A bad path, missing input, failed conversion or invalid bundle skips the entire model. Other models can still load, including direct-bundle-only models when the companion is missing. Unity requests match the serialized CAB name. Identical shared replacements can coexist. If they differ, the first valid model in sorted folder path order wins and the conflicting model is skipped.

Look for `[SCSP ModelOverride] Ready` (model registered), `Loaded` (synchronous load), `Async request accepted` (submitted only), `Skipped` (model rejected) or `Rejected, using original` (immediate fallback). If preparation fails, run the matching picker once to populate the uv environment and check that `scsp-models.exe` is beside the game.

**Disable a model** by renaming its `metadata.json` to `metadata.json.off` with the game closed. Restore the filename to enable it again. Moving a folder within the scan tree keeps it active. Keep backups outside that tree. To disable only one independent input, remove its entry from a backed-up copy of the model metadata and save the revised metadata in place. Leaving a broken path disables the whole model. The game cache stays untouched.

## Limits

Keep one local mesh per project. Preserve the point IDs, UVs, winding, remaining triangles and material assignments. Stay within the original bounds. Added geometry, remeshing, unapplied transforms, modifiers, parents, constraints and Blender shape keys are not supported. A custom topology rebuild is separate work. Unity normals, skin weights, bind poses and blend-shape deltas are retained. Shader node edits are not exported.

Textures require a single Texture2D that can be re-encoded in the original format and mip layout. Recompression can change fine details. Redirected model paths are not followed. Unity requests with explicit CRCs use stock resources. After a game update, re-extract changed assets. Asynchronous loads can still fail after submission.
