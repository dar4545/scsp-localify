# /// script
# requires-python = ">=3.13,<3.14"
# dependencies = ["UnityPy==1.25.4", "bpy==5.3.1"]
# ///
"""Export editable projects and build transient Unity payloads without a Blender add-on."""

from collections import Counter
from copy import deepcopy
from datetime import datetime, timezone
import hashlib
from io import BytesIO
import json
import math
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
from zipfile import ZIP_STORED, ZipFile


MAX_MEMBER_BYTES = 64 * 1024 * 1024
MAX_ARCHIVE_BYTES = 256 * 1024 * 1024


def check(ok, message):
    if not ok:
        raise ValueError(message)


def check_template_sizes(sizes):
    total = 0
    for size in sizes:
        check(size <= MAX_MEMBER_BYTES, "Oversized source.scsp member.")
        total += size
        check(total <= MAX_ARCHIVE_BYTES, "Oversized source.scsp archive.")


def check_archive(archive):
    # Preflight the entire directory before reading even one template.
    entries = archive.infolist()
    check(all(e.compress_type == ZIP_STORED and e.compress_size == e.file_size for e in entries),
          "Expected uncompressed source.scsp members.")
    check_template_sizes(e.file_size for e in entries)


def bundle_bytes(path):
    raw = path.read_bytes()
    if raw[4:12] == b"UnityFS\0":  # SCSP cache prefix, outside the Unity bundle
        return raw[4:]
    check(raw.startswith(b"UnityFS\0"), f"Expected a UnityFS bundle in {path}")
    return raw


def mesh_reader(data):
    import UnityPy

    env = UnityPy.load(data)
    if len(env.file.files) != 1 or sorted(o.type.name for o in env.objects) != ["AssetBundle", "Mesh"]:
        return None
    reader = next(o for o in env.objects if o.type.name == "Mesh")
    if not reader.assets_file.externals:
        return reader


def job_files(source):
    folder = source if source.is_dir() else source.parent
    manifest = json.loads((folder / "manifest.json").read_text(encoding="utf-8"))
    check(not manifest.get("temporary_inputs_removed"), "Retain the original bundles in Downloader.")
    for item in manifest["outputs"]:
        if item["output"].lower().endswith(".unity3d"):
            file = (folder / item["output"]).resolve()
            check(file.is_relative_to(folder), "Bundle path outside the job.")
            yield file, item["sha256"]


def sources(source):
    if not source.is_dir() and source.name != "manifest.json":
        yield bundle_bytes(source)
        return
    for file, digest in job_files(source):
        data = bundle_bytes(file)
        check(hashlib.sha256(data).hexdigest() == digest, f"Changed bundle {file.name}")
        yield data


def read_metadata(folder):
    path = local_path(folder, "metadata.json")
    if not path.exists():
        return None
    model = json.loads(path.read_bytes())
    check(isinstance(model, dict) and all(isinstance(model.get(k), dict) for k in ("parts", "textures")),
          "Expected one model with parts and textures in metadata.json.")
    return model


def commit_export(folder, previous, model, changes):
    # Lock only this model. Publish its metadata last, after all inputs are in place.
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        pending = Path(tmp)
        files = []
        for path, data in changes.items():
            check(path.resolve() == path and path.is_relative_to(folder), "Redirected path or outside model folder.")
            staged = pending / str(len(files))
            staged.write_bytes(data)
            files.append((staged, path))
        lock = folder / "metadata.lock"
        flags = os.O_CREAT | os.O_EXCL | os.O_WRONLY | getattr(os, "O_TEMPORARY", 0)
        handle = os.open(lock, flags)
        replaced = []
        try:
            check(read_metadata(folder) == previous, "Model metadata changed. Retry the export.")
            for _, path in files:
                check(path.resolve() == path and (path.name == "source.scsp" or not path.exists()),
                      f"Output changed during extraction: {path.name}")
            metadata = pending / "metadata.tmp"
            metadata.write_text(json.dumps(model, indent=2, ensure_ascii=False, allow_nan=False) + "\n",
                                encoding="utf-8")
            for staged, path in files:
                undo = staged.with_suffix(".previous")
                if path.exists():
                    undo.write_bytes(path.read_bytes())
                staged.replace(path)
                replaced.append((undo, path))
            metadata.replace(folder / "metadata.json")
        except Exception:
            for undo, path in reversed(replaced):
                if undo.exists():
                    undo.replace(path)
                else:
                    path.unlink()
            raise
        finally:
            os.close(handle)
            if not hasattr(os, "O_TEMPORARY"):
                lock.unlink()


def texture_reader(data, path_id):
    import UnityPy

    objects = UnityPy.load(data).objects
    readers = [o for o in objects if o.type.name == "Texture2D"]
    check(len(readers) == 1 and readers[0].path_id == path_id,
          "Expected the matching single-texture bundle.")
    return readers[0]


def pack_texture(source, path_id, image):
    from PIL import Image
    from UnityPy.export.Texture2DConverter import image_to_texture2d
    from UnityPy.streams import EndianBinaryReader

    reader = texture_reader(source, path_id)
    texture = reader.read()
    check(image.size == (texture.m_Width, texture.m_Height),
          f"Keep the original image dimensions for {texture.m_Name}.")
    # UnityPy's set_image drops levels smaller than a compression block and
    # moves external data inline. Preserve the original mip chain and layout.
    levels = []
    for _ in range(texture.m_MipCount):
        pixels, fmt = image_to_texture2d(image, texture.m_TextureFormat)
        check(fmt == texture.m_TextureFormat, f"Unsupported texture format for {texture.m_Name}.")
        levels.append(pixels)
        image = image.resize(tuple(max(1, n // 2) for n in image.size), Image.Resampling.LANCZOS)
    encoded = b"".join(levels)
    original = texture.get_image_data()
    check(len(encoded) == len(original), f"Unexpected texture layout for {texture.m_Name}.")
    bundle = reader.assets_file.parent
    stream = texture.m_StreamData
    if stream and stream.path:
        name = stream.path.rsplit("/", 1)[-1]
        resource = bundle.files[name]
        start, end = stream.offset, stream.offset + stream.size
        raw = resource.bytes
        check(raw[start:end] == original, "Texture stream did not match its bundle.")
        replacement = EndianBinaryReader(raw[:start] + encoded + raw[end:])
        replacement.flags = resource.flags
        bundle.files[name] = replacement
    else:
        texture.image_data = encoded
        texture.save()
    packed = bundle.save(packer="lz4")
    saved = texture_reader(packed, path_id)
    check(saved.assets_file.name == reader.assets_file.name and saved.read().get_image_data() == encoded,
          "Reopened texture bundle did not match the edit.")
    return packed


def hide_deleted_faces(raw, mesh, faces, kept):
    # Repeat one index so the triangle has zero area even under skinning and
    # blend shapes. This keeps Unity's vertex IDs and submesh ranges intact.
    remaining = Counter(map(tuple, kept))
    indices = bytes(mesh.m_IndexBuffer)
    check(mesh.m_IndexFormat in (0, 1) and indices and raw.count(indices) == 1,
          "Expected a unique 16-bit or 32-bit index buffer.")
    triangle = struct.Struct("<3H" if mesh.m_IndexFormat == 0 else "<3I")
    start = raw.index(indices)
    cursor = 0
    for sub in mesh.m_SubMeshes:
        check(sub.firstByte == cursor and sub.indexCount % 3 == 0,
              "Face removal requires contiguous triangle submeshes.")
        cursor += sub.indexCount // 3 * triangle.size
    check(cursor == len(indices) == len(faces) * triangle.size, "Unexpected index buffer length.")
    for i, face in enumerate(faces):
        key = tuple(face)
        if remaining[key]:
            remaining[key] -= 1
            continue
        _, a, c, b = face  # Blender winding is reversed on import.
        offset = start + i * triangle.size
        check(triangle.unpack_from(raw, offset) == (a, b, c), "Unexpected triangle layout.")
        triangle.pack_into(raw, offset, a, a, a)
    check(not any(remaining.values()), "Cannot add, flip or reassign triangles.")


def mesh_data(source, edit=None):
    from UnityPy.helpers.MeshHelper import MeshHandler

    reader = mesh_reader(source)
    check(reader, "Expected a self-contained single-mesh bundle.")
    mesh = reader.read()
    vertices = mesh.m_VertexData
    pos = vertices.m_Channels[0]
    check(not mesh.m_StreamData.path and not mesh.m_MeshCompression and pos.format == 0 and pos.dimension == 3
          and all(s.topology == 0 and not s.baseVertex for s in mesh.m_SubMeshes),
          "Expected inline Float32 positions and triangle submeshes.")
    handler = MeshHandler(mesh)
    handler.process()
    faces = [[i, a, c, b] for i, group in enumerate(handler.get_triangles()) for a, b, c in group]
    if edit is None:
        faces = [f for f in faces if len(set(f[1:])) == 3]
        return dict(name=mesh.m_Name, points=handler.m_Vertices, faces=faces, uv=handler.m_UV0,
                    slots=len(mesh.m_SubMeshes))

    points = edit["points"]
    if "ids" in edit:
        ids = edit["ids"]
        check(len(set(ids)) == len(ids) == len(points) and all(0 <= i < vertices.m_VertexCount for i in ids),
              "Missing or duplicate point IDs.")
        if "uv" in edit:
            uv = edit["uv"]
            check(bool(uv) == bool(handler.m_UV0) and (not uv or len(uv) == len(ids) and all(
                value is None or all(abs(a - b) <= 1e-6 for a, b in zip(value, handler.m_UV0[i]))
                for i, value in zip(ids, uv))), "Keep the original UVs.")
        # Blender's Delete Faces also removes vertices that no remaining face uses.
        restored = list(handler.m_Vertices)
        for i, xyz in zip(ids, points):
            restored[i] = xyz
        points = restored
    check(len(points) == vertices.m_VertexCount, "Keep all original vertices.")
    raw = bytearray(reader.get_raw_data())
    if len(edit["faces"]) < len(faces) and edit.get("allow_deleted_faces", True):
        hide_deleted_faces(raw, mesh, faces, edit["faces"])
    else:
        check(sorted(edit["faces"]) == sorted(faces),
              "Keep the original triangles, winding and material slots.")
    stream = handler.get_streams(vertices.m_Channels, vertices.m_VertexCount)[pos.stream]
    check(raw.count(vertices.m_DataSize) == 1, "Ambiguous vertex stream.")
    base = raw.index(vertices.m_DataSize) + stream.offset + pos.offset
    center, extent = mesh.m_LocalAABB.m_Center, mesh.m_LocalAABB.m_Extent
    for i, xyz in enumerate(points):
        offset = base + i * stream.stride
        check(struct.unpack_from("<3f", raw, offset) == tuple(handler.m_Vertices[i]), "Unexpected vertex layout.")
        check(all(math.isfinite(v) and abs(v - c) <= e + 1e-6 for v, c, e in
                  zip(xyz, (center.x, center.y, center.z), (extent.x, extent.y, extent.z))),
              f"Vertex {i} is outside the original bounds.")
        struct.pack_into("<3f", raw, offset, *xyz)

    # The game loads this instead of the original. Keep all Unity names and file IDs.
    packed = source
    if raw != reader.get_raw_data():
        reader.set_raw_data(bytes(raw))
        packed = reader.assets_file.parent.save(packer="lz4")
    saved = mesh_reader(packed)
    check(saved and saved.assets_file.name == reader.assets_file.name and saved.path_id == reader.path_id
          and saved.get_raw_data() == raw, "Reopened bundle did not match the edit.")
    return packed


def blender_material(folder, slot, texture_paths):
    import bpy

    material = bpy.data.materials.new(slot["name"])
    material.use_nodes = True
    nodes, links = material.node_tree.nodes, material.node_tree.links
    shader = next(n for n in nodes if n.type == "BSDF_PRINCIPLED")
    shader.inputs["Roughness"].default_value = 0.85
    images = {}
    base = slot["base"]
    for prop, info in sorted(slot["maps"].items(), key=lambda pair: pair[0] != base):
        png = texture_paths["textures/" + info["png"]]
        image = bpy.data.images.load(str(png), check_existing=True)
        image.filepath = "//" + Path(os.path.relpath(png, folder)).as_posix()
        if not info["srgb"]:
            image.colorspace_settings.name = "Non-Color"
        node = nodes.new("ShaderNodeTexImage")
        node.label = prop
        node.image = image
        node["scsp_png"] = png.name
        node.location = (-900, 300 - 330 * len(images))
        images[prop] = node
        if info["scale"] != [1, 1] or info["offset"] != [0, 0]:
            uv = nodes.new("ShaderNodeTexCoord")
            uv.location = (-1400, node.location.y)
            mapping = nodes.new("ShaderNodeMapping")
            mapping.location = (-1160, node.location.y)
            mapping.inputs["Scale"].default_value = (*info["scale"], 1)
            mapping.inputs["Location"].default_value = (*info["offset"], 0)
            links.new(uv.outputs["UV"], mapping.inputs["Vector"])
            links.new(mapping.outputs["Vector"], node.inputs["Vector"])
    if base:
        color = images[base].outputs["Color"]
        if base == "_BaseTex":
            for i, prop in enumerate(("_IrisTex", "_HighLightTex")):
                if prop in images:
                    mix = nodes.new("ShaderNodeMixRGB")
                    mix.location = (-600 + i * 200, 300)
                    links.new(images[prop].outputs["Alpha"], mix.inputs[0])
                    links.new(color, mix.inputs[1])
                    links.new(images[prop].outputs["Color"], mix.inputs[2])
                    color = mix.outputs[0]
        links.new(color, shader.inputs["Base Color"])
        nodes.active = images[base]
    return material


def write_project(path, data):
    import bpy
    from mathutils import Vector

    bpy.ops.wm.read_factory_settings(use_empty=True)
    mesh = bpy.data.meshes.new(data["name"])
    mesh.from_pydata([(x, z, y) for x, y, z in data["points"]], [], [f[1:] for f in data["faces"]])
    ids = mesh.attributes.new("scsp_id", "INT", "POINT")
    ids.data.foreach_set("value", list(range(len(mesh.vertices))))
    for i in range(data["slots"]):
        slot = data["materials"][i] if i < len(data["materials"]) else None
        mesh.materials.append(blender_material(path.parent, slot, data["texture_paths"]) if slot else
                              bpy.data.materials.new(f"{mesh.name} {i + 1}"))
    for poly, face in zip(mesh.polygons, data["faces"]):
        poly.material_index = face[0]
    if data["uv"]:
        layer = mesh.uv_layers.new()
        for loop in mesh.loops:
            layer.data[loop.index].uv = data["uv"][loop.vertex_index][:2]
    for face in mesh.polygons:
        face.use_smooth = True
    mesh.update()
    obj = bpy.data.objects.new(mesh.name, mesh)
    bpy.context.collection.objects.link(obj)
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    bpy.context.view_layer.update()
    center = sum((Vector(p) for p in obj.bound_box), Vector()) / 8
    for area in bpy.context.screen.areas:
        if area.type == "VIEW_3D":
            space = area.spaces.active
            space.overlay.show_overlays = False
            space.shading.color_type = "TEXTURE"
            space.clip_start = .001
            view = space.region_3d
            view.view_rotation = Vector((0, -1, 0)).to_track_quat('-Z', 'Y')
            view.view_location = center
            view.view_distance = max(.05, max(obj.dimensions) * 1.6)
            view.view_perspective = 'ORTHO'
    check('FINISHED' in bpy.ops.wm.save_as_mainfile(filepath=str(path), compress=True, relative_remap=False),
          f"Cannot save {path.name}")


def mesh_edit(obj, allow_deleted_faces=True):
    import bpy
    from mathutils import Matrix

    check(obj and obj.type == "MESH", "Expected a mesh.")
    mesh = obj.data
    check(obj.matrix_world == Matrix.Identity(4)
          and not (obj.library or mesh.library or obj.parent or obj.constraints or obj.modifiers or mesh.shape_keys),
          "Use local meshes without transforms, parents, constraints, modifiers or shape keys.")
    if obj.mode != "EDIT":
        return mesh_payload(mesh, allow_deleted_faces)
    # Edit Mode hides both ID and UV layer values on obj.data even after syncing.
    check(obj.update_from_editmode(), "Failed to read Edit Mode vertices.")
    mesh = obj.to_mesh(preserve_all_data_layers=True, depsgraph=bpy.context.evaluated_depsgraph_get())
    try:
        return mesh_payload(mesh, allow_deleted_faces)
    finally:
        obj.to_mesh_clear()


def mesh_payload(mesh, allow_deleted_faces):
    attr = mesh.attributes.get("scsp_id")
    check(attr and attr.domain == "POINT" and attr.data_type == "INT" and len(attr.data) == len(mesh.vertices),
          "Missing original point IDs.")
    ids = [v.value for v in attr.data]
    points = [(v.co.x, v.co.z, v.co.y) for v in mesh.vertices]
    faces = [[p.material_index, *(ids[i] for i in p.vertices)] for p in mesh.polygons]
    uv = []
    if mesh.uv_layers:
        check(len(mesh.uv_layers) == 1, "Keep the original UV layer.")
        uv = [None] * len(ids)
        for loop, value in zip(mesh.loops, mesh.uv_layers[0].data):
            i = loop.vertex_index
            coord = tuple(value.uv)
            check(uv[i] in (None, coord), "Keep the original UV seams.")
            uv[i] = coord
    return dict(ids=ids, points=points, faces=faces, uv=uv, allow_deleted_faces=allow_deleted_faces)


def local_path(folder, relative):
    check(isinstance(relative, str) and not any(c in relative for c in ("\\", ":", "\0")), "Invalid path.")
    name = Path(relative)
    check(not name.anchor and name.parent in (Path(), Path("textures")) and name.name not in ("", ".."),
          "Expected a relative model path.")
    path = folder / name
    check(path.resolve() == path, "Redirected model file.")
    return path


def editable_path(folder, entry, default):
    relative = entry.get("path")
    if not isinstance(relative, str) or Path(relative).suffix.lower() != Path(default).suffix.lower():
        relative = default  # Includes legacy .unity3d entries.
    return local_path(folder, relative)


def export_projects(folder, projects, textures, category="Loose meshes", character="", title=None):
    # Unity-only streams, rig bindings and serialized asset IDs stay in one private
    # archive. Blender and PNG files are the only editable inputs to the loader.
    folder = Path(os.path.abspath(folder))
    check(re.fullmatch(r"[\w-]+", folder.name, re.ASCII) and folder.resolve() == folder,
          "Invalid or redirected model folder.")
    folder.mkdir(parents=True, exist_ok=True)
    previous = read_metadata(folder)
    model = deepcopy(previous or {"parts": {}, "textures": {}})
    model.update(title=title or folder.name, character=character or "Unknown", category=category,
                 exportedAt=datetime.now(timezone.utc).isoformat(timespec="seconds"))
    archive = local_path(folder, "source.scsp")
    templates = {}
    if archive.exists():
        with ZipFile(archive) as saved:
            check_archive(saved)
            templates = {entry.filename: saved.read(entry) for entry in saved.infolist()}
    changes = {}
    count = 0
    with tempfile.TemporaryDirectory(dir=folder.parent) as tmp:
        stage = Path(tmp)
        # Mirror the editable layout so Blender's relative links survive the move.
        (stage / "textures").mkdir()
        texture_paths = {}
        for name, (source, pixels) in (textures or {}).items():
            key = "textures/" + name
            path = editable_path(folder, model["textures"].get(key, {}), key)
            relative = path.relative_to(folder)
            if not path.exists():
                changes[path] = pixels
            texture_paths[key] = stage / relative
            texture_paths[key].write_bytes(pixels)
            templates[key] = source
            model["textures"][key] = dict(path=relative.as_posix())
        for source, materials in projects:
            reader = mesh_reader(source)
            if not reader or not reader.read().m_BindPose:
                continue
            data = mesh_data(source)
            # Retain stable picker names for merging old selections. Neither the
            # filename nor its suffix is used to identify a game request.
            name = re.sub(r"[^\w.-]", "_", data["name"])
            key = f"{name}-{hashlib.sha256(source).hexdigest()[:12]}"
            old = model["parts"].get(key, {})
            path = editable_path(folder, old, key + ".blend")
            relative = path.relative_to(folder)
            if not path.exists() and path not in changes:
                legacy = local_path(folder, key + ".unity3d")
                if old.get("path") == legacy.name and legacy.is_file():
                    # Carry forward an existing edited mesh, not a fresh stock copy.
                    source = bundle_bytes(legacy)
                    data = mesh_data(source)
                staged = stage / relative
                write_project(staged, dict(**data, materials=materials, texture_paths=texture_paths))
                changes[path] = staged.read_bytes()
                templates["parts/" + key] = source
            templates.setdefault("parts/" + key, source)
            refs = sorted({"textures/" + info["png"] for slot in materials if slot
                           for info in slot["maps"].values()})
            model["parts"][key] = dict(name=data["name"], vertices=len(data["points"]),
                                        textures=refs, path=relative.as_posix())
            count += 1
    check(count, "No self-contained skinned mesh found.")
    check_template_sizes(map(len, templates.values()))
    output = BytesIO()
    with ZipFile(output, "w", compression=ZIP_STORED) as saved:
        for name, data in templates.items():
            saved.writestr(name, data)
    changes[archive] = output.getvalue()
    if any(path.parent != folder for path in changes):
        (folder / "textures").mkdir(exist_ok=True)
    commit_export(folder, previous, model, changes)
    return count


def prepare_project(path, source):
    import bpy

    bpy.context.preferences.filepaths.use_scripts_auto_execute = False
    check('FINISHED' in bpy.ops.wm.open_mainfile(filepath=str(path), load_ui=False, use_scripts=False),
          f"Cannot open {path.name}")
    meshes = [obj for obj in bpy.context.scene.objects if obj.type == 'MESH']
    check(len(meshes) == 1, "Keep one exported mesh per project.")
    return mesh_data(source, mesh_edit(meshes[0]))


def prepare_image(path, source):
    from PIL import Image
    import UnityPy

    readers = [r for r in UnityPy.load(source).objects if r.type.name == 'Texture2D']
    check(len(readers) == 1, "Expected a single texture.")
    with Image.open(path) as image:
        pixels = image.convert('RGBA')
    original = readers[0].read().image.convert('RGBA')
    # Preserve the exact compressed texture and all mips when no repaint is needed.
    if original.size == pixels.size and original.tobytes() == pixels.tobytes():
        return source
    return pack_texture(source, readers[0].path_id, pixels)


def write_result(batch, name, data):
    # A timeout may kill the converter mid-write. Publish only closed files.
    with tempfile.TemporaryDirectory(dir=batch) as tmp:
        staged = Path(tmp) / "result"
        with staged.open("xb") as output:
            output.write(data)
        target = local_path(batch, name)
        check(not target.exists() and not target.is_symlink(), "Preparation output already exists.")
        staged.replace(target)


def prepare(batch):
    # Only use fresh, numbered outputs. A deleted/invalid path must never fall
    # through to a replacement left by another run. Never execute project scripts.
    check(batch.is_dir() and batch.resolve() == batch and batch.name.startswith(".prepare-"),
          "Expected a local preparation directory.")
    request = local_path(batch, "request.json")
    for i, job in enumerate(json.loads(request.read_bytes())):
        try:
            model, relative, member = job
            check(isinstance(model, str) and not any(c in model for c in ("\\", ":", "\0"))
                  and all(p not in ("", ".", "..") for p in model.split("/")), "Invalid model folder.")
            folder = batch.parent / model
            check(folder.is_dir() and folder.resolve() == folder, "Missing or redirected model folder.")
            path = local_path(folder, relative)
            check(path.is_file(), "Missing input.")
            with ZipFile(local_path(folder, "source.scsp")) as archive:
                check_archive(archive)
                source = archive.read(member)
            if path.suffix.lower() == ".blend":
                data = prepare_project(path, source)
            else:
                check(path.suffix.lower() == ".png", "Expected a PNG.")
                data = prepare_image(path, source)
            write_result(batch, f"{i}.bin", data)
        except Exception as error:
            message = str(error) or type(error).__name__
            write_result(batch, f"{i}.error", message.encode("utf-8"))


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "extract":
        count = export_projects(Path(sys.argv[3]), ((s, []) for s in sources(Path(sys.argv[2]).resolve())), {})
        print(f"Exported {count} Blender projects.")
    else:
        sys.exit("Usage: uv run utils/scsp_mesh.py extract <cache file or Downloader job> <work folder>")
