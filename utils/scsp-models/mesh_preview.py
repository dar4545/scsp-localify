"""Render cached skinned meshes at rest into an offscreen color and depth buffer."""

from array import array
from functools import cache
from io import BytesIO
from itertools import chain
from pathlib import Path

import moderngl
from PIL import Image
import UnityPy
from UnityPy.helpers.MeshHelper import MeshHandler

from scsp_mesh import bundle_bytes, mesh_reader

BASE_MAPS = ("_MainTex", "_BaseMap", "_BaseTex", "_AlbedoTex", "_DiffuseTex")


def reference(obj, ptr):
    """Keep both endpoints of a Unity pointer, including the object within its CAB."""
    if not ptr.m_PathID:
        return None
    file = obj.assets_file
    cab = file.externals[ptr.m_FileID - 1].path.split("/")[-1] if ptr.m_FileID else file.name
    return cab, ptr.m_PathID


def renderers(prefab):
    if not prefab:
        return {}
    slots = {}
    for obj in UnityPy.load(bundle_bytes(Path(prefab))).objects:
        if obj.type.name == "SkinnedMeshRenderer":
            renderer = obj.read()
            slots[reference(obj, renderer.m_Mesh)] = [reference(obj, p) for p in renderer.m_Materials]
    return slots


def read_asset(assets, key, kind):
    if key and key[0] in assets:
        objects = UnityPy.load(bundle_bytes(Path(assets[key[0]]))).objects
        return next((o for o in objects if o.assets_file.name == key[0]
                     and o.path_id == key[1] and o.type.name == kind), None)


def material(assets, key):
    obj = read_asset(assets, key, "Material")
    if not obj:
        return None
    props = obj.read().m_SavedProperties
    textures = dict(props.m_TexEnvs)
    colors = dict(props.m_Colors)
    floats = dict(props.m_Floats)
    for name in BASE_MAPS:
        env = textures.get(name)
        if not env or not env.m_Texture.m_PathID:
            continue
        texture = read_asset(assets, reference(obj, env.m_Texture), "Texture2D")
        if texture:
            image = texture.read().image.convert("RGBA")
            # Eye materials split the sclera, iris and highlights into layers.
            if name == "_BaseTex" and "_IrisTex" in textures:
                for layer in ("_IrisTex", "_HighLightTex"):
                    if layer not in textures:
                        continue
                    overlay = read_asset(assets, reference(obj, textures[layer].m_Texture), "Texture2D")
                    if overlay:
                        top = overlay.read().image.convert("RGBA")
                        image = Image.alpha_composite(image.resize(top.size), top)
            if max(image.size) > 1024:
                image.thumbnail((1024, 1024), Image.Resampling.BOX)
            tint = colors.get("_BaseColor" if name == "_BaseMap" else "_Color")
            rgb = (tint.r, tint.g, tint.b) if tint else (1, 1, 1)
            st = (env.m_Scale.x, env.m_Scale.y, env.m_Offset.x, env.m_Offset.y)
            clip = floats.get("_UseAlphaClip", floats.get("_AlphaClip", 0))
            return image, rgb, st, floats.get("_Cutoff", 0.5) if clip else 0
    return None


@cache
def pipeline():
    ctx = moderngl.create_standalone_context()
    ctx.gc_mode = "auto"
    program = ctx.program(vertex_shader="""
        #version 330
        in vec3 point;
        in vec3 normal;
        in vec2 uv;
        uniform vec3 center, scale;
        uniform vec4 st;
        out vec3 n;
        out vec2 coord;
        void main() {
            gl_Position = vec4((point - center) * scale, 1.0);
            n = normal;
            coord = uv * st.xy + st.zw;
            // UnityPy returns top-down pixels. Unity's UV origin is bottom-left.
            coord.y = 1.0 - coord.y;
        }
    """, fragment_shader="""
        #version 330
        in vec3 n;
        in vec2 coord;
        uniform sampler2D albedo;
        uniform vec3 tint;
        uniform float cutoff;
        out vec4 color;
        void main() {
            vec4 texel = texture(albedo, coord);
            if (texel.a < cutoff) discard;
            vec3 light = normalize(vec3(0.4, 0.65, 0.8));
            float diffuse = max(0.0, dot(normalize(n), light));
            color = vec4(texel.rgb * tint * (0.73 + 0.32 * diffuse), 1.0);
        }
    """)
    return ctx, program, ctx.simple_framebuffer((1200, 960), components=4)


def render(bundles, prefab, assets):
    ctx, program, frame = pipeline()
    try:
        slots = renderers(prefab)
    except Exception:
        # A stale prefab shouldn't prevent previewing the surviving meshes.
        slots = {}
    meshes = []
    points = []
    for data in bundles:
        obj = mesh_reader(data)
        mesh = MeshHandler(obj.read())
        mesh.process()
        # Orthographic three-quarter view. Keep the normals in model space.
        vertices = [(0.94*x + 0.34*z, y - 0.12*(0.94*z - 0.34*x), 0.94*z - 0.34*x + 0.12*y)
                    for x, y, z in mesh.m_Vertices]
        points.extend(vertices)
        meshes.append((mesh, vertices, slots.get((obj.assets_file.name, obj.path_id), [])))

    lo, hi = zip(*[(min(axis), max(axis)) for axis in zip(*points)])
    width, height = frame.size
    size = min(width / max(0.001, hi[0]-lo[0]), height / max(0.001, hi[1]-lo[1]))
    program["center"] = tuple((a+b)*0.5 for a, b in zip(lo, hi))
    program["scale"] = (1.88*size/width, 1.88*size/height, -1.88/max(0.001, hi[2]-lo[2]))
    frame.use()
    frame.clear(0, 0, 0, 0)
    ctx.enable_only(moderngl.DEPTH_TEST)
    materials = {}
    fallback = ctx.texture((1, 1), 4, bytes((155, 171, 207, 255)))
    textured = total = 0
    for mesh, vertices, keys in meshes:
        normals = mesh.m_Normals or [(0, 0, 1)] * len(vertices)
        coords = mesh.m_UV0 or [(0, 0)] * len(vertices)
        vertex_data = array("f", chain.from_iterable(vertices))
        normal_data = array("f", chain.from_iterable(normals))
        uv_data = array("f", chain.from_iterable(coords))
        buffers = [(ctx.buffer(vertex_data), "3f", "point"),
                   (ctx.buffer(normal_data), "3f", "normal"),
                   (ctx.buffer(uv_data), "2f", "uv")]
        for i, faces in enumerate(mesh.get_triangles()):
            if not faces:
                continue
            total += 1
            key = keys[i] if mesh.m_UV0 and i < len(keys) else None
            if key not in materials:
                materials[key] = None
                try:
                    info = material(assets, key)
                    if info:
                        image, tint, st, cutoff = info
                        tex = ctx.texture(image.size, 4, image.tobytes())
                        tex.build_mipmaps()
                        materials[key] = tex, tint, st, cutoff
                except Exception:
                    # One missing or undecodable texture only affects its own slot.
                    pass
            if materials[key]:
                textured += 1
            texture, tint, st, cutoff = materials[key] or (fallback, (1, 1, 1), (1, 1, 0, 0), 0)
            texture.use(0)
            program["tint"], program["st"], program["cutoff"] = tint, st, cutoff
            indices = ctx.buffer(array("I", chain.from_iterable(faces)))
            ctx.vertex_array(program, buffers, indices).render()
    image = Image.frombytes("RGBA", frame.size, frame.read(components=4), "raw", "RGBA", 0, -1)
    png = BytesIO()
    image.resize((900, 720), Image.Resampling.LANCZOS).save(png, format="PNG")
    label = "Shaded" if not textured else "Albedo" if textured == total else "Partial color"
    return list(png.getvalue()), label
