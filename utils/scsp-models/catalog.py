# /// script
# requires-python = ">=3.13,<3.14"
# dependencies = ["UnityPy==1.25.4", "lz4", "moderngl==5.12.0", "pillow", "bpy==5.3.1"]
# ///
"""Index local SCSP bundles and extract checked meshes for the desktop picker."""

import hashlib
from io import BytesIO
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile

import lz4.block
import UnityPy

from scsp_mesh import bundle_bytes, check, export_projects, job_files, mesh_data, mesh_reader, prepare


def send(**event):
    print("SCSP:" + json.dumps(event, separators=(",", ":")), flush=True)


def block(stream, compressed, size, flags):
    # Only peek into SCSP's small LZ4/uncompressed metadata blocks.
    if max(compressed, size) > 16 * 1024 * 1024:
        raise ValueError("Oversized block")
    data = stream.read(compressed)
    if flags & 63 in (2, 3):
        return lz4.block.decompress(data, size)
    check(not flags & 63 and len(data) == size, "Unexpected block format")
    return data


def first_block(path):
    # Avoid loading entire audio, texture and video bundles to find mesh types.
    with path.open("rb") as f:
        header = f.read(128)
        start = header[:12].find(b"UnityFS\0")
        if start not in (0, 4):
            return None, b""
        end = header.index(b"\0", header.index(b"\0", start + 12) + 1) + 1
        size, packed, unpacked, flags = struct.unpack_from(">QIII", header, end)
        pos = end + 20
        if struct.unpack_from(">I", header, start + 8)[0] >= 7:
            pos = start + ((pos - start + 15) & ~15)
        if flags & 128:
            f.seek(start + size - packed)
        else:
            f.seek(pos)
            pos += packed
        index = block(f, packed, unpacked, flags)
        if flags & 512:
            pos = start + ((pos - start + 15) & ~15)
        f.seek(pos)
        unpacked, packed, flags = struct.unpack_from(">IIH", index, 20)
        # Unity references another bundle by its serialized file name (CAB-...).
        # The directory follows the block table and starts with a file count.
        count = struct.unpack_from(">I", index, 16)[0]
        name = index[20 + 10 * count + 4 + 20:].split(b"\0", 1)[0]
        return name.decode(errors="replace"), block(f, packed, unpacked, flags)


def inspect(path, expected):
    data = None
    if expected:
        data = bundle_bytes(path)
        check(hashlib.sha256(data).hexdigest() == expected, f"Changed bundle {path.name}")
    cab, header = first_block(path)
    if b"SkinnedMeshRenderer" in header:
        # Use the renderer pointers, not every external reference (textures, etc.).
        env = UnityPy.load(data or bundle_bytes(path))
        # env.container also resolves dependencies by walking the working directory.
        name = next((Path(k).stem for obj in env.objects if obj.type.name == "AssetBundle"
                     for k, _ in obj.read().m_Container if k.endswith(".prefab")), None)
        if not name:
            return
        parts = {}
        for obj in env.objects:
            if obj.type.name == "SkinnedMeshRenderer":
                renderer = obj.read()
                index = renderer.m_Mesh.m_FileID
                if index > 0:
                    cab = obj.assets_file.externals[index - 1].path.split("/")[-1]
                    parts[cab] = renderer.m_GameObject.deref().read().m_Name
        if parts:
            return dict(model=name, refs=parts)
    elif b"m_SavedProperties" in header or b"m_TextureFormat" in header:
        return dict(asset=cab)
    elif b"m_BindPose" in header and b"m_VertexData" in header:
        data = data or bundle_bytes(path)
        reader = mesh_reader(data)
        if reader:
            mesh = reader.read()
            if mesh.m_BindPose:
                return dict(cab=reader.assets_file.name, name=mesh.m_Name,
                            vertices=mesh.m_VertexData.m_VertexCount,
                            digest=hashlib.sha256(data).hexdigest() if not mesh.m_StreamData.path else "")


def files(game, job):
    if job:
        yield from job_files(Path(job).resolve())
        return
    cache = Path.home() / "AppData/LocalLow/BNE/imasscprism/D"
    for root in (cache, Path(game) / "imasscprism_Data/StreamingAssets/L"):
        if root.is_dir():
            for folder, _, names in os.walk(root):
                for name in names:
                    yield Path(folder) / name, None


def scan(game, job, cache):
    previous = {}
    if not job and cache.exists():
        try:
            previous = json.loads(cache.read_bytes())
        except (ValueError, OSError):
            pass
    paths = list(files(game, job))
    check(paths, "No resources found. Check the game folder or open a retained Downloader job.")
    records = {}
    skipped = 0
    for i, (path, expected) in enumerate(paths):
        if i % 1000 == 0:
            send(done=i, total=len(paths))
        key = str(path)
        try:
            stat = path.stat()
            stamp = [stat.st_size, stat.st_mtime_ns]
            old = previous.get(key)
            entry = old[2] if old and old[:2] == stamp else inspect(path, expected)
            records[key] = [*stamp, entry]
        except Exception:
            if job:
                raise
            skipped += 1
    if not job:
        with tempfile.NamedTemporaryFile("w", dir=cache.parent, delete=False) as f:
            json.dump(records, f, separators=(",", ":"))
        os.replace(f.name, cache)
    return records, skipped


# Character numbers as used in SCSP resource names (01mano through 28haruki).
IDOLS = ("", "Mano", "Hiori", "Meguru", "Kogane", "Mamimi", "Sakuya", "Yuika", "Kiriko",
         "Kaho", "Chiyoko", "Juri", "Rinze", "Natsuha", "Amana", "Tenka", "Chiyuki",
         "Asahi", "Fuyuko", "Mei", "Toru", "Madoka", "Koito", "Hinana", "Nichika",
         "Mikoto", "Luca", "Hana", "Haruki")


def describe(code, parts):
    match = re.fullmatch(r"(m|sd)_(dress|hair|head|acce)_(\d+)(?:_(.*))?", code)
    if not match:
        return "Other", "", code.replace("_", " ")
    scale, kind, number, suffix = match.groups()
    suffix = (suffix or "").split("_")
    if kind == "dress":
        category, title = "Outfits", f"Outfit {number}"
        owner = suffix[0][:2]
    elif kind == "acce":
        category, title = "Accessories", f"{parts[0]['name'].replace('_', ' ').capitalize()} {number}"
        owner = suffix[-1] if len(suffix) >= 3 else ""
    elif kind == "hair":
        category, title, owner = "Hair", f"Hair {suffix[0]}", number
    else:
        category, title, owner = "Faces", "Head", number
    idol = IDOLS[int(owner)] if len(owner) == 2 and owner.isdigit() and int(owner) < len(IDOLS) else ""
    if scale == "sd":
        title = "SD " + title
    return category, idol, title


def group(records):
    meshes = {m["cab"]: dict(name=m["name"], vertices=m["vertices"], path=path, digest=m["digest"])
              for path, (_, _, m) in records.items() if m and "cab" in m}
    models = []
    used = set()
    for path, (_, _, m) in records.items():
        if not m or "model" not in m:
            continue
        used.update(m["refs"])
        parts = [meshes.get(cab, dict(name=name, vertices=0, path="", digest=""))
                 for cab, name in m["refs"].items()]
        category, idol, title = describe(m["model"], parts)
        models.append(dict(category=category, idol=idol, title=title, code=m["model"],
                           file=path, parts=parts))
    for cab, part in meshes.items():
        if cab not in used:
            file = Path(part["path"]).name
            models.append(dict(category="Loose meshes", idol="", title=part["name"],
                               code=file, file="", parts=[part]))
    return sorted(models, key=lambda m: (m["category"] != "Outfits", m["category"],
                                         not m["idol"], m["idol"], m["code"]))


def checked(part):
    path = Path(part["path"])
    data = bundle_bytes(path)
    check(hashlib.sha256(data).hexdigest() == part["digest"], f"{path.name} changed. Rescan first.")
    return data


def export_texture(assets, ref, images):
    from mesh_preview import read_asset

    obj = read_asset(assets, ref, "Texture2D")
    if not obj:
        return None
    texture = obj.read()
    source = bundle_bytes(Path(assets[ref[0]]))
    name = re.sub(r"[^\w.-]", "_", texture.m_Name)
    name = f"{name}-{hashlib.sha256(source).hexdigest()[:12]}.png"
    png = BytesIO()
    texture.image.convert("RGBA").save(png, format="PNG")
    images[name] = (source, png.getvalue())
    return dict(png=name, srgb=bool(texture.m_ColorSpace))


def export_material(assets, key, images, textures):
    from mesh_preview import BASE_MAPS, read_asset, reference

    obj = read_asset(assets, key, "Material")
    if not obj:
        return None
    material = obj.read()
    maps = {}
    for prop, env in material.m_SavedProperties.m_TexEnvs:
        ref = reference(obj, env.m_Texture)
        if not ref:
            continue
        if ref not in textures:
            textures[ref] = export_texture(assets, ref, images)
        if textures[ref]:
            maps[prop] = dict(**textures[ref], scale=[env.m_Scale.x, env.m_Scale.y],
                              offset=[env.m_Offset.x, env.m_Offset.y])
    base = next((name for name in BASE_MAPS if name in maps), None)
    return dict(name=material.m_Name, maps=maps, base=base)


def extract(parts, folder, prefab, assets):
    from mesh_preview import renderers

    slots = renderers(prefab) if prefab and Path(prefab).is_file() else {}
    textures, images, projects = {}, {}, []
    for part in parts:
        data = checked(part)
        reader = mesh_reader(data)
        check(reader, f"Cannot extract {part['name']}.")
        keys = slots.get((reader.assets_file.name, reader.path_id), [])
        materials = [export_material(assets, key, images, textures)
                     for key in keys[:len(reader.read().m_SubMeshes)]]
        projects.append((data, materials))
    description = describe(folder.name, parts) if prefab else ("Loose meshes", "", parts[0]["name"])
    count = export_projects(folder, projects, images, *description)
    send(extracted=count, textures=len(images))


def shaded_preview(parts):
    """Software fallback when a graphics context is unavailable."""
    from math import sqrt
    from PIL import Image, ImageDraw

    triangles = []
    points = []
    for part in parts:
        if not part["digest"]:
            continue
        mesh = mesh_data(checked(part))
        # Slight three-quarter view, tilted down to show depth.
        vertices = [(0.94*x + 0.34*z, -y + 0.12*(0.94*z - 0.34*x), 0.94*z - 0.34*x + 0.12*y)
                    for x, y, z in mesh["points"]]
        points.extend(vertices)
        triangles.extend((vertices[i], vertices[j], vertices[k]) for _, i, j, k in mesh["faces"])
    xs, ys, _ = zip(*points)
    scale = min(920 / max(0.001, max(xs) - min(xs)), 540 / max(0.001, max(ys) - min(ys)))
    dx = 480 - (min(xs) + max(xs)) * scale / 2
    dy = 288 - (min(ys) + max(ys)) * scale / 2
    image = Image.new("RGBA", (960, 576))
    draw = ImageDraw.Draw(image)
    for a, b, c in sorted(triangles, key=lambda t: t[0][2] + t[1][2] + t[2][2]):
        u, v, w = (b[i] - a[i] for i in range(3))
        x, y, z = (c[i] - a[i] for i in range(3))
        nx, ny, nz = v*z-w*y, w*x-u*z, u*y-v*x
        light = abs(0.4*nx + 0.6*ny - 0.69*nz) / max(1e-15, sqrt(nx*nx + ny*ny + nz*nz))
        shade = int(128 * light)
        draw.polygon([(dx + x*scale, dy + y*scale) for x, y, _ in (a, b, c)],
                     fill=(43 + shade, 60 + shade, 105 + shade))
    png = BytesIO()
    image.resize((640, 384), Image.Resampling.LANCZOS).save(png, format="PNG")
    return list(png.getvalue())


def preview(parts, prefab, assets):
    try:
        from mesh_preview import render

        return render((checked(p) for p in parts if p["digest"]), prefab, assets)
    except Exception:
        # GPU initialization or decoding must never block extraction.
        return shaded_preview(parts), "Shaded"


def handle(request, assets):
    action = request["action"]
    if action == "preview":
        png, mode = preview(request["parts"], request["prefab"], assets)
        send(preview=png, mode=mode, serial=request["serial"])
    elif action == "extract":
        folder = Path(request["folder"])
        check(folder.name == request["code"] and re.fullmatch(r"[\w-]+", folder.name, re.ASCII),
              "Invalid model ID.")
        extract(request["parts"], folder, request["prefab"], assets)
    else:
        cache = Path(__file__).with_name("files-v2.json")
        records, skipped = None, 0
        if action == "load" and cache.exists():
            try:
                records = json.loads(cache.read_bytes())
            except (ValueError, OSError):
                pass
        if not records:
            records, skipped = scan(request["game"], request.get("job"), cache)
        assets.clear()
        assets.update((m["asset"], path) for path, (_, _, m) in records.items() if m and "asset" in m)
        send(models=group(records), skipped=skipped, total=len(records))


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--prepare":
        prepare(Path(sys.argv[2]))
        sys.exit(0)
    assets = {}
    for line in sys.stdin:
        request = json.loads(line)
        try:
            handle(request, assets)
        except Exception as error:
            if request["action"] == "preview":
                send(preview=[], mode="", serial=request["serial"])
            else:
                send(error=str(error) or type(error).__name__)
