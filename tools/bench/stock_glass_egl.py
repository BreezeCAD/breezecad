#!/usr/bin/env python3
"""Rasterize the stock glass shader on a closed shell using surfaceless Mesa.

Usage: python3 tools/bench/stock_glass_egl.py OCCT_SHADER_DIR OUTPUT_DIR
Requires desktop libEGL/libGL and the shaders shipped with OCCT 8.0.1.
This exercises OCCT's shader code and blend equations without an X server.
"""
import argparse
import ctypes as ct
from math import hypot, isclose
from pathlib import Path
import re
from statistics import median

from imageutil import write_png


SIZE = 160
GL_FLOAT, GL_RGB, GL_UNSIGNED_BYTE = 0x1406, 0x1907, 0x1401
BACKGROUND = (0.82, 0.85, 0.89)
RED = (0.68, 0.06, 0.04)
AMBER = (0.51, 0.30, 0.11)
# Front/inner bevels have different normals. The three volumes share one camera.
OUTER = ((-.46, -.62), (.18, -.62), (.36, -.44), (.36, .52), (-.64, .52), (-.64, -.44))
INNER = ((-.41, -.40), (.13, -.40), (.22, -.31), (.22, .34), (-.50, .34), (-.50, -.31))
INSERT = ((-.28, -.13), (.04, -.13), (.04, .16), (-.28, .16))
NEIGHBOR = ((.58, -.20), (.86, -.20), (.86, .22), (.58, .22))


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def bind(library, name, result, *args):
    fn = getattr(library, name)
    fn.restype, fn.argtypes = result, args
    return fn


def egl_context():
    d = ct.CDLL("libEGL.so.1")
    ptr, integer = ct.c_void_p, ct.c_int
    array = lambda *items: (integer * len(items))(*items)
    display = bind(d, "eglGetPlatformDisplay", ptr, integer, ptr, ptr)(0x31DD, None, None)
    require(display and bind(d, "eglInitialize", integer, ptr, ptr, ptr)(display, None, None),
            "surfaceless EGL is unavailable")
    require(bind(d, "eglBindAPI", integer, integer)(0x30A2), "desktop EGL API is unavailable")
    attrs = array(0x3033, 1, 0x3040, 8, 0x3024, 8, 0x3023, 8, 0x3022, 8,
                  0x3021, 8, 0x3025, 24, 0x3038)
    config, count = ptr(), integer()
    require(bind(d, "eglChooseConfig", integer, ptr, ptr, ptr, integer, ptr)(
        display, attrs, ct.byref(config), 1, ct.byref(count)) and count.value, "no RGBA/depth EGL config")
    surf = bind(d, "eglCreatePbufferSurface", ptr, ptr, ptr, ptr)(
        display, config, array(0x3057, SIZE, 0x3056, SIZE, 0x3038))
    context = bind(d, "eglCreateContext", ptr, ptr, ptr, ptr, ptr)(display, config, None, array(0x3038))
    require(surf and context and bind(d, "eglMakeCurrent", integer, ptr, ptr, ptr, ptr)(
        display, surf, surf, context), "could not make the EGL pbuffer current")


class Gl:
    def __init__(self):
        self.library = ct.CDLL("libGL.so.1")

    def call(self, name, result, types, *args):
        return bind(self.library, "gl" + name, result, *types)(*args)


U, I, F, P, S = ct.c_uint, ct.c_int, ct.c_float, ct.c_void_p, ct.c_char_p


def program(gl, vertex, fragment, mrt=False):
    p = gl.call("CreateProgram", U, ())
    for kind, source in ((0x8B31, vertex), (0x8B30, fragment)):
        shader = gl.call("CreateShader", U, (U,), kind)
        payload = S(source.encode())
        gl.call("ShaderSource", None, (U, I, P, P), shader, 1, ct.byref(payload), None)
        gl.call("CompileShader", None, (U,), shader)
        result = I()
        gl.call("GetShaderiv", None, (U, U, P), shader, 0x8B81, ct.byref(result))
        if not result.value:
            log = ct.create_string_buffer(8192)
            gl.call("GetShaderInfoLog", None, (U, I, P, P), shader, len(log), None, log)
            raise AssertionError(log.value.decode())
        gl.call("AttachShader", None, (U, U), p, shader)
        gl.call("DeleteShader", None, (U,), shader)
    for index, name in enumerate((b"occVertex", b"occNormal")):
        gl.call("BindAttribLocation", None, (U, U, S), p, index, name)
    if mrt:
        gl.call("BindFragDataLocation", None, (U, U, S), p, 0, b"occFragColorArray")
    gl.call("LinkProgram", None, (U,), p)
    linked = I()
    gl.call("GetProgramiv", None, (U, U, P), p, 0x8B82, ct.byref(linked))
    if not linked.value:
        log = ct.create_string_buffer(8192)
        gl.call("GetProgramInfoLog", None, (U, I, P, P), p, len(log), None, log)
        raise AssertionError(log.value.decode())
    return p


def locations(gl, p, name):
    return gl.call("GetUniformLocation", I, (U, S), p, name.encode())


def stock_program(gl, source, occt, weighted):
    includes = "\n".join((occt / file).read_text() for file in ("Declarations.glsl", "DeclarationsImpl.glsl"))
    flags = "#define THE_MAX_LIGHTS 4\n#define THE_MAX_CLIP_PLANES 6\n"
    if weighted:
        flags += "#define THE_NB_FRAG_OUTPUTS 2\n#define OCC_ENABLE_draw_buffers\n#define OCC_WRITE_WEIGHT_OIT_COVERAGE\n"
    else:
        flags += "#define THE_NB_FRAG_OUTPUTS 1\n"
    shaders = []
    for stage, name in (("VERTEX_SHADER", "Vertex"), ("FRAGMENT_SHADER", "Fragment")):
        body = re.search(r'kGlass' + name + r' = R"glsl\((.*?)\)glsl"', source, re.S)
        require(body is not None, f"stock {name} shader missing")
        shaders.append(f"#version 150\n#define {stage}\n{flags}\n{includes}\n{body[1]}")
    return program(gl, *shaders, mrt=weighted)


def glass_uniforms(gl, p, color, alpha, oit):
    gl.call("UseProgram", None, (U,), p)
    identity = (F * 16)(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)
    for name in ("ModelWorldMatrix", "ModelWorldMatrixInverseTranspose", "WorldViewMatrix",
                 "WorldViewMatrixInverseTranspose", "WorldViewMatrixInverse"):
        gl.call("UniformMatrix4fv", None, (I, I, ct.c_ubyte, P), locations(gl, p, "occ" + name), 1, 0, identity)
    projection = (F * 16)(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1)
    gl.call("UniformMatrix4fv", None, (I, I, ct.c_ubyte, P), locations(gl, p, "occProjectionMatrix"), 1, 0, projection)
    material = (*color, alpha, 0, 0, 0, 0, .45, .45, .45, 76, *color, 0) * 2
    gl.call("Uniform4fv", None, (I, I, P), locations(gl, p, "occCommonMaterial[0]"), 8, (F * len(material))(*material))
    gl.call("Uniform4f", None, (I, F, F, F, F), locations(gl, p, "occLightAmbient"), .75, .75, .75, 1)
    gl.call("Uniform1i", None, (I, I), locations(gl, p, "occLightSourcesCount"), 2)
    gl.call("Uniform1iv", None, (I, I, P), locations(gl, p, "occLightSourcesTypes[0]"), 2, (I * 2)(1, 1))
    lights = (.37, .37, .37, 1, -.3, .75, .6, 0, 0, 0, 0, 0, 0, 0, 0, 0,
              .31, .31, .31, 1, .8, -.1, .6, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    gl.call("Uniform4fv", None, (I, I, P), locations(gl, p, "occLightSources[0]"), 8, (F * len(lights))(*lights))
    gl.call("Uniform1i", None, (I, I), locations(gl, p, "occOitOutput"), oit)
    gl.call("Uniform1f", None, (I, F), locations(gl, p, "occOitDepthFactor"), .65 if oit else 0)


def check_fixture():
    def pairs(profile):
        return zip(profile, profile[1:] + profile[:1])

    def volume(profile, height):
        return height * sum(x * v - u * z for (x, z), (u, v) in pairs(profile))

    for container, enclosed in ((OUTER, INNER), (INNER, INSERT)):
        require(all((u - x) * (q - z) - (v - z) * (p - x) > 0
                    for (x, z), (u, v) in pairs(container) for p, q in enclosed),
                "inner geometry intersects a wall")
    require(isclose(volume(OUTER, .60) - volume(INNER, .46), .846396), "unexpected shell volume")
    require(isclose(volume(INSERT, .27), .050112), "unexpected insert volume")


def faces(profile, height):
    profile = [(x, -z) for x, z in reversed(profile)]
    upper = [(x, height, z) for x, z in profile]
    lower = [(x, -height, z) for x, z in profile]
    result = [(upper[::-1], (0, 1, 0)), (lower, (0, -1, 0))]
    for i, (x, z) in enumerate(profile):
        j = (i + 1) % len(profile)
        dx, dz = profile[j][0] - x, profile[j][1] - z
        length = hypot(dx, dz)
        result.append(([lower[i], upper[i], upper[j], lower[j]], (dz / length, 0, -dx / length)))
    # Pair every undirected boundary edge and check the orientation cancels.
    edges = {}
    for polygon, _ in result:
        for a, b in zip(polygon, polygon[1:] + polygon[:1]):
            key = tuple(sorted((a, b)))
            edges.setdefault(key, []).append(a == key[0])
    require(all(sorted(values) == [False, True] for values in edges.values()), "open or inconsistent shell")
    return result


def draw(gl, surfaces):
    data = []
    for polygon, normal in surfaces:
        for i in range(1, len(polygon) - 1):
            for p in (polygon[0], polygon[i], polygon[i + 1]):
                data.extend((*p, *normal))
    gl.call("BufferData", None, (U, ct.c_ssize_t, P, U),
            0x8892, len(data) * ct.sizeof(F), (F * len(data))(*data), 0x88E0)
    gl.call("DrawArrays", None, (U, I, I), 4, 0, len(data) // 6)


def flat(gl, p, color, surfaces):
    gl.call("UseProgram", None, (U,), p)
    gl.call("Uniform3f", None, (I, F, F, F), locations(gl, p, "flatColor"), *color)
    draw(gl, surfaces)


def read(gl):
    rgba = (ct.c_ubyte * (SIZE * SIZE * 3))()
    gl.call("PixelStorei", None, (U, I), 0x0D05, 1)
    gl.call("ReadPixels", None, (I, I, I, I, U, U, P),
            0, 0, SIZE, SIZE, GL_RGB, GL_UNSIGNED_BYTE, rgba)
    return bytes(rgba)


def offsets(rect):
    x0, y0, x1, y1 = rect
    return [3 * (y * SIZE + x) for y in range(y0, y1) for x in range(x0, x1)]


def crop_metric(first, second, rect):
    pixels = offsets(rect)
    return sum(abs(first[i + c] - second[i + c]) for i in pixels for c in range(3)) / (3 * len(pixels))


def shell_readability(frame, bare, empty, cover):
    # Apply Sol's S1/S2 thresholds to this fixture. These masks come from
    # the known projection and include neither outer edges nor the insert.
    walls = ((46, 101, 86, 119), (46, 38, 86, 57), (36, 57, 44, 101), (95, 57, 104, 101))
    values = []
    for region in walls:
        delta = [max(abs(frame[i + c] - bare[i + c]) for c in range(3)) for i in offsets(region)]
        values.append((median(delta), sum(d >= 6 for d in delta) / len(delta)))
    area = offsets((60, 63, 80, 97))

    def red(image):
        delta = [image[i] - max(image[i + 1:i + 3]) for i in area]
        return median(delta), sum(d >= 15 for d in delta) / len(delta)

    contrast, share = red(frame)
    retained = contrast / red(bare)[0]
    negative = [red(im)[1] for im in (empty, cover)]
    print(f"wall max-channel median/coverage: {values}; red median/coverage/retained: "
          f"{contrast}, {share:.2f}, {retained:.3f}; red negative controls: {negative}", flush=True)
    require(max(negative) <= .05, "negative red control failed")
    require(share >= .75 and contrast >= 22 and .25 <= retained <= .95, "insert lost or no visible glass over it")
    require(all(m >= 8 and coverage >= .70 for m, coverage in values), "stock glass wall interior is too faint")


def write_frame(output, name, frame):
    stride = SIZE * 3
    top_down = b"".join(frame[y * stride:(y + 1) * stride] for y in reversed(range(SIZE)))
    write_png(output / (name + ".png"), SIZE, SIZE, top_down)


def shell_faces():
    inner = [(poly[::-1], tuple(-c for c in normal)) for poly, normal in faces(INNER, .46)]
    return faces(OUTER, .60) + inner


def render(gl, opaque, glass, color, alpha, *, background=BACKGROUND, insert=True, cover=False):
    gl.call("ClearColor", None, (F, F, F, F), *background, 1)
    gl.call("DepthMask", None, (ct.c_ubyte,), 1)
    gl.call("Clear", None, (U,), 0x4100)
    if insert:
        flat(gl, opaque, RED, faces(INSERT, .27))
    flat(gl, opaque, AMBER, faces(NEIGHBOR, .42))
    if cover:
        flat(gl, opaque, (.20, .46, .68), faces(OUTER, .60))
    if glass is not None:
        sorted_faces = sorted(shell_faces(), key=lambda face: sum(p[2] for p in face[0]) / len(face[0]))
        gl.call("Enable", None, (U,), 0x0BE2)
        gl.call("BlendFunc", None, (U, U), 0x0302, 0x0303)
        gl.call("DepthMask", None, (ct.c_ubyte,), 0)
        glass_uniforms(gl, glass, color, alpha, oit=0)
        draw(gl, sorted_faces)
        gl.call("Disable", None, (U,), 0x0BE2)
    return read(gl)


def render_weighted(gl, opaque, glass, color, alpha, background, reverse):
    """Replay OCCT's two floating-point targets and composite over its opaque pass."""
    fbo, depth = U(), U()
    textures = (U * 2)()
    gl.call("GenFramebuffers", None, (I, P), 1, ct.byref(fbo))
    gl.call("BindFramebuffer", None, (U, U), 0x8D40, fbo)
    gl.call("GenTextures", None, (I, P), 2, textures)
    targets = (U * 2)(0x8CE0, 0x8CE1)
    for texture, target in zip(textures, targets):
        gl.call("BindTexture", None, (U, U), 0x0DE1, texture)
        gl.call("TexImage2D", None, (U, I, I, I, I, I, U, U, P),
                0x0DE1, 0, 0x8814, SIZE, SIZE, 0, 0x1908, GL_FLOAT, None)
        gl.call("FramebufferTexture2D", None, (U, U, U, U, I), 0x8D40, target, 0x0DE1, texture, 0)
    gl.call("GenRenderbuffers", None, (I, P), 1, ct.byref(depth))
    gl.call("BindRenderbuffer", None, (U, U), 0x8D41, depth)
    gl.call("RenderbufferStorage", None, (U, U, I, I), 0x8D41, 0x81A6, SIZE, SIZE)
    gl.call("FramebufferRenderbuffer", None, (U, U, U, U), 0x8D40, 0x8D00, 0x8D41, depth)
    gl.call("DrawBuffers", None, (I, P), 2, targets)
    require(gl.call("CheckFramebufferStatus", U, (U,), 0x8D40) == 0x8CD5, "OIT framebuffer incomplete")
    gl.call("DepthMask", None, (ct.c_ubyte,), 1)
    gl.call("ClearColor", None, (F, F, F, F), 0, 0, 0, 1)
    gl.call("Clear", None, (U,), 0x4100)
    gl.call("ColorMask", None, (ct.c_ubyte,) * 4, 0, 0, 0, 0)
    flat(gl, opaque, RED, faces(INSERT, .27))
    flat(gl, opaque, AMBER, faces(NEIGHBOR, .42))
    gl.call("ColorMask", None, (ct.c_ubyte,) * 4, 1, 1, 1, 1)
    gl.call("Enable", None, (U,), 0x0BE2)
    gl.call("BlendFuncSeparate", None, (U,) * 4, 1, 1, 0, 0x0303)
    gl.call("DepthMask", None, (ct.c_ubyte,), 0)
    glass_uniforms(gl, glass, color, alpha, oit=1)
    surfaces = shell_faces()
    draw(gl, surfaces[::-1] if reverse else surfaces)
    gl.call("Disable", None, (U,), 0x0BE2)
    accum, coverage = ((F * (SIZE * SIZE * 4))() for _ in range(2))
    for data, target in zip((accum, coverage), targets):
        gl.call("ReadBuffer", None, (U,), target)
        gl.call("ReadPixels", None, (I, I, I, I, U, U, P), 0, 0, SIZE, SIZE, 0x1908, GL_FLOAT, data)
    gl.call("BindFramebuffer", None, (U, U), 0x8D40, 0)
    gl.call("DeleteRenderbuffers", None, (I, P), 1, ct.byref(depth))
    gl.call("DeleteFramebuffers", None, (I, P), 1, ct.byref(fbo))
    gl.call("DeleteTextures", None, (I, P), 2, textures)
    result = bytearray(background)
    for n in range(SIZE * SIZE):
        offset = 4*n
        if coverage[offset] <= 1e-6:
            continue
        transmittance = accum[offset + 3]
        for channel in range(3):
            lit = accum[offset + channel] / coverage[offset]
            mixed = 255 * lit * (1 - transmittance) + result[3*n + channel] * transmittance
            result[3*n + channel] = round(min(255, max(0, mixed)))
    return bytes(result)


def run(occt, output, viewport, materials):
    check_fixture()
    egl_context()
    gl = Gl()
    print(gl.call("GetString", S, (U,), 0x1F01).decode(), flush=True)
    gl.call("Viewport", None, (I, I, I, I), 0, 0, SIZE, SIZE)
    gl.call("Enable", None, (U,), 0x0B71)
    vao, vbo = U(), U()
    gl.call("GenVertexArrays", None, (I, P), 1, ct.byref(vao))
    gl.call("BindVertexArray", None, (U,), vao)
    gl.call("GenBuffers", None, (I, P), 1, ct.byref(vbo))
    gl.call("BindBuffer", None, (U, U), 0x8892, vbo)
    for index in range(2):
        gl.call("EnableVertexAttribArray", None, (U,), index)
        gl.call("VertexAttribPointer", None, (U, I, U, ct.c_ubyte, I, P), index, 3, GL_FLOAT, 0, 24, 12 * index)
    opaque = program(gl, "#version 150\nin vec4 occVertex; void main(){gl_Position=vec4(occVertex.xy,-occVertex.z,1);}",
                     "#version 150\nuniform vec3 flatColor; out vec4 color; void main(){color=vec4(flatColor,1);}")
    source = viewport.read_text()
    mrt = stock_program(gl, source, occt, weighted=True)
    direct = stock_program(gl, source, occt, weighted=False)
    match = re.search(r'Make\("std\.pc\.clear"[^\n]*?(0x[0-9A-F]+)[^\n]*?Finish::Glass, ([0-9.]+)f', materials.read_text())
    require(match is not None, "stock clear polycarbonate is missing")
    rgb, alpha = int(match[1], 16), float(match[2])
    require(alpha == .28, f"stock polycarbonate alpha changed to {alpha}")
    color = tuple(((rgb >> i) & 255) / 255 for i in (16, 8, 0))
    output.mkdir(parents=True, exist_ok=True)
    frames = {
        "no-shell": render(gl, opaque, None, color, alpha),
        "direct-reference": render(gl, opaque, direct, color, alpha),
        "stock-fallback": render(gl, opaque, mrt, color, alpha),
    }
    absent, reference, actual = (frames[k] for k in ("no-shell", "direct-reference", "stock-fallback"))
    weighted = render_weighted(gl, opaque, mrt, color, alpha, absent, reverse=False)
    reverse = render_weighted(gl, opaque, mrt, color, alpha, absent, reverse=True)
    frames["stock-weighted"] = weighted
    for name, frame in frames.items():
        write_frame(output, name, frame)
    wall, bevel, insert, neighbor = (46, 101, 86, 119), (31, 56, 41, 104), (60, 63, 80, 97), (128, 51, 145, 109)
    measured = {name: (crop_metric(actual, reference, rect), crop_metric(actual, absent, rect))
                for name, rect in (("wall", wall), ("bevel", bevel), ("insert", insert), ("opaque", neighbor))}
    order_delta = crop_metric(weighted, reverse, (0, 0, SIZE, SIZE))
    print(f"weighted OIT reverse-order mean RGB error: {order_delta:.4f}", flush=True)
    require(order_delta < 0.05, "reversing transparent face order changed weighted OIT")
    require(crop_metric(weighted, absent, insert) > 3, "weighted pass lost the shell over the insert")
    print(f"mean RGB error / change from absent shell (0–255): {measured}", flush=True)
    require(max(error for error, _ in measured.values()) <= 1, "stock shader writes weighted RGB into the single-target alpha pass")
    require(all(measured[name][1] > 3 for name in ("wall", "bevel", "insert")), "shell contribution is missing")
    require(measured["opaque"][1] == 0, "unrelated opaque body changed")
    require(abs(measured["wall"][1] - measured["bevel"][1]) > 2, "chamfer has no shading contrast")
    i = 3 * (SIZE * 78 + 70)
    r, g, b = actual[i:i + 3]
    require(r > g + 25 and r > b + 25, "red insert was obscured")
    for background, name in ((BACKGROUND, "light"), ((.12, .14, .19), "dark")):
        bare = render(gl, opaque, None, color, alpha, background=background)
        empty = render(gl, opaque, mrt, color, alpha, background=background, insert=False)
        cover = render(gl, opaque, None, color, alpha, background=background, cover=True)
        fallback = render(gl, opaque, mrt, color, alpha, background=background)
        oit = render_weighted(gl, opaque, mrt, color, alpha, bare, reverse=False)
        write_frame(output, f"{name}-fallback", fallback)
        write_frame(output, f"{name}-weighted", oit)
        for frame in (fallback, oit):
            shell_readability(frame, bare, empty, cover)
    # The stock coefficient lies between two cover controls on identical geometry.
    def insert_red(frame):
        return median(frame[i] - max(frame[i + 1:i + 3]) for i in offsets(insert))

    for blend in (lambda a: render(gl, opaque, mrt, color, a),
                  lambda a: render_weighted(gl, opaque, mrt, color, a, absent, reverse=False)):
        red_by_alpha = [insert_red(blend(a)) for a in (.18, alpha, .55)]
        print(f"insert contrast at alpha .18/.28/.55: {red_by_alpha}", flush=True)
        require(all(a > b + 4 for a, b in zip(red_by_alpha, red_by_alpha[1:])),
                "material alpha did not change the light transmitted from the insert")
    require(gl.call("GetError", U, ()) == 0, "OpenGL reported an error")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("occt_shader_dir", type=Path)
    parser.add_argument("output_dir", type=Path)
    parser.add_argument("--viewport", type=Path, default=Path("src/render/Viewport.cpp"))
    parser.add_argument("--materials", type=Path, default=Path("src/document/Appearance.cpp"))
    args = parser.parse_args()
    run(args.occt_shader_dir, args.output_dir, args.viewport, args.materials)
