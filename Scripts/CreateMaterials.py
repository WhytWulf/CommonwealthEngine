# SPDX-License-Identifier: MIT
# Creates the base materials in /CEWorld/Materials that runtime material
# instances are made from. Run via Scripts/CreateMaterials.ps1; the generated
# assets are committed, so this only needs re-running when the graph changes.
#
# Parameters (all variants):
#   Diffuse (texture, sRGB)       base colour, alpha in A
#   Normal (texture, normal map)  tangent-space normal
#   SmoothSpec (texture, masks)   R = specular, G = smoothness
#   UVTransform (vector)          xy = UV offset, zw = UV scale
#   AlphaThreshold (scalar)       masked variants: alpha test reference (0-1)
#   DecalOffset (scalar)          cm to push the surface along its normal (decals; 0 otherwise)
#
#   HairRemap, HairLUT            hair colour (see make)
#   SkinTint (vector)             skin tone: sRGB colour, A = strength (0 = none)
#
# M_CE_Skin (actor skin: Subsurface Profile shading with SP_CE_Skin) adds:
#   Wrinkles (texture, normal map), WrinkleWeight (scalar)   the face's wrinkle normals, blended in
#   Pores (texture, normal map), PoreTiling, PoreStrength    tiling pore detail (T_CE_SkinPores, generated here)
#   SpecularScale, SmoothScale (scalar)                      the material file's specular multiplier and smoothness
#   Scatter (scalar)                                         how far light spreads under the skin (0-1)
# M_CE_Eye (eyes: smooth and glossy, a wet cornea; the game's EyeWet overlay adds the sharp highlights) adds
#   SpecularScale, SmoothScale.
#
# M_CE_TintLayer draws one face tint layer into a render target (see TINT_LAYER).
#
# Cell ambient is a sky light set up by ACECellActor, not part of these materials.
#
# M_CE_Fog is the post-process distance fog (FogNear/FogFar in cm, FogPower,
# FogMax, FogNearColor, FogFarColor).
#
# M_CE_Landscape is exterior terrain: Diffuse0-6 / Normal0-6 are a quadrant's base texture (0) and up to six
# painted layers, weighted by TexCoord1.xy, TexCoord2.xy, TexCoord3.xy (the base fills the rest); vertex colour is the
# terrain tint (VCLR); TileScale = texture repeats per unit of TexCoord0.
import unreal

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
FOLDER = '/CEWorld/Materials'


def find_default(paths_to_try, compression, srgb):
    """First engine texture with the wanted compression and sRGB setting."""
    for p in paths_to_try:
        t = unreal.load_asset(p)
        if t and t.get_editor_property('compression_settings') == compression and t.get_editor_property('srgb') == srgb:
            return t
    registry = unreal.AssetRegistryHelpers.get_asset_registry()
    for folder in ('/Engine/EngineMaterials', '/Engine/EngineResources'):
        for data in registry.get_assets_by_path(folder, recursive=True):
            if str(data.asset_class_path.asset_name) != 'Texture2D':
                continue
            t = data.get_asset()
            if t.get_editor_property('compression_settings') == compression and t.get_editor_property('srgb') == srgb:
                return t
    raise RuntimeError('no default texture with %s srgb=%s' % (compression, srgb))


WHITE = find_default(['/Engine/EngineResources/WhiteSquareTexture', '/Engine/EngineResources/DefaultTexture'],
                     unreal.TextureCompressionSettings.TC_DEFAULT, True)
NORMAL = find_default(['/Engine/EngineMaterials/DefaultNormal', '/Engine/EngineMaterials/FlatNormal'],
                      unreal.TextureCompressionSettings.TC_NORMALMAP, False)


def make_masks_default():
    """A black linear (masks) texture: no specular, smoothness 0."""
    path = FOLDER + '/T_CE_DefaultMasks'
    existing = unreal.load_asset(path)  # the asset registry may not have scanned the plugin yet
    if existing:
        return existing
    for src in ('/Engine/EngineResources/Black', '/Engine/EngineResources/BlackSquareTexture', '/Engine/EngineMaterials/BlackSquareTexture'):
        if EAL.does_asset_exist(src):
            t = EAL.duplicate_asset(src, path)
            t.set_editor_property('srgb', False)
            t.set_editor_property('compression_settings', unreal.TextureCompressionSettings.TC_MASKS)
            EAL.save_asset(path, only_if_is_dirty=False)
            return t
    raise RuntimeError('no black engine texture to copy')


MASKS = make_masks_default()

unreal.log('CreateMaterials defaults: %s, %s, %s' % (WHITE.get_path_name(), NORMAL.get_path_name(), MASKS.get_path_name()))


def expr(m, cls, x, y, **props):
    e = MEL.create_material_expression(m, cls, x, y)
    for k, v in props.items():
        e.set_editor_property(k, v)
    return e


def link(a, a_out, b, b_in):
    if not MEL.connect_material_expressions(a, a_out, b, b_in):
        raise RuntimeError('connect %s.%s -> %s.%s failed' % (a.get_name(), a_out, b.get_name(), b_in))


def fresh(name, cls, factory):
    path = '%s/%s' % (FOLDER, name)
    if unreal.load_asset(path) or EAL.does_asset_exist(path):
        EAL.delete_asset(path)
    return unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, FOLDER, cls, factory)


def save(asset):
    path = asset.get_path_name().split('.')[0]
    if not EAL.save_asset(path, only_if_is_dirty=False):
        raise RuntimeError('save failed: ' + path)
    unreal.log('CreateMaterials: saved ' + path)


def custom(m, x, y, code, inputs, output=unreal.CustomMaterialOutputType.CMOT_FLOAT3, links=None):
    """A Custom HLSL node; Links: {input name: node} connected at once (else link them after)."""
    node = expr(m, unreal.MaterialExpressionCustom, x, y, code=code, output_type=output)
    ins = []
    for name in inputs:
        ci = unreal.CustomInput()
        ci.set_editor_property('input_name', name)
        ins.append(ci)
    node.set_editor_property('inputs', ins)
    for name, source in (links or {}).items():
        link(source, '', node, name)
    return node


def uv_chain(m):
    """UV = TexCoord0 * scale + offset + time * scroll (UVTransform = offset.xy, scale.zw; UVScroll.xy)."""
    uv = expr(m, unreal.MaterialExpressionTextureCoordinate, -1400, 0)
    xform = expr(m, unreal.MaterialExpressionVectorParameter, -1400, 200, parameter_name='UVTransform',
                 default_value=unreal.LinearColor(0, 0, 1, 1))
    offset = expr(m, unreal.MaterialExpressionComponentMask, -1200, 200, r=True, g=True, b=False, a=False)
    scale = expr(m, unreal.MaterialExpressionAppendVector, -1200, 300)
    link(xform, '', offset, '')
    link(xform, 'B', scale, 'A')
    link(xform, 'A', scale, 'B')
    scaled = expr(m, unreal.MaterialExpressionMultiply, -1000, 0)
    link(uv, '', scaled, 'A')
    link(scale, '', scaled, 'B')
    shifted = expr(m, unreal.MaterialExpressionAdd, -850, 0)
    link(scaled, '', shifted, 'A')
    link(offset, '', shifted, 'B')
    # Animated offset (scrolling mist, screens, water): + time * UVScroll.xy.
    scroll = expr(m, unreal.MaterialExpressionVectorParameter, -1200, 450, parameter_name='UVScroll',
                  default_value=unreal.LinearColor(0, 0, 0, 0))
    scroll_xy = expr(m, unreal.MaterialExpressionComponentMask, -1000, 450, r=True, g=True, b=False, a=False)
    link(scroll, '', scroll_xy, '')
    moved = expr(m, unreal.MaterialExpressionMultiply, -850, 450)
    link(scroll_xy, '', moved, 'A')
    link(expr(m, unreal.MaterialExpressionTime, -1000, 550), '', moved, 'B')
    final_uv = expr(m, unreal.MaterialExpressionAdd, -700, 100)
    link(shifted, '', final_uv, 'A')
    link(moved, '', final_uv, 'B')
    return final_uv


# Distant LOD (terrain and object chunks): hidden in cells that are loaded for real. LoadedCells has one texel per
# exterior cell (non-zero = loaded); MaskInfo = (first cell X, first cell Y, texels across, cell size in cm).
LOD_KEEP = """float2 game = float2(W.x, -W.y) / Info.w;
float2 t = (floor(game) - Info.xy + 0.5) / Info.z;
if (any(t < 0) || any(t > 1)) return 1;
return Texture2DSampleLevel(Mask, MaskSampler, t, 0).r > 0.5 ? 0 : 1;"""


# Wind on trees and plants (our model: the game's tree animation data isn't documented). TexCoord1 holds the
# vertex's sway (x, cm at full wind, baked from its height above the mesh base) and leaf flutter (y, cm). The
# weather drives MPC_CE_Wind: Wind = (direction xy, strength, unused), WindCamera = camera xy mod 204800 cm, so
# gusts can roll across the world in camera-relative space (all wave numbers are whole multiples of the period).
WIND = r"""
float2 dir = Wind.xy; float s = Wind.z;
float2 wp = P.xy + Cam.xy;
// Gust and sway phases from the object's origin, so a whole tree bends together (per-vertex phases shear trunks).
float2 op = O.xy + Cam.xy;
// The world weather setting: leaves (flutter, W.y) gone from that share of trees (swaying meshes, W.x) and of ground
// plants, chosen per object; gone = folded into the object's origin (no triangles left to draw or shadow).
float bare = W.x > 0.001 ? World.x : World.y;
if (W.y > 0.001 && bare > 0.0)
{
    // (From the object's own world position: camera-relative plus the camera's lagged a frame behind the view, and a
    // plant near a cell's edge flipped leafy/bare every step the player took.)
    float2 cell = floor(OW.xy / 50.0);
    float h = frac(sin(dot(cell, float2(12.9898, 78.233))) * 43758.5453);
    if (h < bare) return Base + (O - P);
}
const float k = 6.2831853 / 204800.0;
float ph1 = (op.x * 97.0 + op.y * 61.0) * k;
float ph2 = (op.x * 23.0 - op.y * 41.0) * k;
float gust = pow(saturate(sin(ph1 + Time * 1.2) * 0.5 + 0.5), 3.0);
// Lean: the wind's gain (Wind.w, from the weather: a storm bends plants well over downwind), held to a bend a plant
// can make (no more than about its own reach x 2.2).
float g = Wind.w > 0.0 ? Wind.w : 1.0;
float lean = min(s * g, 2.2) * (0.55 + 0.45 * gust) + s * 0.12 * sin(Time * 1.7 + ph2 * 9.0);
float side = s * 0.15 * sin(Time * 1.3 + ph2 * 13.0);
float3 off = float3(dir * lean + float2(-dir.y, dir.x) * side, 0.0) * W.x;
// Bend, not shear: tips drop as they swing out (keeps the trunk's length roughly).
float swing = length(off.xy);
off.z = -swing * swing / max(2.0 * (W.x * 4.0 + 50.0), 1.0);
off += N * (W.y * (0.25 + s) * sin(Time * 9.0 + wp.x * 0.031 + wp.y * 0.047 + W.x * 0.7));
return Base + off;
"""


def wind_collection():
    # Reused if present: the wind materials reference it, so it can't be deleted and recreated.
    mpc = unreal.load_asset('%s/MPC_CE_Wind' % FOLDER) or unreal.AssetToolsHelpers.get_asset_tools().create_asset(
        'MPC_CE_Wind', FOLDER, unreal.MaterialParameterCollection, unreal.MaterialParameterCollectionFactoryNew())
    have = {str(v.get_editor_property('parameter_name')): v for v in mpc.get_editor_property('vector_parameters')}
    params = []
    for name in ('Wind', 'WindCamera'):
        v = have.get(name)
        if v is None:
            v = unreal.CollectionVectorParameter()
            v.set_editor_property('parameter_name', name)
            v.set_editor_property('default_value', unreal.LinearColor(1, 0, 0, 0))
        params.append(v)
    mpc.set_editor_property('vector_parameters', params)
    save(mpc)
    return mpc


WIND_MPC = None


# The look push (see LOOK_COLOR): LookLand = (normal strength, local contrast, parallax depth, saturation), LookObject =
# (normal strength, local contrast, saturation, unused); 1 = the textures as they are. ACEExteriorActor sets them from
# the ce.Look.* settings; these are what interiors start with.
LOOK_DEFAULTS = {'LookLand': unreal.LinearColor(1.8, 1.6, 0.035, 1.1), 'LookObject': unreal.LinearColor(1.6, 1.5, 1.08, 0)}


def weather_collection():
    """MPC_CE_Weather: Surface = (wetness, snow cover, rain, sand cover) 0..1; Drift = (direction the lying snow was blown,
    xy unit, strength 0..1, unused); SkyCapture = the top-down roof depth
    capture round the camera (centre x, y, width, capture height; cm, absolute; width 0 = none); Splash0-3 = recent
    splashes on water (x, y, surface z, start time in world seconds); Prints = the print map's window (centre x, y,
    width of the map in cm, 1 when drawn; see UCEPrintsSubsystem); World = the world weather setting's look (share of
    trees bare of leaves, share of ground plants gone, ice on water, frost; 0..1, see ACEExteriorActor::ApplyWorldLook);
    SkyOcclusion = (strength 0..1, least sky light left, unused, unused; see SKY_OCCLUSION)."""
    mpc = unreal.load_asset('%s/MPC_CE_Weather' % FOLDER) or unreal.AssetToolsHelpers.get_asset_tools().create_asset(
        'MPC_CE_Weather', FOLDER, unreal.MaterialParameterCollection, unreal.MaterialParameterCollectionFactoryNew())
    # Parameters already there are kept as they are (materials find them by their ids: new ids would leave every
    # material not regenerated in this run failing to compile).
    have = {str(v.get_editor_property('parameter_name')): v for v in mpc.get_editor_property('vector_parameters')}
    params = []
    for name in ('Surface', 'SkyCapture', 'Splash0', 'Splash1', 'Splash2', 'Splash3', 'Drift', 'Prints', 'World', 'SkyOcclusion',
                 'LookLand', 'LookObject'):
        v = have.get(name)
        if v is not None and name in LOOK_DEFAULTS:
            v.set_editor_property('default_value', LOOK_DEFAULTS[name])  # (kept in step with the ce.Look.* defaults)
        if v is None:
            v = unreal.CollectionVectorParameter()
            v.set_editor_property('parameter_name', name)
            v.set_editor_property('default_value', LOOK_DEFAULTS[name] if name in LOOK_DEFAULTS
                                  else unreal.LinearColor(0, 0, 0, 0 if name in ('World', 'SkyOcclusion') else -100))
        params.append(v)
    mpc.set_editor_property('vector_parameters', params)
    save(mpc)
    return mpc


def sky_depth_target():
    """RT_CE_SkyDepth: the roof capture's render target (scene depth from above), shared by every surface material."""
    rt = unreal.load_asset('%s/RT_CE_SkyDepth' % FOLDER) or unreal.AssetToolsHelpers.get_asset_tools().create_asset(
        'RT_CE_SkyDepth', FOLDER, unreal.TextureRenderTarget2D, unreal.TextureRenderTargetFactoryNew())
    rt.set_editor_property('render_target_format', unreal.TextureRenderTargetFormat.RTF_R32F)
    rt.set_editor_property('size_x', 512)
    rt.set_editor_property('size_y', 512)
    rt.set_editor_property('clear_color', unreal.LinearColor(1e6, 0, 0, 0))
    save(rt)
    return rt


def prints_target():
    """RT_CE_Prints: how deep the ground is pressed (1 = a full print, < 0 a rim pushed up), top down, tiling the world
    (wrapped: a 4096 cm square repeats), drawn by UCEPrintsSubsystem round the camera and fading."""
    rt = unreal.load_asset('%s/RT_CE_Prints' % FOLDER) or unreal.AssetToolsHelpers.get_asset_tools().create_asset(
        'RT_CE_Prints', FOLDER, unreal.TextureRenderTarget2D, unreal.TextureRenderTargetFactoryNew())
    rt.set_editor_property('render_target_format', unreal.TextureRenderTargetFormat.RTF_R16F)
    rt.set_editor_property('size_x', 2048)
    rt.set_editor_property('size_y', 2048)
    rt.set_editor_property('address_x', unreal.TextureAddress.TA_WRAP)
    rt.set_editor_property('address_y', unreal.TextureAddress.TA_WRAP)
    rt.set_editor_property('clear_color', unreal.LinearColor(0, 0, 0, 0))
    save(rt)
    return rt


WEATHER_MPC = None
SKY_DEPTH = None
PRINTS = None

# Weather on surfaces (our model; the game keeps no such state that we know of). Shared by two custom nodes, one
# returning (base colour, roughness), the other the tangent-space normal:
# - Wet: darker and glossier while it rains, drying after (S.x); flat ground most.
# - Running water (S.z, rain now): thin rivulets, each led by a sliding drop, and clinging beads on sloped and steep
#   faces and characters, in world space; a faint film where they're too small to draw.
# - Puddles where flat ground is soaked, with rain ripples on flat surfaces.
# - Prints (RT_CE_Prints round the camera): pressed into snow and wet ground.
# - Snow (S.y): settles on up-facing surfaces and, with the wind it fell in (Drift: direction the snow travelled,
#   strength), on faces turned into that wind; smooths the surface under it.
# Only where the sky reaches: the roof capture (below the highest surface there = sheltered), looked up a little out
# from the face so a wall's own top doesn't shelter its side; outside the capture everything counts as open.
SURFACE_WEATHER_COMMON = """struct FW
{
    float hash(float2 i) { return frac(sin(dot(i, float2(12.9898, 78.233))) * 43758.5453); }
    float noise(float2 q)
    {
        float2 i = floor(q), f = frac(q);
        f = f * f * (3.0 - 2.0 * f);
        return lerp(lerp(hash(i), hash(i + float2(1, 0)), f.x), lerp(hash(i + float2(0, 1)), hash(i + float2(1, 1)), f.x), f.y);
    }
    // Running water on one world plane: u across the slope, v up it (in units of sc cm, see below). Rivulets: thin
    // (about a unit) trails down the fall line in lanes 4 units apart, meandering, about a third of the lanes running; in each a drop slides
    // down at its own pace, the wet trail it leaves fading behind it. (trail, drop at its front, across the trail
    // -1..1, clinging bead) and the bead's slope in the plane (u, v).
    float4 run(float u, float v, float t, out float2 bn)
    {
        float m = (noise(float2(u / 23.0, v / 37.0)) - 0.5) * 1.1 + (noise(float2(u / 9.0, v / 11.0)) - 0.5) * 0.35;
        float uu = u / 4.0 + m;
        float col = floor(uu);
        float h = hash(float2(col, 3.7)), h2 = hash(float2(col, 9.1)), h3 = hash(float2(col, 5.3));
        float x = frac(uu) - 0.5;
        float len = 80.0 + 220.0 * h3;
        float behind = frac(v / len + t * (18.0 + 40.0 * h2) / len + h * 7.0);
        float on = step(0.62, h);
        float core = (1.0 - smoothstep(0.07, 0.2, abs(x))) * on;
        float trail = core * (0.25 + 0.75 * exp(-behind * 4.0));
        float drop = (1.0 - smoothstep(0.1, 0.26, abs(x))) * on * exp(-pow(behind * len / 1.6, 2.0));
        // Beads: drops clinging to the face on a 3-unit grid, a little longer than wide.
        float2 q = float2(u, v) / 3.0;
        float2 cell = floor(q);
        float2 c = float2(hash(cell + 1.7), hash(cell + 4.1)) * 0.6 + 0.2;
        float r = 0.1 + 0.16 * pow(hash(cell + 8.3), 2.0);
        float2 d = (frac(q) - c) / r * float2(1.0, 0.8);
        float dd = dot(d, d);
        float bead = (1.0 - smoothstep(0.55, 1.0, dd)) * step(0.64, hash(cell + 0.37));
        bn = d * bead;
        return float4(trail, drop, x / 0.2 * core, bead);
    }
};
FW w;
float up = saturate(N.z);
float flat = smoothstep(0.85, 0.97, N.z);
float2 side2 = N.xy / max(length(N.xy), 1e-3);
float open = 1.0;
if (Cap.z > 0.0)
{
    float2 at = P.xy + N.xy * 40.0;
    float2 uv = float2((at.y - Cap.y) / Cap.z + 0.5, -(at.x - Cap.x) / Cap.z + 0.5);
    if (all(uv > 0.0) && all(uv < 1.0))
    {
        // The highest roof within 50 cm (gaps between a ruined roof's boards don't let the weather in; see M_CE_Precip).
        float d = Texture2DSampleLevel(Sky, SkySampler, uv, 0).r;
        for (int k = 0; k < 4; ++k)
        {
            float2 o = float2(k < 2 ? 1.0 : -1.0, (k & 1) ? 1.0 : -1.0) * (35.0 / Cap.z);
            d = min(d, Texture2DSampleLevel(Sky, SkySampler, uv + o, 0).r);
        }
        float top = Cap.w - d;
        open = saturate((P.z - top + 60.0) / 40.0);
    }
}
// Snow: cover on tops, and on faces into the wind it fell in.
float n = 0.65 * w.noise(P.xy / 180.0) + 0.35 * w.noise(P.xy / 45.0 + 17.3);
float windward = saturate(dot(side2, -Drift.xy)) * saturate(length(N.xy) * 1.5) * Drift.z;
float ns = w.noise(float2(dot(P.xy, float2(-side2.y, side2.x)), P.z) / 70.0);
float reach = max(smoothstep(0.55, 0.85, up), smoothstep(0.25, 0.75, windward) * (0.55 + 0.45 * ns));
// Characters carry their own snow (custom primitive data 0 = 1 + their cover, see ACECharacter::UpdateSnow): it
// gathered where they stood and shakes off as they move, so the ground's cover and the roof over them now don't apply.
float own = Own;
// Sand (S.w, sand storms) lies as snow does; fresh snow lies over it.
float sandy = saturate(S.w * (1.0 - S.y) / max(S.y + S.w * (1.0 - S.y), 1e-3));
float cover = own > 0.5 ? own - 1.0 : max(S.y, S.w);
float shelter = own > 0.5 ? 1.0 : open;
float snow = saturate(cover * 1.4 * reach - 0.4 + (n - 0.5) * 0.3) * shelter;
// Foliage (leaf cards face up whatever the leaf does): clumps of snow, not white trees.
snow *= lerp(1.0, 0.6 * smoothstep(0.45, 0.65, w.noise(P.xy / 22.0 + P.z / 31.0)), Fol);
snow *= 1.0 - 0.7 * sandy * Fol; // leaves shed sand: only a dusting
// Water: soaked surfaces, rivulets and beads on sloped faces, puddles and ripples on flat ground.
float dry = 1.0 - snow;
float wet = S.x * open * lerp(0.4, 1.0, up) * dry;
// Running water follows the fall line in the surface's plane (straight down a wall, down the dip of a roof or a
// rock), anywhere steeper than a gentle slope: thin rivulets each led by a sliding drop, and beads clinging between.
// Water darkens what it wets and makes it glossy; it adds no colour of its own (a bright band read as a white smear).
// Patterns on fixed world planes (Y-Z for faces turned along X, X-Z for faces turned along Y), blended by the way the
// face turns: projecting positions onto each pixel's own slope direction jumps by metres between neighbouring pixels on
// curved surfaces this far from the origin. Up the slope is height alone: its contours cross the fall line.
float slope = length(N.xy);
float3 down = normalize(float3(N.xy * N.z, N.z * N.z - 1.0) + float3(0, 0, -1e-4));
float3 across = normalize(cross(N, down) + float3(1e-4, 0, 0));
float runoff = smoothstep(0.22, 0.55, slope) * (1.0 - smoothstep(0.4, 0.85, -N.z));
float2 axis = side2 * side2;
axis = axis * axis;
float onX = axis.x / max(axis.x + axis.y, 1e-4);
// (Time scaled per pixel, say by steepness, would tear the pattern apart as the clock runs: one speed everywhere.)
// The pattern is laid out at a drop's size: run() is in units of sc cm (lanes about 1.8 cm apart, rivulets a few
// millimetres wide, beads 2 to 7 mm across); on characters smaller still (their water runs in fine threads). Time is
// divided by the same, so drops slide at the same real speed.
float world = own < 0.5 ? 1.0 : 0.0;
float sc = lerp(0.3, 0.45, world);
float2 bna, bnb;
float4 ra = w.run(P.y / sc, P.z / sc, Time / sc, bna), rb = w.run((P.x + 37.0) / sc, P.z / sc, Time / sc, bnb);
float4 rw = lerp(rb, ra, onX);
// The beads' slope in world space (each plane's own across axis, up the face).
float3 beadN = lerp(float3(bnb.x, 0, bnb.y), float3(0, bna.x, bna.y), onX);
// Centimetre-wide detail only where pixels are small enough to show it; further off, a faint film.
float fw = length(fwidth(P));
float fine = 1.0 - smoothstep(0.35 * sc, 1.2 * sc, fw);
// Characters get running water while it rains, but no clinging beads: at a face's scale the beads come out as big
// dark blobs. No puddles, ripples or prints on them either. They keep the gloss and their own snow.
float running = S.z * runoff * open * dry;
float clinging = max(S.z, S.x * 0.6) * runoff * open * dry * world;
float rivulet = rw.x * running * fine, x = rw.z;
float bead = rw.w * clinging * fine;
float drop = rw.y * running * fine;
float streak = saturate(max(rivulet, bead));
float film = running * 0.35;
float np = w.noise(P.xy / 650.0 + 5.1) * 0.7 + w.noise(P.xy / 160.0) * 0.3;
float puddle = smoothstep(0.6, 0.66, np + (S.x - 1.0) * 0.6) * flat * open * dry * world;
// Drop hits: three layers of cells, each turned and sized differently so no grid shows. Each cell's drop lands at a
// fresh random spot every cycle (its own rate and phase), only some cells get one (more in heavier rain), and each
// ring has its own size. Small thin rings (a few centimetres, as a drop makes), in puddles; bare wet ground (a film too
// thin to ring) shows them only faintly.
float2 ripple = 0;
[unroll] for (int k = 0; k < 3; ++k)
{
    float size = k == 0 ? 15.0 : (k == 1 ? 21.0 : 11.0);
    float ang = 0.7 + k * 2.1;
    float2 r = float2(P.x * cos(ang) - P.y * sin(ang), P.x * sin(ang) + P.y * cos(ang));
    float2 q = r / size + k * 7.31;
    float2 cell = floor(q);
    float rate = 0.55 + 0.6 * w.hash(cell + k * 17.1);
    float cycle = Time * rate + w.hash(cell + k * 13.0);
    float t = frac(cycle);
    float2 seed = cell + floor(cycle) * float2(3.17, 5.71) + k * 29.3;
    float live = step(w.hash(seed + 7.7), 0.15 + 0.4 * saturate(S.z));
    float2 at = 0.15 + 0.7 * float2(w.hash(seed + 1.3), w.hash(seed + 2.9));
    float2 d = (frac(q) - at) * size;
    float dist = length(d);
    float reach = (2.0 + 3.0 * w.hash(seed + 4.1)) * t;
    // A thin ring, from the moment it has spread a little (a filled dot at the start read as a big bump).
    float ring = exp(-pow(dist - reach, 2.0) / 0.3) * (1.0 - t) * smoothstep(0.4, 1.2, reach) * live;
    // Back into the world's frame (the bump is world-space).
    float2 dir = d / max(dist, 1e-3);
    ripple += float2(dir.x * cos(ang) + dir.y * sin(ang), -dir.x * sin(ang) + dir.y * cos(ang)) * ring;
}
ripple *= S.z * flat * open * dry * world * fine * (0.04 + 0.96 * puddle);
// Prints (feet, paws, things dropped or dragged, shots): pressed into snow, or into wet ground, on up-facing surfaces
// in the print map's window round the camera; never on characters.
float printOn = PrC.w > 0.5 && own < 0.5 ? smoothstep(0.6, 0.85, N.z) : 0.0;
float printWin = 1.0 - smoothstep(PrC.z * 0.38, PrC.z * 0.46, max(abs(P.x - PrC.x), abs(P.y - PrC.y)));
float2 printUv = P.xy / max(PrC.z, 1.0);
float pressed = printOn * printWin > 0.0 ? Texture2DSampleLevel(Pr, PrSampler, printUv, 0).r * printOn * printWin : 0.0;
// Wet ground takes prints where it's soft (the terrain: earth, mud); paving and rock don't.
float wetGround = S.x * open * dry * smoothstep(0.6, 0.9, up) * Soft;
float snowPrint = pressed * snow;
float mudPrint = pressed * wetGround;
"""

SURFACE_WEATHER_COLOR = SURFACE_WEATHER_COMMON + """float3 c = Base * lerp(1.0, 0.55, wet);
float r = lerp(Rough, Rough * 0.35, wet * up);
// Running water: the wetted line darker and glassy; a faint film where it's too far off for the lines.
c *= lerp(1.0, 0.72, saturate(streak + film * 0.4));
r = lerp(r, 0.05, saturate(streak + drop));
r = lerp(r, r * 0.6, film);
c *= lerp(1.0, 0.75, puddle);
r = lerp(r, 0.02, puddle);
// Prints in wet ground: darker where pressed, water standing in the deepest while it rains.
c *= lerp(1.0, 0.55, saturate(mudPrint));
r = lerp(r, 0.06, saturate(mudPrint * 2.0 - 1.0) * saturate(S.z + S.x * 0.5));
c = lerp(c, lerp(float3(0.82, 0.84, 0.88), float3(0.62, 0.49, 0.32) * (0.85 + 0.3 * n), sandy), snow);
r = lerp(r, lerp(0.65, 0.92, sandy), snow);
// Prints in snow: packed and in shadow at the bottom (a little blue, as snow is in its own shade; sand just darker).
c = lerp(c, c * lerp(float3(0.5, 0.56, 0.68), float3(0.7, 0.64, 0.58), sandy), saturate(snowPrint));
c *= 1.0 + 0.06 * saturate(-snowPrint * 3.0); // the rim pushed up catches a little more light
return float4(c, r);"""

# Water film for specular: the textures' specular is a dry surface's (rock and wood barely reflect); water on it does.
SURFACE_WEATHER_SPECULAR = SURFACE_WEATHER_COMMON + """return lerp(Spec, 0.5, saturate(max(max(max(wet * up * 0.6, streak), max(drop, film)), max(puddle, mudPrint))));"""

SURFACE_WEATHER_NORMAL = SURFACE_WEATHER_COMMON + """float3 t = TN;
t = normalize(lerp(t, float3(0, 0, 1), saturate(snow * 0.85 + puddle * 0.9)));
// World-space bumps (rounded across a rivulet, domed beads and drops, out from a ripple's centre, the slopes of a
// print) into tangent space.
float3 bump = across * x * 1.6 * rivulet + beadN * 2.2 * (bead + drop) + float3(ripple * 0.9, 0);
if (pressed != 0.0)
{
    // The print's walls: the slope of how far it's pressed (2 cm apart), deeper in snow than in mud.
    float e = 2.0 / max(PrC.z, 1.0);
    float gx = Texture2DSampleLevel(Pr, PrSampler, printUv + float2(e, 0), 0).r - Texture2DSampleLevel(Pr, PrSampler, printUv - float2(e, 0), 0).r;
    float gy = Texture2DSampleLevel(Pr, PrSampler, printUv + float2(0, e), 0).r - Texture2DSampleLevel(Pr, PrSampler, printUv - float2(0, e), 0).r;
    float depth = (snow * 5.0 + wetGround * 4.0) * printOn * printWin;
    bump += float3(gx, gy, 0) * depth;
}
t = normalize(t + mul(Parameters.TangentToWorld, bump));
return t;"""


# Sky occlusion (our model: without Lumen nothing shades the sky light under a roof). From the roof capture round the
# camera: in 8 directions, the steepest roof edge seen from a little out from the surface along its normal (steps 40 cm to
# 6 m), each direction's sky share cos^2 of that elevation, the directions the face turns away from not counted. The
# upper hemisphere (sky) takes all of it; the lower (light off the ground) half as much (sqrt). Into ambient occlusion,
# which in Unreal shades only sky and indirect light, never the sun or lamps. Occ = (strength 0..1, least light left);
# outside the capture, or with it off (Cap.z = 0), open sky.
SKY_OCCLUSION = """if (Cap.z <= 0.0 || Occ.x <= 0.0) return 1.0;
float slope = length(N.xy);
float2 n2 = N.xy / max(slope, 1e-3);
float2 o = P.xy + N.xy * 20.0;
float z = P.z + 40.0 * N.z; // above a floor (clear of grass), level with a wall, below a ceiling (its own roof counts)
float2 c = (o - Cap.xy) / Cap.z;
float edge = max(abs(c.x), abs(c.y));
if (edge > 0.46) return 1.0;
float sum = 0.0, wsum = 0.0;
[unroll] for (int d = 0; d < 8; ++d)
{
    float a = (d + 0.5) * 0.785398;
    float2 dir = float2(cos(a), sin(a));
    float w = lerp(1.0, saturate(dot(dir, n2)), slope) + 1e-3;
    float h = 0.0;
    [unroll] for (int s = 0; s < 4; ++s)
    {
        float dist = 40.0 * pow(2.5, s);
        float2 at = o + dir * dist;
        float2 uv = float2((at.y - Cap.y) / Cap.z + 0.5, -(at.x - Cap.x) / Cap.z + 0.5);
        float top = Cap.w - Texture2DSampleLevel(Sky, SkySampler, uv, 0).r;
        h = max(h, (top - z) / dist);
    }
    sum += w / (1.0 + h * h);
    wsum += w;
}
float vis = sum / wsum;
float ao = lerp(sqrt(vis), vis, saturate(0.5 + 0.5 * N.z));
ao = max(lerp(1.0, ao, Occ.x), Occ.y);
// Fade to open sky towards the capture's edge.
return lerp(ao, 1.0, smoothstep(0.38, 0.46, edge));"""


def share_across_outputs(node, name, variables):
    """Declare HLSL globals (Variables, 'static ...;' code) that this Custom node can write or read. For single-layer water:
    the engine compiles each input of its water output node on its own, with a copy of every node behind it, so a value
    that costs texture reads would be read again for each. The surface's own attributes are always evaluated first
    (BasePassPixelShader.usf: CalcMaterialParameters, then EvaluateWaterVolumeLighting), so their nodes leave it in a global
    and the water output's nodes pick it up. (The engine writes a node's defines out before its function, once per name:
    the only way to put a declaration there.)"""
    d = unreal.CustomDefine()
    d.set_editor_property('define_name', name)
    d.set_editor_property('define_value', '1\n' + variables)
    node.set_editor_property('additional_defines', [d])


def add_sky_occlusion(m, code=SKY_OCCLUSION):
    """Ambient occlusion from the roof capture (SKY_OCCLUSION). Returns its node."""
    node = custom(m, 0, 1100, code, ['N', 'P', 'Cap', 'Sky', 'Occ'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(expr(m, unreal.MaterialExpressionVertexNormalWS, -300, 1150), '', node, 'N')
    link(expr(m, unreal.MaterialExpressionWorldPosition, -300, 1200), '', node, 'P')
    for pin, name, dy in (('Cap', 'SkyCapture', 1250), ('Occ', 'SkyOcclusion', 1300)):
        c = expr(m, unreal.MaterialExpressionCollectionParameter, -300, dy, collection=WEATHER_MPC)
        c.set_editor_property('parameter_name', name)
        link(c, '', node, pin)
    link(expr(m, unreal.MaterialExpressionTextureObject, -300, 1350, texture=SKY_DEPTH), '', node, 'Sky')
    MEL.connect_material_property(node, '', unreal.MaterialProperty.MP_AMBIENT_OCCLUSION)
    return node


def add_look(m, base, normal, normal_out, factor, look):
    """The look push (LOOK_*) on a surface's colour and normal: Factor = LOOK_FACTOR's node, Look = 'LookLand' or
    'LookObject'. Returns (colour node, normal node, normal pin)."""
    c = expr(m, unreal.MaterialExpressionCollectionParameter, -450, -500, collection=WEATHER_MPC)
    c.set_editor_property('parameter_name', look)
    sat = expr(m, unreal.MaterialExpressionComponentMask, -350, -500, r=False, g=False, b=False, a=True) if look == 'LookLand' \
        else expr(m, unreal.MaterialExpressionComponentMask, -350, -500, r=False, g=False, b=True, a=False)
    link(c, '', sat, '')
    k = expr(m, unreal.MaterialExpressionComponentMask, -350, -450, r=True, g=False, b=False, a=False)
    link(c, '', k, '')
    color = custom(m, -200, -400, LOOK_COLOR, ['Base', 'F', 'Sat'])
    link(base, '', color, 'Base')
    link(factor, '', color, 'F')
    link(sat, '', color, 'Sat')
    n = custom(m, -200, 250, LOOK_NORMAL, ['TN', 'K'])
    link(normal, normal_out, n, 'TN')
    link(k, '', n, 'K')
    return color, n, ''


def look_factor(m, d, d_out, low, low_out, look):
    """LOOK_FACTOR's node from a colour sample and its blurred self, with the contrast from Look's G."""
    c = expr(m, unreal.MaterialExpressionCollectionParameter, -650, -650, collection=WEATHER_MPC)
    c.set_editor_property('parameter_name', look)
    k = expr(m, unreal.MaterialExpressionComponentMask, -550, -650, r=False, g=True, b=False, a=False)
    link(c, '', k, '')
    f = custom(m, -450, -600, LOOK_FACTOR, ['D', 'Low', 'K'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(d, d_out, f, 'D')
    link(low, low_out, f, 'Low')
    link(k, '', f, 'K')
    return f


def add_surface_weather(m, base, rough, normal, normal_out='RGB', foliage=False, spec=None, soft=None):
    """Weather on a surface: Base, Rough and the tangent-space Normal through SURFACE_WEATHER_*; connects base colour,
    roughness and normal, and specular when given Spec (node, output pin). Foliage takes snow in clumps. Soft: a node
    saying how soft the ground is (prints show in wet soft ground); else the SoftGround parameter (UCEAssetCache)."""
    pins = ['Base', 'Rough', 'TN', 'N', 'P', 'S', 'Cap', 'Sky', 'Drift', 'Time', 'Fol', 'Own', 'Pr', 'PrC', 'Soft'] + (['Spec'] if spec is not None else [])
    color = custom(m, 0, -200, SURFACE_WEATHER_COLOR, pins, output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    norm = custom(m, 0, 200, SURFACE_WEATHER_NORMAL, pins)
    nodes = [(color, -200), (norm, 200)]
    if spec is not None:
        specular = custom(m, 0, 700, SURFACE_WEATHER_SPECULAR, pins, output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        nodes.append((specular, 700))
    for node, y in nodes:
        if spec is not None:
            link(spec[0], spec[1], node, 'Spec')
        link(base, '', node, 'Base')
        link(rough, '', node, 'Rough')
        link(normal, normal_out, node, 'TN')
        link(expr(m, unreal.MaterialExpressionVertexNormalWS, -300, y + 50), '', node, 'N')
        link(expr(m, unreal.MaterialExpressionWorldPosition, -300, y + 100), '', node, 'P')
        for pin, name, dy in (('S', 'Surface', 150), ('Cap', 'SkyCapture', 200), ('Drift', 'Drift', 250), ('PrC', 'Prints', 500)):
            c = expr(m, unreal.MaterialExpressionCollectionParameter, -300, y + dy, collection=WEATHER_MPC)
            c.set_editor_property('parameter_name', name)
            link(c, '', node, pin)
        link(expr(m, unreal.MaterialExpressionTextureObject, -300, y + 300, texture=SKY_DEPTH), '', node, 'Sky')
        link(expr(m, unreal.MaterialExpressionTextureObject, -300, y + 550, texture=PRINTS), '', node, 'Pr')
        link(expr(m, unreal.MaterialExpressionTime, -300, y + 350), '', node, 'Time')
        link(expr(m, unreal.MaterialExpressionConstant, -300, y + 400, r=1.0 if foliage else 0.0), '', node, 'Fol')
        # Soft ground: the terrain by its layers' textures; placed ground (litter, dirt patches) by its own.
        if soft is not None:
            link(soft, '', node, 'Soft')
        else:
            link(expr(m, unreal.MaterialExpressionScalarParameter, -300, y + 600, parameter_name='SoftGround', default_value=0.0), '', node, 'Soft')
        own = expr(m, unreal.MaterialExpressionScalarParameter, -300, y + 450, parameter_name='OwnSnow', default_value=0.0,
                   use_custom_primitive_data=True, primitive_data_index=0)
        link(own, '', node, 'Own')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, 200, -250, r=True, g=True, b=True, a=False)
    alpha = expr(m, unreal.MaterialExpressionComponentMask, 200, -150, r=False, g=False, b=False, a=True)
    link(color, '', rgb, '')
    link(color, '', alpha, '')
    MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_BASE_COLOR)
    MEL.connect_material_property(alpha, '', unreal.MaterialProperty.MP_ROUGHNESS)
    MEL.connect_material_property(norm, '', unreal.MaterialProperty.MP_NORMAL)
    if spec is not None:
        MEL.connect_material_property(specular, '', unreal.MaterialProperty.MP_SPECULAR)
    add_sky_occlusion(m)
    return rgb


def add_wind(m, base):
    """Wind WPO on top of Base (the existing world position offset)."""
    node = custom(m, -300, 900, WIND, ['Base', 'W', 'P', 'O', 'N', 'Wind', 'Cam', 'Time', 'World', 'OW'])
    world = expr(m, unreal.MaterialExpressionCollectionParameter, -600, 1500, collection=WEATHER_MPC)
    world.set_editor_property('parameter_name', 'World')
    link(world, '', node, 'World')
    # The object's (instance's) origin in camera-relative (translated world) space.
    origin = expr(m, unreal.MaterialExpressionTransformPosition, -600, 1050,
                  transform_source_type=unreal.MaterialPositionTransformSource.TRANSFORMPOSSOURCE_LOCAL,
                  transform_type=unreal.MaterialPositionTransformSource.TRANSFORMPOSSOURCE_TRANSLATED_WORLD)
    link(expr(m, unreal.MaterialExpressionConstant3Vector, -800, 1050, constant=unreal.LinearColor(0, 0, 0, 1)), '', origin, '')
    link(origin, '', node, 'O')
    # The same origin in absolute world space (for choices that must not move with the camera).
    origin_world = expr(m, unreal.MaterialExpressionTransformPosition, -600, 1600,
                        transform_source_type=unreal.MaterialPositionTransformSource.TRANSFORMPOSSOURCE_LOCAL,
                        transform_type=unreal.MaterialPositionTransformSource.TRANSFORMPOSSOURCE_WORLD)
    link(expr(m, unreal.MaterialExpressionConstant3Vector, -800, 1600, constant=unreal.LinearColor(0, 0, 0, 1)), '', origin_world, '')
    link(origin_world, '', node, 'OW')
    link(base, '', node, 'Base')
    link(expr(m, unreal.MaterialExpressionTextureCoordinate, -600, 900, coordinate_index=1), '', node, 'W')
    link(expr(m, unreal.MaterialExpressionWorldPosition, -600, 1000,
              world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE_NO_OFFSETS), '', node, 'P')
    link(expr(m, unreal.MaterialExpressionVertexNormalWS, -600, 1100), '', node, 'N')
    for i, name in enumerate(('Wind', 'WindCamera')):
        c = expr(m, unreal.MaterialExpressionCollectionParameter, -600, 1200 + 100 * i, collection=WIND_MPC)
        c.set_editor_property('parameter_name', name)
        link(c, '', node, 'Wind' if name == 'Wind' else 'Cam')
    link(expr(m, unreal.MaterialExpressionTime, -600, 1400), '', node, 'Time')
    return node


# Remap.x: 0 none; 1 hair (brightness across, the hair colour's row down); 2 an object's palette (BGSM greyscale to
# palette: the diffuse's green across, row Remap.y - (1 - vertex red) down, the palette's colour as it is).
HAIR_UV = """if (Remap.x > 1.5) return float2(clamp(D.g, 0.01, 0.99), clamp(Remap.y - (1.0 - VC.r), 0.01, 0.99));
float g = clamp(dot(D, float3(0.3333, 0.3333, 0.3334)), 0.01, 0.99);
return float2(g, Remap.y);"""
HAIR = """float3 c = Remap.x > 1.5 ? L : (Remap.x < 0.5 ? D : L) * VC.rgb;
// Skin tone (SkinTint: sRGB colour, A = strength): darkens the skin by the colour, in stored (gamma) values as the
// face's tint layers do (see TINT_LAYER, blend 3).
if (Skin.a > 0)
{
    float3 b = pow(saturate(c), 1.0 / 2.2);
    c = pow(lerp(b, b * Skin.rgb, Skin.a), 2.2);
}
return c;"""

# A face tint layer drawn over the face texture so far (Base) into a render target: Layer is a grey mask (R) coloured
# by LayerColor, or a detail texture (Info.z = 1) with its own colour and alpha times LayerColor. Info = (amount, blend:
# 0 default, 1 multiply, 2 overlay, 3 "soft light", 4 hard light, detail, layer decoded from sRGB). Blends work on
# stored (gamma) values, as the game's textures and colours are. Blend 3 (soft light) is what lip colours, blush,
# scars, blemishes and freckles use: mid-grey leaves the face as it is. Skin tones are blend 3 in the records too, but
# they're drawn as a multiply (CEAppearance), as the body's SkinTint is, so face and body match.
TINT_LAYER = """float3 b = pow(saturate(B.rgb), 1.0 / 2.2);
float3 lr = Info.w > 0.5 ? pow(saturate(L.rgb), 1.0 / 2.2) : L.rgb;
float3 c;
float a;
if (Info.z > 0.5) { c = lr * Col.rgb; a = L.a; }
else { c = Col.rgb; a = lr.r; }
a = saturate(a * Info.x);
int op = (int)round(Info.y);
float3 lo = 2 * b * c;
float3 hi = 1 - 2 * (1 - b) * (1 - c);
float3 r = c;
if (op == 1) r = b * c;
else if (op == 2) r = lerp(hi, lo, step(b, 0.5));
else if (op == 3) r = (1 - 2 * c) * b * b + 2 * c * b; // soft light: mid-grey leaves the face as it is
else if (op == 4) r = lerp(hi, lo, step(c, 0.5));
return pow(saturate(lerp(b, r, a)), 2.2);"""


def make_tint_layer():
    m = fresh('M_CE_TintLayer', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('used_with_static_lighting', False)
    uv = expr(m, unreal.MaterialExpressionTextureCoordinate, -900, 0, coordinate_index=0)
    base = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -200, parameter_name='Base',
                texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    layer = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 100, parameter_name='Layer',
                 texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    link(uv, '', base, 'UVs')
    link(uv, '', layer, 'UVs')
    col = expr(m, unreal.MaterialExpressionVectorParameter, -600, 400, parameter_name='LayerColor',
               default_value=unreal.LinearColor(1, 1, 1, 1))
    info = expr(m, unreal.MaterialExpressionVectorParameter, -600, 550, parameter_name='LayerInfo',
                default_value=unreal.LinearColor(0, 0, 0, 0))
    out = custom(m, -300, 0, TINT_LAYER, ['B', 'L', 'Col', 'Info'])
    link(base, 'RGBA', out, 'B')
    link(layer, 'RGBA', out, 'L')
    link(col, 'RGBA', out, 'Col')
    link(info, 'RGBA', out, 'Info')
    MEL.connect_material_property(out, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# Skin overlays (tattoos and the like, LooksMenu's): their texture over the skin, lit like it. UVTransform moves (xy) and
# scales (zw) the texture; outside 0-1 there's nothing (a moved tattoo doesn't repeat). Tint multiplies the colour and,
# in A, the opacity.
OVERLAY_UV = "return UV * Xf.zw + Xf.xy;"
OVERLAY_COLOR = "return D.rgb * Tint.rgb;"
OVERLAY_OPACITY = """float inside = all(UV >= 0) && all(UV <= 1) ? 1 : 0;
return D.a * Tint.a * inside;"""


def make_decal():
    """M_CE_Decal: impact marks (bullet holes): a deferred decal of a texture set's diffuse (its alpha the mark's
    shape) and normal."""
    m = fresh('M_CE_Decal', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('material_domain', unreal.MaterialDomain.MD_DEFERRED_DECAL)
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_TRANSLUCENT)
    diffuse = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -200, parameter_name='Diffuse',
                   texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    normal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 150, parameter_name='Normal',
                  texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
    # One cell of the texture: the game's decal textures are sheets of 2x2 marks, one picked per mark (SubUV: the
    # cell's scale in xy, its offset in zw; the whole texture by default).
    uv = custom(m, -900, 0, 'return UV * Sub.xy + Sub.zw;', ['UV', 'Sub'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(expr(m, unreal.MaterialExpressionTextureCoordinate, -1100, 0), '', uv, 'UV')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -1100, 150, parameter_name='SubUV',
              default_value=unreal.LinearColor(1, 1, 0, 0)), 'RGBA', uv, 'Sub')
    link(uv, '', diffuse, 'UVs')
    link(uv, '', normal, 'UVs')
    opacity = expr(m, unreal.MaterialExpressionMultiply, -250, 0)
    link(diffuse, 'A', opacity, 'A')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -600, 450, parameter_name='Opacity', default_value=1.0), '', opacity, 'B')
    MEL.connect_material_property(diffuse, 'RGB', unreal.MaterialProperty.MP_BASE_COLOR)
    MEL.connect_material_property(opacity, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.connect_material_property(normal, 'RGB', unreal.MaterialProperty.MP_NORMAL)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, -250, 250, r=0.75), '', unreal.MaterialProperty.MP_ROUGHNESS)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


def make_overlay():
    m = fresh('M_CE_Overlay', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_TRANSLUCENT)
    m.set_editor_property('used_with_skeletal_mesh', True)
    m.set_editor_property('used_with_static_lighting', False)
    m.set_editor_property('translucency_lighting_mode', unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING)
    uv = custom(m, -900, 0, OVERLAY_UV, ['UV', 'Xf'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(expr(m, unreal.MaterialExpressionTextureCoordinate, -1100, 0), '', uv, 'UV')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -1100, 150, parameter_name='UVTransform',
              default_value=unreal.LinearColor(0, 0, 1, 1)), 'RGBA', uv, 'Xf')
    diffuse = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -300, parameter_name='Diffuse',
                   texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    normal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 0, parameter_name='Normal',
                  texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
    link(uv, '', diffuse, 'UVs')
    link(uv, '', normal, 'UVs')
    tint = expr(m, unreal.MaterialExpressionVectorParameter, -600, 300, parameter_name='Tint',
                default_value=unreal.LinearColor(1, 1, 1, 1))
    color = custom(m, -300, -300, OVERLAY_COLOR, ['D', 'Tint'])
    link(diffuse, 'RGBA', color, 'D')
    link(tint, 'RGBA', color, 'Tint')
    opacity = custom(m, -300, -100, OVERLAY_OPACITY, ['D', 'Tint', 'UV'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(diffuse, 'RGBA', opacity, 'D')
    link(tint, 'RGBA', opacity, 'Tint')
    link(uv, '', opacity, 'UV')
    MEL.connect_material_property(color, '', unreal.MaterialProperty.MP_BASE_COLOR)
    MEL.connect_material_property(opacity, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.connect_material_property(normal, 'RGB', unreal.MaterialProperty.MP_NORMAL)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, -300, 200, r=0.6), '', unreal.MaterialProperty.MP_ROUGHNESS)
    # Lifted a little off the skin along the normal, so it doesn't fight it for depth.
    decal = expr(m, unreal.MaterialExpressionScalarParameter, -600, 600, parameter_name='DecalOffset', default_value=0.03)
    lift = expr(m, unreal.MaterialExpressionMultiply, -300, 650)
    link(expr(m, unreal.MaterialExpressionVertexNormalWS, -600, 700), '', lift, 'A')
    link(decal, '', lift, 'B')
    MEL.connect_material_property(lift, '', unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


def make_pore_texture():
    """A tiling normal map of skin pores and fine creases (no such texture ships with the game), written as a PNG and
    imported as T_CE_SkinPores."""
    import os, random, struct, zlib, math, tempfile
    path = FOLDER + '/T_CE_SkinPores'
    existing = unreal.load_asset(path)
    if existing:
        return existing
    size = 512
    rnd = random.Random(1234)
    h = [0.0] * (size * size)
    # Pores: small soft pits, scattered with a little clumping; a few larger ones.
    for _ in range(9000):
        cx, cy = rnd.random() * size, rnd.random() * size
        r = rnd.uniform(0.9, 1.8) if rnd.random() > 0.05 else rnd.uniform(2.0, 3.0)
        depth = rnd.uniform(0.6, 1.0)
        reach = int(r * 2) + 1
        for dy in range(-reach, reach + 1):
            for dx in range(-reach, reach + 1):
                x, y = int(cx) + dx, int(cy) + dy
                d2 = ((x + 0.5 - cx) ** 2 + (y + 0.5 - cy) ** 2) / (r * r)
                if d2 < 4.0:
                    h[(y % size) * size + (x % size)] -= depth * math.exp(-d2 * 1.5)
    # Fine creases: long thin shallow grooves along two loose directions (as skin's cross-hatched lines).
    for _ in range(700):
        x, y = rnd.random() * size, rnd.random() * size
        a = rnd.choice((0.6, 2.2)) + rnd.uniform(-0.35, 0.35)
        for _ in range(rnd.randint(10, 40)):
            x += math.cos(a); y += math.sin(a); a += rnd.uniform(-0.15, 0.15)
            for o in (-1, 0, 1):
                i = (int(y + o * math.cos(a)) % size) * size + (int(x - o * math.sin(a)) % size)
                h[i] -= 0.25 * (1.0 if o == 0 else 0.4)
    rows = []
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            hx = h[y * size + (x + 1) % size] - h[y * size + (x - 1) % size]
            hy = h[((y + 1) % size) * size + x] - h[((y - 1) % size) * size + x]
            nx, ny, nz = -hx * 0.8, -hy * 0.8, 1.0
            l = math.sqrt(nx * nx + ny * ny + nz * nz)
            row += bytes((int((nx / l * 0.5 + 0.5) * 255), int((ny / l * 0.5 + 0.5) * 255), int((nz / l * 0.5 + 0.5) * 255)))
        rows.append(bytes(row))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 2, 0, 0, 0)) \
        + chunk(b'IDAT', zlib.compress(b''.join(rows), 9)) + chunk(b'IEND', b'')
    file = os.path.join(tempfile.gettempdir(), 'T_CE_SkinPores.png')
    with open(file, 'wb') as f:
        f.write(png)
    task = unreal.AssetImportTask()
    task.set_editor_property('filename', file)
    task.set_editor_property('destination_path', FOLDER)
    task.set_editor_property('destination_name', 'T_CE_SkinPores')
    task.set_editor_property('automated', True)
    task.set_editor_property('replace_existing', True)
    task.set_editor_property('save', False)
    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
    t = unreal.load_asset(path)
    t.set_editor_property('compression_settings', unreal.TextureCompressionSettings.TC_NORMALMAP)
    t.set_editor_property('srgb', False)
    save(t)
    return t


def make_skin_profile():
    """SP_CE_Skin: the engine's default (skin) Burley scattering."""
    path = FOLDER + '/SP_CE_Skin'
    p = unreal.load_asset(path)
    if not p:  # kept between runs (materials point at it); its settings are set again below
        p = unreal.AssetToolsHelpers.get_asset_tools().create_asset('SP_CE_Skin', FOLDER, unreal.SubsurfaceProfile, unreal.SubsurfaceProfileFactory())
    # The engine's own defaults are measured skin (Burley, per-channel mean free path, two specular lobes); only the
    # light through thin parts is warmed a little.
    s = unreal.SubsurfaceProfileStruct()
    p.set_editor_property('settings', s)
    save(p)
    return p


SKIN_NORMAL = """// Tangent-space normals (unpacked): the surface's, the face's wrinkles (weighted) and tiling pores (weighted), joined
// by reoriented normal mapping.
float3 n = N;
float3 add[2] = { normalize(lerp(float3(0, 0, 1), W, saturate(Wt))), normalize(lerp(float3(0, 0, 1), Po, saturate(PoS))) };
for (int i = 0; i < 2; i++)
{
    float3 t = n + float3(0, 0, 1);
    float3 u = add[i] * float3(-1, -1, 1);
    n = normalize(t * dot(t, u) / t.z - u);
}
return n;"""
SKIN_ROUGH = "return clamp(1.0 - G * Smooth, 0.32, 0.85);"
SKIN_SPEC = "return saturate(0.22 + 0.28 * saturate(R * Mult));"


# Light through a leaf: its colour, more saturated (the light crosses it, not bounces off it) and a little warmer.
LEAF_BACKLIGHT = """float3 c = saturate(B);
float l = dot(c, float3(0.3, 0.59, 0.11));
float3 sat = saturate(lerp(l.xxx, c, 1.5));
return sat * sat * float3(1.25, 1.05, 0.7) * 1.6 * K;"""


def make(name, blend, two_sided, lod=False, wind=False, skin=False, eye=False):
    m = fresh(name, unreal.Material, unreal.MaterialFactoryNew())
    if skin:
        m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_SUBSURFACE_PROFILE)
        m.set_editor_property('subsurface_profile', SKIN_PROFILE)

    base_blend = blend
    if lod:
        blend = unreal.BlendMode.BLEND_MASKED
    m.set_editor_property('blend_mode', blend)
    m.set_editor_property('two_sided', two_sided)
    m.set_editor_property('used_with_instanced_static_meshes', True)
    m.set_editor_property('used_with_skeletal_mesh', True)  # actors' bodies and clothes
    m.set_editor_property('used_with_static_lighting', False)
    if blend == unreal.BlendMode.BLEND_TRANSLUCENT:
        m.set_editor_property('translucency_lighting_mode', unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING)

    # Clamped texture axes (the material's tile flags): keep UVs inside the texture, as a clamping sampler would.
    uv_raw = uv_chain(m)
    final_uv = custom(m, -750, 0, 'return lerp(UV, clamp(UV, 0.0005, 0.9995), Clamp.xy);', ['UV', 'Clamp'],
                      output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(uv_raw, '', final_uv, 'UV')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -950, 300, parameter_name='UVClamp',
              default_value=unreal.LinearColor(0, 0, 0, 0)), '', final_uv, 'Clamp')

    diffuse = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -300, parameter_name='Diffuse',
                   texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    normal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 0, parameter_name='Normal',
                  texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
    spec = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 300, parameter_name='SmoothSpec',
                texture=MASKS, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_MASKS)
    for t in (diffuse, normal, spec):
        link(final_uv, '', t, 'UVs')

    vcolor = expr(m, unreal.MaterialExpressionVertexColor, -600, -500)
    # Hair colour: the game's hair textures are grey, coloured through a gradient lookup (HairLUT): across by the
    # texture's brightness, down by the colour's remap index. HairRemap = (on, row); off for everything else.
    # The lookup is an ordinary colour sample (so it's decoded from sRGB like every other colour texture).
    remap = expr(m, unreal.MaterialExpressionVectorParameter, -900, -1300, parameter_name='HairRemap',
                 default_value=unreal.LinearColor(0, 0, 0, 0))
    lut_uv = custom(m, -750, -1200, HAIR_UV, ['D', 'Remap', 'VC'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(diffuse, 'RGB', lut_uv, 'D')
    link(remap, '', lut_uv, 'Remap')
    link(vcolor, '', lut_uv, 'VC')
    lut = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -1200, parameter_name='HairLUT',
               texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    link(lut_uv, '', lut, 'UVs')
    base = custom(m, -300, -350, HAIR, ['D', 'VC', 'Remap', 'L', 'Skin'])
    link(expr(m, unreal.MaterialExpressionVectorParameter, -600, -1400, parameter_name='SkinTint',
              default_value=unreal.LinearColor(1, 1, 1, 0)), 'RGBA', base, 'Skin')
    link(diffuse, 'RGB', base, 'D')
    link(vcolor, '', base, 'VC')
    link(remap, '', base, 'Remap')
    link(lut, 'RGB', base, 'L')
    # The material file's smoothness and specular multipliers scale the gloss and specular maps (1: as the maps have
    # them; NIF-only shaders keep 1).
    smooth = expr(m, unreal.MaterialExpressionScalarParameter, -600, 450, parameter_name='SmoothScale', default_value=1.0)
    mult = expr(m, unreal.MaterialExpressionScalarParameter, -600, 500, parameter_name='SpecularScale', default_value=1.0)
    # The game's gloss is a specular power (Blinn-Phong, 2^(11 g)), not a linear smoothness: through Beckmann's width
    # sqrt(2 / (p + 2)) to Unreal's roughness (its square root). Read straight as 1 - gloss, glossy cloth (mods' suits
    # at smoothness x1.5..x15) turned into mirrors that showed the sunlit ground pale on every fold.
    rough = custom(m, -300, 350, "float g = saturate(G * Smooth); return sqrt(sqrt(2.0 / (exp2(11.0 * g) + 2.0)));", ['G', 'Smooth'],
                   output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(spec, 'G', rough, 'G')
    link(smooth, '', rough, 'Smooth')
    spec_scaled = custom(m, -300, 420, "return saturate(R * Mult);", ['R', 'Mult'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(spec, 'R', spec_scaled, 'R')
    link(mult, '', spec_scaled, 'Mult')
    normal_node, normal_pin, spec_in = normal, 'RGB', (spec_scaled, '')
    if skin or eye:
        rough = custom(m, -300, 350, SKIN_ROUGH if skin else "return clamp(0.35 - G * Smooth * 0.3, 0.05, 0.3);", ['G', 'Smooth'],
                       output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        link(spec, 'G', rough, 'G')
        link(smooth, '', rough, 'Smooth')
        spec_node = custom(m, -300, 450, SKIN_SPEC if skin else "return saturate(0.5 + 0.3 * saturate(R * Mult));", ['R', 'Mult'],
                           output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        link(spec, 'R', spec_node, 'R')
        link(mult, '', spec_node, 'Mult')
        spec_in = (spec_node, '')
    if skin:
        wrinkles = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -900, 100, parameter_name='Wrinkles',
                        texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
        link(final_uv, '', wrinkles, 'UVs')
        tiled = expr(m, unreal.MaterialExpressionMultiply, -1000, 200)
        link(final_uv, '', tiled, 'A')
        link(expr(m, unreal.MaterialExpressionScalarParameter, -1150, 250, parameter_name='PoreTiling', default_value=14.0), '', tiled, 'B')
        pores = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -900, 200, parameter_name='Pores',
                     texture=PORES, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
        link(tiled, '', pores, 'UVs')
        blended = custom(m, -500, 100, SKIN_NORMAL, ['N', 'W', 'Wt', 'Po', 'PoS'])
        link(normal, 'RGB', blended, 'N')
        link(wrinkles, 'RGB', blended, 'W')
        link(expr(m, unreal.MaterialExpressionScalarParameter, -900, 150, parameter_name='WrinkleWeight', default_value=0.0), '', blended, 'Wt')
        link(pores, 'RGB', blended, 'Po')
        link(expr(m, unreal.MaterialExpressionScalarParameter, -900, 250, parameter_name='PoreStrength', default_value=0.35), '', blended, 'PoS')
        normal_node, normal_pin = blended, ''
        # Opacity, under Subsurface Profile shading: how far the light spreads.
        MEL.connect_material_property(expr(m, unreal.MaterialExpressionScalarParameter, -300, 800, parameter_name='Scatter', default_value=1.0),
                                      '', unreal.MaterialProperty.MP_OPACITY)
    # Alpha-tested cards (leaves, brush, LOD trees) take snow in clumps like foliage: as flat cards they'd otherwise
    # read as walls into the wind and go solid white.
    # Environment-mapped surfaces (the material file's cubemap shine, which the game adds over the diffuse): metallic
    # where the specular map is bright - a mirror's clean glass wholly, its grime and cracks not (their low gloss, in
    # the roughness, dulls them too) - and as a metal, its reflection the colour of clean silver rather than the grime
    # the diffuse texture paints.
    if not (skin or eye or lod):
        env = expr(m, unreal.MaterialExpressionScalarParameter, -600, 1300, parameter_name='EnvMetal', default_value=0.0)
        metal = custom(m, -300, 1300, "return saturate(Env * saturate(R * 1.25));", ['Env', 'R'],
                       output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        link(env, '', metal, 'Env')
        link(spec, 'R', metal, 'R')
        MEL.connect_material_property(metal, '', unreal.MaterialProperty.MP_METALLIC)
        # (Towards the colour of its cube map - the game adds that - so a dark gun's "dark grey metal" shine keeps it
        # dark; clean silver for a mirror.)
        tint = expr(m, unreal.MaterialExpressionVectorParameter, -600, 1400, parameter_name='EnvTint',
                    default_value=unreal.LinearColor(0.9, 0.9, 0.9, 1))
        silvered = custom(m, -150, -350, "return lerp(B, T, M);", ['B', 'T', 'M'])
        link(base, '', silvered, 'B')
        link(tint, '', silvered, 'T')
        link(metal, '', silvered, 'M')
        base = silvered
        # The game's gloss drives its own specular power, broader than this roughness: clean metal (a mirror's glass)
        # is drawn near polished (a planar reflection shows only below 0.3), grime keeps its roughness.
        polished = custom(m, -150, 450, "return lerp(Rough, min(Rough, 0.04 + Rough * 0.15), M);", ['Rough', 'M'],
                          output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        link(rough, '', polished, 'Rough')
        link(metal, '', polished, 'M')
        rough = polished
    if not (skin or eye or lod):
        low = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -150, parameter_name='Diffuse',
                   texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
        low.set_editor_property('mip_value_mode', unreal.TextureMipValueMode.TMVM_MIP_BIAS)
        low.set_editor_property('const_mip_value', 5)
        link(final_uv, '', low, 'UVs')
        base, normal_node, normal_pin = add_look(m, base, normal_node, normal_pin, look_factor(m, diffuse, 'RGB', low, 'RGB', 'LookObject'), 'LookObject')
    # Specular anti-aliasing: where the normal map turns faster than a pixel can show, the highlight is widened
    # instead of breaking into single-pixel sun glints (glossy cloth folds sparkled white at noon).
    aa = custom(m, -100, 350, SPECULAR_AA, ['R', 'TN'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(rough, '', aa, 'R')
    link(normal_node, normal_pin, aa, 'TN')
    rough = aa
    lit_base = add_surface_weather(m, base, rough, normal_node, normal_out=normal_pin, foliage=wind or base_blend == unreal.BlendMode.BLEND_MASKED, spec=spec_in)
    # Leaves (alpha-cut cards that move in the wind): sunlight shows through them, deepened and warmed as it is
    # through a leaf (Backlight: how much; 0 = none). Bark and trunks (opaque) stay solid.
    if wind and base_blend == unreal.BlendMode.BLEND_MASKED and not lod:
        m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_TWO_SIDED_FOLIAGE)
        through = custom(m, 400, -250, LEAF_BACKLIGHT, ['B', 'K'])
        link(lit_base, '', through, 'B')
        link(expr(m, unreal.MaterialExpressionScalarParameter, 200, -100, parameter_name='Backlight', default_value=1.0), '', through, 'K')
        MEL.connect_material_property(through, '', unreal.MaterialProperty.MP_SUBSURFACE_COLOR)

    # Emissive (light fixtures, screens, signs) = glow map * Emissive colour (colour times multiplier; black = none),
    # relative to the current exposure like effect surfaces, so a lamp looks as bright as in the game at any exposure.
    glow = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 900, parameter_name='Glow',
                texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    link(final_uv, '', glow, 'UVs')
    emissive = expr(m, unreal.MaterialExpressionVectorParameter, -600, 1150, parameter_name='Emissive',
                    default_value=unreal.LinearColor(0, 0, 0, 1))
    lit = expr(m, unreal.MaterialExpressionMultiply, -400, 1000)
    link(glow, 'RGB', lit, 'A')
    link(emissive, '', lit, 'B')
    exposure = expr(m, unreal.MaterialExpressionEyeAdaptation, -400, 1150)
    relative = expr(m, unreal.MaterialExpressionDivide, -250, 1000)
    link(lit, '', relative, 'A')
    link(exposure, '', relative, 'B')
    MEL.connect_material_property(relative, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    # World position offset = vertex normal * DecalOffset.
    decal = expr(m, unreal.MaterialExpressionScalarParameter, -600, 600, parameter_name='DecalOffset', default_value=0.0)
    vnormal = expr(m, unreal.MaterialExpressionVertexNormalWS, -600, 700)
    lift = expr(m, unreal.MaterialExpressionMultiply, -300, 650)
    link(vnormal, '', lift, 'A')
    link(decal, '', lift, 'B')
    MEL.connect_material_property(add_wind(m, lift) if wind else lift, '', unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)

    if blend == unreal.BlendMode.BLEND_MASKED:
        mask = None
        if base_blend == unreal.BlendMode.BLEND_MASKED:
            # Opacity mask = alpha - threshold + 0.5, clipped at 0.5.
            threshold = expr(m, unreal.MaterialExpressionScalarParameter, -600, -650, parameter_name='AlphaThreshold', default_value=0.5)
            sub = expr(m, unreal.MaterialExpressionSubtract, -300, -650)
            # The alpha tested is the texture's times the vertex colour's alpha where VertexAlphaCut is 1 (the game's:
            # leaf piles fade their edges into the ground with it), the texture's alone where it's 0.
            cut = expr(m, unreal.MaterialExpressionScalarParameter, -750, -750, parameter_name='VertexAlphaCut', default_value=0.0)
            vertex_alpha = expr(m, unreal.MaterialExpressionLinearInterpolate, -600, -750, const_a=1.0)
            link(vcolor, 'A', vertex_alpha, 'B')
            link(cut, '', vertex_alpha, 'Alpha')
            alpha = expr(m, unreal.MaterialExpressionMultiply, -450, -700)
            link(diffuse, 'A', alpha, 'A')
            link(vertex_alpha, '', alpha, 'B')
            link(alpha, '', sub, 'A')
            link(threshold, '', sub, 'B')
            mask = expr(m, unreal.MaterialExpressionAdd, -150, -650, const_b=0.5)
            link(sub, '', mask, 'A')
        if lod:
            keep = custom(m, -300, -900, LOD_KEEP, ['W', 'Info', 'Mask'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
            link(expr(m, unreal.MaterialExpressionWorldPosition, -600, -1000), '', keep, 'W')
            link(expr(m, unreal.MaterialExpressionVectorParameter, -600, -900, parameter_name='MaskInfo',
                      default_value=unreal.LinearColor(0, 0, 1, 1)), 'RGBA', keep, 'Info')
            link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -600, -800, parameter_name='LoadedCells',
                      texture=MASKS), '', keep, 'Mask')
            if mask is None:
                mask = keep
            else:
                both = expr(m, unreal.MaterialExpressionMultiply, 0, -700)
                link(mask, '', both, 'A')
                link(keep, '', both, 'B')
                mask = both
        MEL.connect_material_property(mask, '', unreal.MaterialProperty.MP_OPACITY_MASK)
    elif blend == unreal.BlendMode.BLEND_TRANSLUCENT:
        opacity = expr(m, unreal.MaterialExpressionMultiply, -300, -650)
        link(diffuse, 'A', opacity, 'A')
        link(vcolor, 'A', opacity, 'B')
        MEL.connect_material_property(opacity, '', unreal.MaterialProperty.MP_OPACITY)

    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


FOG = """float d = SceneDepth;
// Nothing drawn here (sky, or the void outside a cell): a world weather's murk or falling snow (SkyFog) covers it,
// and low down the haze as thick as the farthest ground's fog (HorizonHaze), thinning upwards, so land and sky meet in
// one colour.
if (d > 1e7)
{
    float up = normalize(Rel).z;
    float haze = HorizonHaze * (1.0 - smoothstep(-0.02, 0.3, up));
    return lerp(Scene.rgb, FarColor.rgb, saturate(max(SkyFog, haze)));
}
float t = saturate((d - Near) / max(Far - Near, 1.0));
float f = pow(t, Power) * MaxAmount;
float3 c = lerp(NearColor.rgb, FarColor.rgb, t);
return lerp(Scene.rgb, c, f);"""


# Effect surfaces: glow plus, per surface, a share lit by the scene (lighting influence); colour from the base texture or its palette remap, times base colour and vertex
# colour; opacity optionally faded by view angle (falloff angles are cosines, start = facing).
EFFECT = """float3 c = lerp(Tex.rgb, Pal.rgb, Flags.x * (1 - Dbg.x));
// A palette alpha already includes the fade (it's the lookup's U); otherwise fade here.
float a = Flags.y * (1 - Dbg.x) > 0.5 ? Pal.a : Tex.a * Color.a * VC.a;
c *= Color.rgb * lerp(VC.rgb, 1, Dbg.y) * Flags.w;
if (Dbg.w > 0.5) return float4(Dbg.w > 1.5 ? VC.rgb : Pal.rgb, 1);
if (Dbg.z > 0.5) return float4(Env, 1);
if (Flags.z > 0.5)
{
    float ndv = abs(dot(normalize(N), normalize(V)));
    float range = Fall.x - Fall.y;
    float t = abs(range) > 1e-4 ? saturate((ndv - Fall.y) / range) : 1.0;
    a *= lerp(Fall.w, Fall.z, t);
}
// Soft effects fade out where they meet the geometry behind them.
if (Soft > 0) a *= saturate((SceneZ - PixelZ) / Soft);
return float4(c, saturate(a));"""

# The environment map's reflection direction in the cube maps' axes: the game's cube maps have the sky on their -Z face
# and the ground on +Z (read off mipblur_DefaultOutside1, CGPrewarStreet_e), so Unreal's up is their -Z; Y flips as
# the game world's does.
ENV_DIR = """float3 r = reflect(-normalize(V), normalize(N));
return float3(r.x, -r.y, -r.z);"""


def make_effect(name, additive, two_sided):
    m = fresh(name, unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_ADDITIVE if additive else unreal.BlendMode.BLEND_TRANSLUCENT)
    # Lit, so the lighting-influence share responds to the room (volume lighting, directional: the normal map's bumps
    # catch it).
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_DEFAULT_LIT)
    m.set_editor_property('translucency_lighting_mode', unreal.TranslucencyLightingMode.TLM_VOLUMETRIC_DIRECTIONAL)
    m.set_editor_property('two_sided', two_sided)
    m.set_editor_property('used_with_instanced_static_meshes', True)
    m.set_editor_property('used_with_skeletal_mesh', True)  # actors' bodies and clothes
    m.set_editor_property('used_with_static_lighting', False)
    # Clamped texture addressing (effect cards): keep UVs inside the texture on clamped axes.
    uv_raw = uv_chain(m)
    final_uv = custom(m, -700, 0, 'return lerp(UV, clamp(UV, 0.002, 0.998), Clamp.xy);', ['UV', 'Clamp'],
                      output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(uv_raw, '', final_uv, 'UV')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -900, 300, parameter_name='UVClamp',
              default_value=unreal.LinearColor(0, 0, 0, 0)), '', final_uv, 'Clamp')
    tex = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -300, parameter_name='Diffuse',
               texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    link(final_uv, '', tex, 'UVs')
    # The effect's normal map (flat when it has none): lights the lit share, and turns the falloff per pixel (the
    # edges of glass and energy shells fade by the bumps' angle to the view, not just the polygon's).
    normal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -100, parameter_name='Normal',
                  texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
    link(final_uv, '', normal, 'UVs')
    MEL.connect_material_property(normal, 'RGB', unreal.MaterialProperty.MP_NORMAL)
    normal_ws = expr(m, unreal.MaterialExpressionTransform, -300, 700,
                     transform_source_type=unreal.MaterialVectorCoordTransformSource.TRANSFORMSOURCE_TANGENT,
                     transform_type=unreal.MaterialVectorCoordTransform.TRANSFORM_WORLD)
    link(normal, 'RGB', normal_ws, '')
    camera_ws = expr(m, unreal.MaterialExpressionCameraVectorWS, 0, 850)
    # Environment map (the material's cube map, e.g. Shared/Cubemaps/ShinyGlass_e): reflected off the normal-mapped
    # surface, times the mask's red (where there is one: EnvMasked) and EnvScale (0 = none), faded with the surface.
    env_dir = custom(m, -300, 1400, ENV_DIR, ['N', 'V'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT3)
    link(normal_ws, '', env_dir, 'N')
    link(camera_ws, '', env_dir, 'V')
    env_cube = expr(m, unreal.MaterialExpressionTextureSampleParameterCube, -100, 1400, parameter_name='EnvMap',
                    texture=unreal.load_asset('/Engine/EngineResources/GrayDarkTextureCube'),
                    sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)
    link(env_dir, '', env_cube, 'UVs')
    env_mask = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -100, 1600, parameter_name='EnvMask',
                    texture=MASKS, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_MASKS)
    link(final_uv, '', env_mask, 'UVs')
    color = expr(m, unreal.MaterialExpressionVectorParameter, 0, 300, parameter_name='EffectColor',
                 default_value=unreal.LinearColor(1, 1, 1, 1))
    vcolor = expr(m, unreal.MaterialExpressionVertexColor, -150, 200)
    # Palette (greyscale-to-palette) lookup, 2D: V = the base texture's grey value, U = the fade amount
    # (material alpha x vertex alpha). Read off the game's gradient textures: colour and alpha rise down the
    # rows, and fade gradients run from transparent in the first column to opaque in the last.
    fade = expr(m, unreal.MaterialExpressionMultiply, -400, 50)
    link(color, 'A', fade, 'A')
    link(vcolor, 'A', fade, 'B')
    red = expr(m, unreal.MaterialExpressionComponentMask, -400, -100, r=True, g=False, b=False, a=False)
    link(tex, 'RGB', red, '')
    pal_uv = expr(m, unreal.MaterialExpressionAppendVector, -250, -50)
    link(fade, '', pal_uv, 'A')
    link(red, '', pal_uv, 'B')
    # Clamped: a wrapping sampler blends the opaque last column into U = 0 (fully faded), drawing bright
    # outlines along quad edges whose vertex alpha is 0.
    pal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -100, 0, parameter_name='Palette',
               texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR,
               sampler_source=unreal.SamplerSourceMode.SSM_CLAMP_WORLD_GROUP_SETTINGS)
    link(pal_uv, '', pal, 'UVs')
    tex4 = expr(m, unreal.MaterialExpressionAppendVector, -250, -350)
    link(tex, 'RGB', tex4, 'A')
    link(tex, 'A', tex4, 'B')
    pal4 = expr(m, unreal.MaterialExpressionAppendVector, 50, 0)
    link(pal, 'RGB', pal4, 'A')
    link(pal, 'A', pal4, 'B')

    # The cube maps' values are added as they are (loaded linear, like the engine's default cube): the game adds the shine
    # in display space, where decoding it to linear would leave a mid-grey sky at a tenth of its brightness.
    env = custom(m, 150, 1400, 'return Cube * lerp(1, Mask, Masked) * Scale * Fade;', ['Cube', 'Mask', 'Masked', 'Scale', 'Fade'],
                 output=unreal.CustomMaterialOutputType.CMOT_FLOAT3)
    link(env_cube, 'RGB', env, 'Cube')
    link(env_mask, 'R', env, 'Mask')
    link(expr(m, unreal.MaterialExpressionScalarParameter, 0, 1700, parameter_name='EnvMasked', default_value=0.0), '', env, 'Masked')
    link(expr(m, unreal.MaterialExpressionScalarParameter, 0, 1800, parameter_name='EnvScale', default_value=0.0), '', env, 'Scale')
    link(fade, '', env, 'Fade')
    node = custom(m, 300, -200, EFFECT, ['Tex', 'Pal', 'VC', 'Color', 'Fall', 'Flags', 'N', 'V', 'Dbg', 'Soft', 'SceneZ', 'PixelZ', 'Env'],
                  output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(env, '', node, 'Env')
    link(tex4, '', node, 'Tex')
    link(pal4, '', node, 'Pal')
    # Vector outputs default to RGB (float3); the HLSL needs float4s.
    vc_rgb = expr(m, unreal.MaterialExpressionComponentMask, 0, 150, r=True, g=True, b=True, a=False)
    link(vcolor, '', vc_rgb, '')
    vc4 = expr(m, unreal.MaterialExpressionAppendVector, 150, 200)
    link(vc_rgb, '', vc4, 'A')
    link(vcolor, 'A', vc4, 'B')
    link(vc4, '', node, 'VC')
    link(color, 'RGBA', node, 'Color')
    link(expr(m, unreal.MaterialExpressionVectorParameter, 0, 450, parameter_name='Falloff',
              default_value=unreal.LinearColor(1, 1, 1, 1)), 'RGBA', node, 'Fall')
    link(expr(m, unreal.MaterialExpressionVectorParameter, 0, 600, parameter_name='EffectFlags',
              default_value=unreal.LinearColor(0, 0, 0, 1)), 'RGBA', node, 'Flags')
    link(normal_ws, '', node, 'N')
    link(camera_ws, '', node, 'V')
    # Debugging (ce.Debug.Effects): x = no palette, y = no vertex colour, z = show the environment shine alone,
    # w = 1 show palette / 2 show vertex colour.
    link(expr(m, unreal.MaterialExpressionVectorParameter, 0, 950, parameter_name='EffectDebug',
              default_value=unreal.LinearColor(0, 0, 0, 0)), 'RGBA', node, 'Dbg')
    link(expr(m, unreal.MaterialExpressionScalarParameter, 0, 1050, parameter_name='SoftDepth', default_value=0.0), '', node, 'Soft')
    link(expr(m, unreal.MaterialExpressionSceneDepth, 0, 1150), '', node, 'SceneZ')
    link(expr(m, unreal.MaterialExpressionPixelDepth, 0, 1250), '', node, 'PixelZ')

    rgb = expr(m, unreal.MaterialExpressionComponentMask, 600, -200, r=True, g=True, b=True, a=False)
    alpha = expr(m, unreal.MaterialExpressionComponentMask, 600, 0, r=False, g=False, b=False, a=True)
    link(node, '', rgb, '')
    link(node, '', alpha, '')
    light = rgb
    if additive:
        light = expr(m, unreal.MaterialExpressionMultiply, 750, -200)
        link(rgb, '', light, 'A')
        link(alpha, '', light, 'B')
    else:
        MEL.connect_material_property(alpha, '', unreal.MaterialProperty.MP_OPACITY)
    # Split by lighting influence: the lit share becomes base colour (lit like any surface), the rest glows.
    influence = expr(m, unreal.MaterialExpressionScalarParameter, 750, 150, parameter_name='LightingInfluence', default_value=0.0)
    lit = expr(m, unreal.MaterialExpressionMultiply, 900, -50)
    link(light, '', lit, 'A')
    link(influence, '', lit, 'B')
    MEL.connect_material_property(lit, '', unreal.MaterialProperty.MP_BASE_COLOR)
    unlit_share = expr(m, unreal.MaterialExpressionOneMinus, 900, 150)
    link(influence, '', unlit_share, '')
    glow_own = expr(m, unreal.MaterialExpressionMultiply, 1050, -200)
    link(light, '', glow_own, 'A')
    link(unlit_share, '', glow_own, 'B')
    # Plus the environment shine, added to the colour as the game does: blended by the surface's own opacity (clear glass
    # reflects faintly), added in proportion to alpha on additive ones.
    env_share = env
    if additive:
        env_share = expr(m, unreal.MaterialExpressionMultiply, 1050, -350)
        link(env, '', env_share, 'A')
        link(alpha, '', env_share, 'B')
    glow = expr(m, unreal.MaterialExpressionAdd, 1100, -350)
    link(glow_own, '', glow, 'A')
    link(env_share, '', glow, 'B')
    # The glow is authored for display brightness: undo the current exposure so it looks the same in dark and bright cells.
    exposure = expr(m, unreal.MaterialExpressionEyeAdaptation, 1050, 0)
    inverse = expr(m, unreal.MaterialExpressionDivide, 1200, -200)
    link(glow, '', inverse, 'A')
    link(exposure, '', inverse, 'B')
    MEL.connect_material_property(inverse, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    # Matte: no highlights on mist and glow cards.
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, 1050, 300, r=0.0), '', unreal.MaterialProperty.MP_SPECULAR)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, 1050, 400, r=1.0), '', unreal.MaterialProperty.MP_ROUGHNESS)
    # Effect shells are often authored exactly on top of an opaque surface (the generators' glowing caps). Opaque and
    # translucent passes compute depth slightly differently, so coincident shells flicker; pull them a little toward
    # the camera (EffectDepthBias cm) so they always win.
    to_cam = custom(m, 1050, 500, 'return normalize(Cam - Pos) * Bias;', ['Cam', 'Pos', 'Bias'],
                    output=unreal.CustomMaterialOutputType.CMOT_FLOAT3)
    link(expr(m, unreal.MaterialExpressionCameraPositionWS, 900, 500), '', to_cam, 'Cam')
    link(expr(m, unreal.MaterialExpressionWorldPosition, 900, 600), '', to_cam, 'Pos')
    link(expr(m, unreal.MaterialExpressionScalarParameter, 900, 700, parameter_name='EffectDepthBias', default_value=1.0), '', to_cam, 'Bias')
    MEL.connect_material_property(to_cam, '', unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)

    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# Refraction surfaces (water streams, drips, heat shimmer): no colour of their own; they show the scene behind,
# shifted by the normal map's tilt times RefractionStrength (a fraction of the screen), faded by vertex alpha.
def make_refraction(name, two_sided):
    m = fresh(name, unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_TRANSLUCENT)
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('two_sided', two_sided)
    m.set_editor_property('used_with_instanced_static_meshes', True)
    m.set_editor_property('used_with_skeletal_mesh', True)  # actors' bodies and clothes
    m.set_editor_property('used_with_static_lighting', False)

    final_uv = uv_chain(m)
    normal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 0, parameter_name='Normal',
                  texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
    link(final_uv, '', normal, 'UVs')
    tilt = expr(m, unreal.MaterialExpressionComponentMask, -400, 0, r=True, g=True, b=False, a=False)
    link(normal, 'RGB', tilt, '')
    strength = expr(m, unreal.MaterialExpressionScalarParameter, -600, 250, parameter_name='RefractionStrength', default_value=0.0)
    vcolor = expr(m, unreal.MaterialExpressionVertexColor, -600, 400)
    fade = expr(m, unreal.MaterialExpressionMultiply, -400, 300)
    link(strength, '', fade, 'A')
    link(vcolor, 'A', fade, 'B')
    offset = expr(m, unreal.MaterialExpressionMultiply, -250, 100)
    link(tilt, '', offset, 'A')
    link(fade, '', offset, 'B')
    # The input is an offset (fraction of the screen), not coordinates (the default).
    scene = expr(m, unreal.MaterialExpressionSceneColor, -100, 100,
                 input_mode=unreal.MaterialSceneAttributeInputMode.OFFSET_FRACTION)
    link(offset, '', scene, '')
    MEL.connect_material_property(scene, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    one = expr(m, unreal.MaterialExpressionConstant, -100, 300, r=1.0)
    MEL.connect_material_property(one, '', unreal.MaterialProperty.MP_OPACITY)

    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


def make_fog():
    m = fresh('M_CE_Fog', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('material_domain', unreal.MaterialDomain.MD_POST_PROCESS)
    m.set_editor_property('blendable_location', unreal.BlendableLocation.BL_SCENE_COLOR_AFTER_DOF)
    node = custom(m, -300, 0, FOG, ['Scene', 'SceneDepth', 'Near', 'Far', 'Power', 'MaxAmount', 'NearColor', 'FarColor', 'SkyFog', 'HorizonHaze', 'Rel'])
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 400, parameter_name='SkyFog', default_value=0.0), '', node, 'SkyFog')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 480, parameter_name='HorizonHaze', default_value=0.0), '', node, 'HorizonHaze')
    link(expr(m, unreal.MaterialExpressionWorldPosition, -700, 560,
              world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE), '', node, 'Rel')
    scene = expr(m, unreal.MaterialExpressionSceneTexture, -700, -200,
                 scene_texture_id=unreal.SceneTextureId.PPI_POST_PROCESS_INPUT0)
    depth = expr(m, unreal.MaterialExpressionSceneDepth, -700, -50)
    link(scene, 'Color', node, 'Scene')
    link(depth, '', node, 'SceneDepth')
    scalars = [('FogNear', 'Near', 0.0), ('FogFar', 'Far', 10000.0), ('FogPower', 'Power', 1.0), ('FogMax', 'MaxAmount', 0.0)]
    for i, (param, pin, default) in enumerate(scalars):
        p = expr(m, unreal.MaterialExpressionScalarParameter, -700, 50 + 80 * i, parameter_name=param, default_value=default)
        link(p, '', node, pin)
    for i, (param, pin) in enumerate([('FogNearColor', 'NearColor'), ('FogFarColor', 'FarColor')]):
        p = expr(m, unreal.MaterialExpressionVectorParameter, -700, 400 + 150 * i, parameter_name=param,
                 default_value=unreal.LinearColor(0, 0, 0, 1))
        link(p, '', node, pin)
    MEL.connect_material_property(node, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.recompile_material(m)
    save(m)


# Underwater, while the camera is below a water surface (all distances in metres): light along the view fades per
# channel (Sigma: the type's extinction times its channel weights, red and blue faster than green), sunlight reaching
# each point is dimmed by its depth below the surface, colours wash out with distance, and the water's own lit colour
# (Fog, dimmer the deeper the camera) fills in what's lost. Rel: camera-relative position (cm); CamDepth: camera depth
# below the surface (cm).
UNDERWATER = """float camDepth = max(CamDepth, 0.0) * 0.01;
// Only the part of the view ray below the surface is in water (things above it are seen through the surface).
float up = Rel.z * 0.01;
float len = length(Rel) * 0.01;
float d = len * (up > camDepth ? camDepth / max(up, 1e-3) : 1.0);
// Snell's window: only rays within ~48.6 degrees of straight up leave the water; flatter ones reflect off the
// underside of the surface, so they see more water instead.
float window = smoothstep(0.58, 0.78, up / max(len, 1e-3));
d = up > camDepth ? lerp(1000.0, d, window) : d;
float pointDepth = max(CamDepth - Rel.z, 0.0) * 0.01;
float3 view = exp(-Sigma * d);
float3 c = Scene.rgb * exp(-Sigma * pointDepth * 0.5);
float m = dot(Sigma, 1.0 / 3.0);
float grey = dot(c, float3(0.3, 0.59, 0.11));
// Washed out with distance, and a little everywhere below the surface (scattered light), more the deeper.
c = lerp(c, grey.xxx, saturate(0.25 + (1.0 - exp(-m * (d + pointDepth))) * 0.65));
float3 fog = Fog * exp(-Sigma * camDepth * 0.5);
return c * view + fog * (1.0 - view);"""


def make_underwater():
    # Before bloom: after see-through surfaces are composited, so mist and effects are fogged too.
    m = fresh('M_CE_Underwater', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('material_domain', unreal.MaterialDomain.MD_POST_PROCESS)
    m.set_editor_property('blendable_location', unreal.BlendableLocation.BL_SCENE_COLOR_BEFORE_BLOOM)
    node = custom(m, -300, 0, UNDERWATER, ['Scene', 'Rel', 'CamDepth', 'Sigma', 'Fog'])
    link(expr(m, unreal.MaterialExpressionSceneTexture, -700, -200, scene_texture_id=unreal.SceneTextureId.PPI_POST_PROCESS_INPUT0), 'Color', node, 'Scene')
    link(expr(m, unreal.MaterialExpressionWorldPosition, -700, -50,
              world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE), '', node, 'Rel')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 50, parameter_name='CamDepth', default_value=100.0), '', node, 'CamDepth')
    for i, (param, value) in enumerate([('Sigma', (0.18, 0.12, 0.19, 0)), ('Fog', (0.01, 0.015, 0.008, 1))]):
        v = expr(m, unreal.MaterialExpressionVectorParameter, -700, 150 + 150 * i, parameter_name=param, default_value=unreal.LinearColor(*value))
        rgb = expr(m, unreal.MaterialExpressionComponentMask, -500, 150 + 150 * i, r=True, g=True, b=True, a=False)
        link(v, '', rgb, '')
        link(rgb, '', node, param)
    MEL.connect_material_property(node, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.recompile_material(m)
    save(m)


# Sun light function: direct sunlight under water fades with depth below the surface (so deep shadows fade too, leaving
# the ambient), with faint caustics in the shallows. Map: one texel per cell round the camera holding its water surface
# height (cm; very low = no water); Info = (first cell x, first cell y (game axes), cell size cm, texels across).
SUN_WATER = """float2 g = float2(P.x, -P.y) / Info.z - Info.xy;
float2 t = floor(g);
float h = -1e7;
if (all(t >= 0) && all(t < Info.w)) h = Map.Load(int3(t, 0)).r;
float depth = h - P.z;
if (depth <= 0.0) return 1.0;
float m = depth * 0.01;
// The direct (unscattered) beam, which casts the hard shadows, fades about twice as fast as the view does.
float light = exp(-2.0 * Sigma * m);
float2 q = P.xy * 0.004;
float c = sin(q.x * 1.7 + Time * 0.9 + sin(q.y * 2.3 + Time * 0.7)) * sin(q.y * 1.9 - Time * 0.8 + sin(q.x * 1.3 - Time * 0.6));
float caustic = 1.0 + Caustics * (pow(abs(c), 3.0) * 3.0 - 0.4) * exp(-m * 0.6);
return light * max(caustic, 0.0);"""


def make_sun_water():
    m = fresh('M_CE_SunWater', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('material_domain', unreal.MaterialDomain.MD_LIGHT_FUNCTION)
    node = custom(m, -300, 0, SUN_WATER, ['P', 'Map', 'Info', 'Sigma', 'Caustics', 'Time'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(expr(m, unreal.MaterialExpressionWorldPosition, -700, -200), '', node, 'P')
    link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -700, -100, parameter_name='WaterMap', texture=WHITE), '', node, 'Map')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -700, 0, parameter_name='MapInfo', default_value=unreal.LinearColor(0, 0, 5851, 0)), 'RGBA', node, 'Info')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 150, parameter_name='Sigma', default_value=0.15), '', node, 'Sigma')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 230, parameter_name='Caustics', default_value=0.35), '', node, 'Caustics')
    link(expr(m, unreal.MaterialExpressionTime, -700, 310), '', node, 'Time')
    MEL.connect_material_property(node, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.recompile_material(m)
    save(m)



# An effect shader's membrane (EFSH), drawn as an overlay over a reference's own meshes. Fill (texture) scrolls by
# UVAnim.xy and repeats UVAnim.zw times; FillColor.a / EdgeColor.a are the current alphas (the C++ runs the fade
# envelopes); MembraneFlags: x = edge falloff power, y = edge inverse, z = palette colour, w = palette alpha. With a
# palette, the fill's grey picks the row and the fill alpha the column (as the effect materials read gradients).
MEMBRANE = """
float ndv = saturate(abs(dot(normalize(N), normalize(V))));
float e = Flags.y > 0.5 ? ndv : 1.0 - ndv;
e = pow(max(e, 1e-4), max(Flags.x, 0.01));
float3 fillC = Flags.z > 0.5 ? Pal.rgb : Tex.rgb * Fill.rgb;
float fillA = Fill.a * (Flags.w > 0.5 ? Pal.a : Tex.a);
float edgeA = Edge.a * e;
return float4(fillC * fillA + Edge.rgb * edgeA, saturate(max(fillA, edgeA)));
"""


def make_membrane(name, additive):
    m = fresh(name, unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_ADDITIVE if additive else unreal.BlendMode.BLEND_TRANSLUCENT)
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('used_with_skeletal_mesh', True)
    m.set_editor_property('used_with_static_lighting', False)
    anim = expr(m, unreal.MaterialExpressionVectorParameter, -1300, 0, parameter_name='UVAnim',
                default_value=unreal.LinearColor(0, 0, 1, 1))
    uv = custom(m, -1000, 0, 'return UV * Anim.zw + Time * Anim.xy;', ['UV', 'Anim', 'Time'],
                output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(expr(m, unreal.MaterialExpressionTextureCoordinate, -1300, -150), '', uv, 'UV')
    # The parameter's plain output is its RGB: append the alpha so the code sees all four (.zw is the repeat).
    anim4 = expr(m, unreal.MaterialExpressionAppendVector, -1150, 0)
    link(anim, 'RGB', anim4, 'A')
    link(anim, 'A', anim4, 'B')
    link(anim4, '', uv, 'Anim')
    link(expr(m, unreal.MaterialExpressionTime, -1300, 150), '', uv, 'Time')
    tex = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -700, -300, parameter_name='Fill',
               texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    link(uv, '', tex, 'UVs')
    fill = expr(m, unreal.MaterialExpressionVectorParameter, -700, 0, parameter_name='FillColor',
                default_value=unreal.LinearColor(1, 1, 1, 0))
    edge = expr(m, unreal.MaterialExpressionVectorParameter, -700, 150, parameter_name='EdgeColor',
                default_value=unreal.LinearColor(1, 1, 1, 0))
    flags = expr(m, unreal.MaterialExpressionVectorParameter, -700, 300, parameter_name='MembraneFlags',
                 default_value=unreal.LinearColor(1, 0, 0, 0))
    red = expr(m, unreal.MaterialExpressionComponentMask, -450, -200, r=True, g=False, b=False, a=False)
    link(tex, 'RGB', red, '')
    pal_uv = expr(m, unreal.MaterialExpressionAppendVector, -300, -100)
    link(fill, 'A', pal_uv, 'A')
    link(red, '', pal_uv, 'B')
    pal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -150, -100, parameter_name='Palette',
               texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR,
               sampler_source=unreal.SamplerSourceMode.SSM_CLAMP_WORLD_GROUP_SETTINGS)
    link(pal_uv, '', pal, 'UVs')
    def rgba(src, x, y):
        out = expr(m, unreal.MaterialExpressionAppendVector, x, y)
        link(src, 'RGB', out, 'A')
        link(src, 'A', out, 'B')
        return out
    node = custom(m, 200, 0, MEMBRANE, ['Tex', 'Pal', 'Fill', 'Edge', 'Flags', 'N', 'V'],
                  output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(rgba(tex, -300, -350), '', node, 'Tex')
    link(rgba(pal, 50, -100), '', node, 'Pal')
    link(rgba(fill, -450, 0), '', node, 'Fill')
    link(rgba(edge, -450, 150), '', node, 'Edge')
    link(rgba(flags, -450, 300), '', node, 'Flags')
    link(expr(m, unreal.MaterialExpressionVertexNormalWS, -150, 300), '', node, 'N')
    link(expr(m, unreal.MaterialExpressionCameraVectorWS, -150, 400), '', node, 'V')
    bright = expr(m, unreal.MaterialExpressionScalarParameter, 200, 250, parameter_name='Brightness', default_value=1.0)
    color = expr(m, unreal.MaterialExpressionMultiply, 450, 0)
    link(node, '', color, 'A')
    link(bright, '', color, 'B')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, 600, 0, r=True, g=True, b=True, a=False)
    link(color, '', rgb, '')
    MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    if not additive:
        alpha = expr(m, unreal.MaterialExpressionComponentMask, 600, 150, r=False, g=False, b=False, a=True)
        link(node, '', alpha, '')
        MEL.connect_material_property(alpha, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# A sneaker not yet spotted (CECharacterStealth.cpp), as the Stealth Boy shows one: the body is drawn as the scene
# behind it, bent by its surface (most at the outline, where it turns away) and by a slow ripple, with a faint cold rim.
STEALTH = """
float3 n = normalize(N);
float ndv = saturate(abs(dot(n, normalize(V))));
float edge = pow(1.0 - ndv, 2.0);
float2 ripple = float2(sin(P.z * 0.045 + T * 5.3 + P.x * 0.02), cos(P.x * 0.04 + P.y * 0.04 - T * 4.1));
return NV.xy * Strength * (0.35 + 1.5 * edge) + ripple * Strength * 0.25;
"""


def make_stealth():
    m = fresh('M_CE_Stealth', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_TRANSLUCENT)
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('used_with_skeletal_mesh', True)
    m.set_editor_property('used_with_static_lighting', False)
    m.set_editor_property('used_with_instanced_static_meshes', True)
    # What's behind already has its fog: fogging this again would show the body as a pale ghost.
    m.set_editor_property('use_translucency_vertex_fog', False)
    normal = expr(m, unreal.MaterialExpressionVertexNormalWS, -1200, 0)
    to_view = expr(m, unreal.MaterialExpressionTransform, -1000, 100,
                   transform_source_type=unreal.MaterialVectorCoordTransformSource.TRANSFORMSOURCE_WORLD,
                   transform_type=unreal.MaterialVectorCoordTransform.TRANSFORM_VIEW)
    link(normal, '', to_view, '')
    strength = expr(m, unreal.MaterialExpressionScalarParameter, -1000, 250, parameter_name='Strength', default_value=0.018)
    offset = custom(m, -700, 0, STEALTH, ['N', 'V', 'NV', 'P', 'T', 'Strength'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(normal, '', offset, 'N')
    link(expr(m, unreal.MaterialExpressionCameraVectorWS, -1200, 150), '', offset, 'V')
    link(to_view, '', offset, 'NV')
    link(expr(m, unreal.MaterialExpressionWorldPosition, -1200, 300), '', offset, 'P')
    link(expr(m, unreal.MaterialExpressionTime, -1200, 400), '', offset, 'T')
    link(strength, '', offset, 'Strength')
    scene = expr(m, unreal.MaterialExpressionSceneColor, -400, 0,
                 input_mode=unreal.MaterialSceneAttributeInputMode.OFFSET_FRACTION)
    link(offset, '', scene, '')
    rim = custom(m, -400, 250, 'float ndv = saturate(abs(dot(normalize(N), normalize(V)))); return Tint * pow(1.0 - ndv, 3.0) * Glow;',
                 ['N', 'V', 'Tint', 'Glow'])
    link(normal, '', rim, 'N')
    link(expr(m, unreal.MaterialExpressionCameraVectorWS, -700, 350), '', rim, 'V')
    tint = expr(m, unreal.MaterialExpressionVectorParameter, -700, 450, parameter_name='Tint', default_value=unreal.LinearColor(0.55, 0.75, 1.0, 1))
    link(tint, '', rim, 'Tint')
    glow = expr(m, unreal.MaterialExpressionScalarParameter, -700, 600, parameter_name='Glow', default_value=0.05)
    link(glow, '', rim, 'Glow')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, -200, 0, r=True, g=True, b=True, a=False)
    link(scene, '', rgb, '')
    color = expr(m, unreal.MaterialExpressionAdd, 100, 0)
    link(rgb, '', color, 'A')
    link(rim, '', color, 'B')
    MEL.connect_material_property(color, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, 0, 200, r=1.0), '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


B = unreal.BlendMode
LANDSCAPE_LAYERS = 7

# The look push. Local contrast: each pixel's brightness pushed away from its texture's blurred self (a low mip), by
# F = how much, as a factor on the final colour (so tints and vertex colour stay as they were and nothing gets lighter or
# darker overall); then saturation round the brightness. D = the texture's colour here, Low = blurred, K = contrast.
LOOK_FACTOR = """float l = dot(D, float3(0.2126, 0.7152, 0.0722));
float b = dot(Low, float3(0.2126, 0.7152, 0.0722));
return clamp((b + (l - b) * K) / max(l, 0.002), 0.25, 3.0);"""
LOOK_COLOR = """float3 c = Base * F;
float l = dot(c, float3(0.2126, 0.7152, 0.0722));
return max(lerp(l.xxx, c, Sat), 0);"""
# Normal maps deeper: their slopes scaled (K = strength), arriving unpacked (-1..1).
# Kaplanyan-Hoffman: the normal's spread over the pixel added to the highlight's width (alpha^2), capped.
SPECULAR_AA = """float3 n = normalize(TN); float3 dx = ddx(n), dy = ddy(n);
float v = 0.5 * (dot(dx, dx) + dot(dy, dy));
float a = R * R; a = sqrt(saturate(a * a + min(2.0 * v, 0.2)));
return sqrt(a);"""

LOOK_NORMAL = """return normalize(float3(TN.xy * K, max(TN.z, 0.05)));"""


def land_layers(body, low=False):
    """HLSL: for each terrain layer with weight (base fills the rest), `body` with i = its index, w = its weight, T/TSampler
    its diffuse texture object; layers with no weight aren't sampled."""
    out = ['float lw[7]; float tot = W1.x + W1.y + W2.x + W2.y + W3.x + W3.y;',
           'lw[0] = max(0, 1 - tot); lw[1] = W1.x; lw[2] = W1.y; lw[3] = W2.x; lw[4] = W2.y; lw[5] = W3.x; lw[6] = W3.y;',
           'float norm = 1.0 / max(tot, 1.0);']
    for i in range(LANDSCAPE_LAYERS):
        out.append('if (lw[%d] > 0.002) { float w = lw[%d] * norm; %s }' % (i, i, body.replace('T,', 'D%d,' % i).replace('TSampler', 'D%dSampler' % i)))
    return '\n'.join(out)


# Terrain parallax: the ground's relief from its brightness (dark = low: gaps between stones, ruts), relative to its
# blurred self, offsets where the textures are read along the view (two steps). Look.z = depth (texture repeats).
LAND_PARALLAX = ('float2 gx = ddx(UV), gy = ddy(UV);\n'
                 'float3 V = mul((float3x3)Parameters.TangentToWorld, Parameters.CameraVector);\n'
                 # Bounded (no divide by the view's height: at low angles that stretched the colour-made height into streaks
                 # along the view, a furry look) and faded out towards the horizon, where there's no depth to see anyway.
                 'float2 dir = V.xy * Look.z * saturate((V.z - 0.15) / 0.45);\n'
                 'float2 uv = UV;\n'
                 'if (Look.z <= 0.0) return UV;\n'
                 '[unroll] for (int step = 0; step < 2; ++step) {\n'
                 'float h = 0;\n'
                 + land_layers('float3 c = Texture2DSampleGrad(T, TSampler, uv, gx, gy).rgb; float3 cl = Texture2DSampleBias(T, TSampler, uv, 5.0).rgb;'
                               ' h += w * (dot(c, float3(0.3, 0.6, 0.1)) - dot(cl, float3(0.3, 0.6, 0.1)));') +
                 '\nh = clamp(h * 3.0, -1.0, 1.0);\n'
                 'uv = lerp(uv, UV + dir * h, step == 0 ? 1.0 : 0.5);\n'
                 '}\nreturn uv;')
# The terrain's blurred colour (its layers' low mips, blended) at the parallax place.
LAND_LOW = 'float3 o = 0;\n' + land_layers('o += w * Texture2DSampleBias(T, TSampler, UV, 5.0).rgb;') + '\nreturn o;'
# Layers are weighted by their opacity and the base fills what's left; normalised where layers add up past 1.
BLEND = """float w[6] = { W1.x, W1.y, W2.x, W2.y, W3.x, W3.y };
float3 v[7] = { L0, L1, L2, L3, L4, L5, L6 };
float total = 0;
for (int i = 0; i < 6; ++i) total += w[i];
float3 c = v[0] * max(0, 1 - total);
for (int j = 0; j < 6; ++j) c += v[j + 1] * w[j];
return c / max(total, 1);"""


def make_landscape():
    m = fresh('M_CE_Landscape', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('used_with_static_lighting', False)
    uv = expr(m, unreal.MaterialExpressionTextureCoordinate, -1600, 0)
    tile = expr(m, unreal.MaterialExpressionScalarParameter, -1600, 150, parameter_name='TileScale', default_value=1.0)
    tiled = expr(m, unreal.MaterialExpressionMultiply, -1400, 0)
    link(uv, '', tiled, 'A')
    link(tile, '', tiled, 'B')
    weights = [expr(m, unreal.MaterialExpressionTextureCoordinate, -1000, -900 + 120 * i, coordinate_index=i + 1) for i in range(3)]
    # Texture objects of the layers' diffuse (same parameters as the samples below) for the parallax and blur passes.
    objs = [expr(m, unreal.MaterialExpressionTextureObjectParameter, -1400, -900 + 100 * i, parameter_name='Diffuse%d' % i,
                 texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR,
                 sampler_source=unreal.SamplerSourceMode.SSM_WRAP_WORLD_GROUP_SETTINGS) for i in range(LANDSCAPE_LAYERS)]
    land_look = expr(m, unreal.MaterialExpressionCollectionParameter, -1400, 300, collection=WEATHER_MPC)
    land_look.set_editor_property('parameter_name', 'LookLand')
    pins = ['D%d' % i for i in range(LANDSCAPE_LAYERS)] + ['W1', 'W2', 'W3', 'UV']
    par = custom(m, -1200, 0, LAND_PARALLAX, pins + ['Look'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    low = custom(m, -1000, 0, LAND_LOW, pins)
    for node in (par, low):
        for i, o in enumerate(objs):
            link(o, '', node, 'D%d' % i)
        for i, w in enumerate(weights):
            link(w, '', node, 'W%d' % (i + 1))
    link(tiled, '', par, 'UV')
    link(land_look, '', par, 'Look')
    link(par, '', low, 'UV')
    tiled = par
    color = custom(m, -300, -300, BLEND, ['L%d' % i for i in range(LANDSCAPE_LAYERS)] + ['W1', 'W2', 'W3'])
    normal = custom(m, -300, 300, BLEND, ['L%d' % i for i in range(LANDSCAPE_LAYERS)] + ['W1', 'W2', 'W3'])
    for i in range(LANDSCAPE_LAYERS):
        d = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -800, -600 + 160 * i, parameter_name='Diffuse%d' % i,
                 texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR,
                 sampler_source=unreal.SamplerSourceMode.SSM_WRAP_WORLD_GROUP_SETTINGS)
        n = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -800, 600 + 160 * i, parameter_name='Normal%d' % i,
                 texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL,
                 sampler_source=unreal.SamplerSourceMode.SSM_WRAP_WORLD_GROUP_SETTINGS)
        link(tiled, '', d, 'UVs')
        link(tiled, '', n, 'UVs')
        link(d, 'RGB', color, 'L%d' % i)
        link(n, 'RGB', normal, 'L%d' % i)
    for i, w in enumerate(weights):
        link(w, '', color, 'W%d' % (i + 1))
        link(w, '', normal, 'W%d' % (i + 1))
    tint = expr(m, unreal.MaterialExpressionVertexColor, -300, -600)
    base = expr(m, unreal.MaterialExpressionMultiply, -100, -300)
    link(color, '', base, 'A')
    link(tint, '', base, 'B')
    base, normal, normal_pin = add_look(m, base, normal, '', look_factor(m, color, '', low, '', 'LookLand'), 'LookLand')
    # How soft the ground is, blended from the layers like their colours (Soft%d = (1, 0, 0) for earth, mud, litter...).
    soft = custom(m, -300, 900, BLEND, ['L%d' % i for i in range(LANDSCAPE_LAYERS)] + ['W1', 'W2', 'W3'])
    for i in range(LANDSCAPE_LAYERS):
        v = expr(m, unreal.MaterialExpressionVectorParameter, -800, 1300 + 100 * i, parameter_name='Soft%d' % i,
                 default_value=unreal.LinearColor(0, 0, 0, 0))
        link(v, 'RGB', soft, 'L%d' % i)
    for i, w in enumerate(weights):
        link(w, '', soft, 'W%d' % (i + 1))
    soft_r = expr(m, unreal.MaterialExpressionComponentMask, -100, 900, r=True, g=False, b=False, a=False)
    link(soft, '', soft_r, '')
    add_surface_weather(m, base, expr(m, unreal.MaterialExpressionConstant, -100, 600, r=0.9), normal, normal_pin, soft=soft_r)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, -100, 700, r=0.3), '', unreal.MaterialProperty.MP_SPECULAR)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# Water surface: Unreal's single-layer water (depth absorption and refraction of what's under it), lit by the sun
# and sky. The water type's noise normal map in world space (so cells join up), at several sizes, all carried by the
# current: Flow = (velocity in cm/s, world xy; speed; how fast the type runs, 0..1, for white water). Each layer also
# has a slow drift of its own, so still water keeps moving.
WATER_UV_BROAD = """float2 q = P.xy;
return float4((q - (Flow.xy * 0.8 + float2(9.0, 5.0)) * Time) * TileScale * 0.37,
              (q - (Flow.xy + float2(-7.0, 12.0)) * Time) * TileScale);"""
WATER_NORMAL = """float2 d = N1.xy * 0.7 + N2.xy * 0.9; // normal-map samples arrive unpacked (-1..1)
return normalize(float3(d * Strength, 1));"""
# Two-phase advection: ripples run faster near the banks, which would shear one scrolling texture without end. So two
# copies each start afresh every CYCLE seconds, half a cycle apart and at a new place in the texture, and WAVES_PIXEL
# blends them (WATER_PHASE) so that a copy is invisible when it restarts. Returns both copies' UVs.
WATER_UV_PHASED = """float2 ph = Time / CYCLE + float2(0.0, 0.5);
float2 start = floor(ph);
ph -= start;
float bank = saturate(1.0 - Depth / 250.0);
float2 even = P.xy - (Flow.xy + float2(DRIFT)) * Time;
float2 extra = Flow.xy * (0.6 * bank * CYCLE);
float2 jump = float2(0.37, 0.71);
return float4((even - extra * (ph.x - 0.5)) * TileScale * SIZE + frac(jump * start.x),
              (even - extra * (ph.y - 0.5)) * TileScale * SIZE + frac(jump * start.y + 0.43));"""
# (Repeats per TileScale, seconds, drift in cm/s) of the two phased layers.
WATER_MEDIUM = (1.0, 7.0, '-7.0, 12.0')
WATER_SMALL = (2.9, 4.0, '11.0, -8.0')
# Fine ripples (xy) and white water's streaks (zw: stretched along the current).
WATER_UV_FINE = """float2 along = Flow.z > 0.01 ? Flow.xy / Flow.z : float2(1.0, 0.0);
float2 across = float2(-along.y, along.x);
return float4((P.xy - (Flow.xy * 1.2 + float2(-13.0, -10.0)) * Time) * TileScale * 8.3,
              (dot(P.xy, along) - Flow.z * 1.3 * Time) / 900.0, dot(P.xy, across) / 220.0);"""


# How much sky the water sees (banks, piers and roofs hide it; trees aren't in the capture), as on every other surface but
# with half the directions. Without it foam took the whole sky's light even where the ground beside it got little.
# Left in WaterSky for the scattering and absorption (see share_across_outputs).
WATER_OCCLUSION = SKY_OCCLUSION.replace('d < 8', 'd < 4').replace('0.785398', '1.570796').replace('return ', 'return CEWaterSky = ')
# Written by the surface's nodes, read by the water output's: how much sky it sees, and the least thickness of water
# (cm, along the view) that the creek bed's tint may be spread over.
WATER_SHARED = ('CE_WATER_SHARED', 'static float CEWaterSky = 1.0;\nstatic float CEWaterBed = 1000000.0;')


def water_phased(code, layer):
    size, cycle, drift = layer
    return code.replace('CYCLE', str(cycle)).replace('DRIFT', drift).replace('SIZE', str(size))


# Waves: four Gerstner waves in fixed world directions (so a weather change doesn't swing them round), height from the
# wind strength (MPC Wind.z). Each calms where the water (depth baked into TexCoord1.x, cm) is shallow for its length,
# so the long swell dies out first and short, choppy waves reach the shallows. Absolute world position, so every cell
# (and every player) sees the same sea. Deep-water speed: c = sqrt(g / k).
WAVES_COMMON = """
const float2 D[4] = { float2(0.8, 0.6), float2(0.31, 0.95), float2(0.96, -0.28), float2(-0.45, 0.89) };
const float L[4] = { 2300.0, 1150.0, 730.0, 470.0 };
const float A[4] = { 1.0, 0.55, 0.32, 0.18 };
float amp = Amp * (0.25 + Wind.z);
"""
WAVES_WPO = WAVES_COMMON + """float3 off = 0;
[unroll] for (int i = 0; i < 4; ++i)
{
    float k = 6.2831853 / L[i];
    float f = k * (dot(D[i], P.xy) - sqrt(980.0 / k) * Time);
    float a = A[i] * amp * saturate(Depth / (L[i] * 0.22));
    float q = 0.5 / (k * max(a, 0.01) * 4.0);
    off.xy += min(q, 1.0) * a * D[i] * cos(f);
    off.z += a * sin(f);
}
return off;"""
# Light through thin crests: when the sun is low and ahead, wave tops scatter more of it. Returns the extra (0 = none).
WAVES_GLOW = WAVES_COMMON + """float h = 0;
[unroll] for (int i = 0; i < 4; ++i)
{
    float k = 6.2831853 / L[i];
    h += A[i] * saturate(Depth / (L[i] * 0.22)) * sin(k * (dot(D[i], P.xy) - sqrt(980.0 / k) * Time));
}
float3 sun = ResolvedView.DirectionalLightDirection.xyz; // towards the sun
float low = saturate(1.0 - sun.z * 1.6) * saturate(sun.z * 12.0 + 0.3);
float2 view = Rel.xy / max(length(Rel.xy), 1e-3);
float ahead = saturate(dot(view, sun.xy / max(length(sun.xy), 1e-3)));
ahead *= ahead;
float crest = saturate(h * 0.6);
return Strength * 4.0 * low * ahead * ahead * crest * crest * saturate(amp / 10.0);"""
# Pixel: wave normal (world space) with the ripple layers on top, and foam: along the shore (shallow baked depth), on
# wave crests in strong wind, where things stand in the water (contact), and white water. Returns (normal, foam).
# The small, fine and streak layers are sampled only where they show (with the detail settings at 0, never).
# Behind = scene depth behind the surface, SurfaceDepth = the surface's own (both along the view), Rel = the surface
# from the camera. Contact foam gathers round what stands up out of the water, not where a gentle bank meets it (that is
# the shore's) nor over what is wholly under it (a boot's toe): (1) the geometry seen through this pixel, if its face is
# upright, near, and still there at the surface just behind this point; (2) four probes round the point, for sides and
# backs that this pixel's ray misses. Gone by 60 m, where it would be thinner than a pixel.
WAVES_PIXEL = WAVES_COMMON + """float3 n = float3(0, 0, 1);
float h = 0;
[unroll] for (int i = 0; i < 4; ++i)
{
    float k = 6.2831853 / L[i];
    float f = k * (dot(D[i], P.xy) - sqrt(980.0 / k) * Time);
    float a = A[i] * saturate(Depth / (L[i] * 0.22));
    n.xy -= D[i] * (k * a * amp) * cos(f);
    h += a * sin(f);
}
// Ripples (normal-map samples arrive unpacked, -1..1). Two unrelated copies average flatter: scaled back up.
float2 w = 1.0 - abs(2.0 * frac(Time / float2(MEDIUM_CYCLE, SMALL_CYCLE)) - 1.0);
float2 medium = lerp(M1.xy, M0.xy, w.x) / sqrt(w.x * w.x + (1.0 - w.x) * (1.0 - w.x));
float2 sx = ddx(SmallUV.xy), sy = ddy(SmallUV.xy), fx = ddx(FineUV.xy), fy = ddy(FineUV.xy), tx = ddx(FineUV.zw), ty = ddy(FineUV.zw);
float smallAmount = Detail * 0.7 * saturate(1.4 - SurfaceDepth / 15000.0);
float2 small = 0;
[branch] if (smallAmount > 0.0)
{
    float2 s0 = UnpackNormalMap(Texture2DSampleGrad(NoiseMap, NoiseMapSampler, SmallUV.xy, sx, sy)).xy;
    float2 s1 = UnpackNormalMap(Texture2DSampleGrad(NoiseMap, NoiseMapSampler, SmallUV.zw, sx, sy)).xy;
    small = lerp(s1, s0, w.y) / sqrt(w.y * w.y + (1.0 - w.y) * (1.0 - w.y));
}
float fineAmount = Detail * 0.45 * saturate(1.3 - SurfaceDepth / 4500.0);
float2 fine = 0;
[branch] if (fineAmount > 0.0) fine = UnpackNormalMap(Texture2DSampleGrad(NoiseMap, NoiseMapSampler, FineUV.xy, fx, fy)).xy;
float bank = saturate(1.0 - Depth / 250.0);
// Narrow ripples are stronger near banks and in wind; each size fades out before it would shimmer.
float chop = 1.0 + bank * (0.5 + Wind.z);
float2 d = Broad.xy * 0.7 + medium * 0.9 + chop * (small * smallAmount + fine * fineAmount);
// Rain: rings from drops landing on a 50 cm grid, each cell at its own time, two offset layers; as strong as the rain.
float2 rip = 0;
[unroll] for (int layer = 0; layer < 2; ++layer)
{
    float2 q = P.xy / 50.0 + layer * 0.37;
    float2 cell = floor(q);
    float rh = frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453);
    float2 rc = cell + 0.25 + 0.5 * frac(rh * float2(13.7, 7.3));
    float age = frac(Time * 0.9 + rh);
    float2 v = q - rc;
    float r = length(v);
    float front = age * 0.6;
    float ring = sin((r - front) * 40.0) * saturate(1.0 - abs(r - front) * 8.0) * (1.0 - age);
    rip += v / max(r, 1e-3) * ring;
}
d += rip * Rain.z * 0.6;
// Splashes: rings spreading from where something entered or moved through the water (up to four at once).
float4 sp[4] = { Sp0, Sp1, Sp2, Sp3 };
[unroll] for (int i2 = 0; i2 < 4; ++i2)
{
    float age = Time - sp[i2].w;
    if (age > 0.0 && age < 2.5)
    {
        float2 v = P.xy - sp[i2].xy;
        float r = length(v);
        float front = age * 90.0;
        float ring = sin((r - front) * 0.25) * saturate(1.0 - abs(r - front) / 60.0) * (1.0 - age / 2.5);
        d += v / max(r, 1e-3) * ring * 0.8;
    }
}
float breakup = saturate(0.5 + 0.9 * (medium.x * Broad.y + medium.y - Broad.x * 0.5));
// What is behind the surface. (Derivatives are taken outside the branches, as they must be.)
float3 toScene = Rel * max(Behind / max(SurfaceDepth, 1.0) - 1.0, 0.0);
float3 seen = Rel + toScene;
float3 seenFace = cross(ddx(seen), ddy(seen));
float down = -toScene.z; // how far under the surface it is
// The creek bed's tint is spread over the water in front of the bed here, but the engine multiplies it by the water at the
// refracted place, which beside a rock just under the surface is several times deeper: a dark rim. So where the water
// next to this pixel (or at the contact probes below) is over half as deep again, count two thirds of that instead.
float thick = Behind - SurfaceDepth;
float around = thick + abs(ddx(thick)) + abs(ddy(thick));
// White water: a little in patches where the type runs fast over a bed close below, more where a placed surface drops.
// It stops short of the water's edge, which would show as an outline.
float3 face = cross(ddx(Rel), ddy(Rel));
float drop = length(face.xy) / max(abs(face.z), 1e-6); // 0.18 = 10 degrees
float steep = Fixed >= 0.0 ? saturate((drop - 0.12) * 2.5) * saturate(2.0 - SurfaceDepth / 8000.0) : 0.0;
float bed = Fixed >= 0.0 ? down : Depth;
float riffle = smoothstep(4.0, 15.0, bed) * (1.0 - smoothstep(25.0, 70.0, bed));
float white = saturate(White * (Flow.w * 0.35 * riffle + 0.8 * steep));
float rapids = 0.0;
[branch] if (white > 0.02)
{
    float torn = UnpackNormalMap(Texture2DSampleGrad(NoiseMap, NoiseMapSampler, FineUV.zw, tx, ty)).x;
    float streak = saturate(0.5 + 1.2 * (torn + 0.5 * medium.y));
    float patch = saturate(0.5 + 1.2 * (Broad.x + 0.5 * medium.x));
    rapids = saturate((0.6 * streak + 0.6 * patch + white - 1.2) * 2.2) * saturate(white * 1.5) * 0.85;
}
n = normalize(float3(n.xy + d * Strength * (1.0 + white), n.z));
// The shore: a thin torn line at the waterline, never a solid one (it would draw the ground's triangles).
float shore = saturate(1.0 - Depth / max(FoamDepth, 1.0));
shore = shore * shore * step(-30.0, Depth);
shore = saturate((breakup * 1.4 + shore - 1.4) * 2.0) * saturate(shore * 3.0) * 0.8;
// Crests: only the highest peaks in strong wind, torn into streaks by the noise (else they read as round blobs).
float crest = saturate((h - 1.4) * 1.5) * saturate(Wind.z * 1.5 - 0.8) * breakup * breakup;
float foam = saturate(shore + crest) * Foam;
// Contact.
float strength = Contact.x * saturate(2.0 - SurfaceDepth / 3000.0);
[branch] if (strength > 0.0)
{
    // The foam breathes with the ripples.
    float width = max(Contact.y, 1.0) * (0.55 + 0.6 * breakup + 0.2 * sin(Time * 1.3 + dot(P.xy, float2(0.021, 0.017))));
    float through = length(toScene);
    seenFace /= max(length(seenFace), 1e-6);
    // Square to the face, then along the surface to where the two meet.
    float upright = length(seenFace.xy);
    float square = abs(dot(seenFace, toScene)) / max(upright, 0.1);
    // (At outlines the face is nonsense and can read as touching: never nearer than a fifth of the way through.)
    float apart = max(square, through * 0.2);
    float near = saturate(1.0 - apart / width) * smoothstep(0.35, 0.75, upright);
    float2 inward = seenFace.xy * (dot(seenFace, toScene) < 0.0 ? -1.0 : 1.0) / max(upright, 1e-3);
    float hits = 0.0, pierces = 0.0;
    float turn = (medium.x + medium.y) * 3.0;
    [unroll] for (int j = 0; j < 5; ++j)
    {
        float2 dir;
        sincos(turn + j * 1.5707963, dir.y, dir.x);
        // The fifth looks just inside the face: hidden there means that it comes up through the surface.
        float3 q = Rel + float3(j < 4 ? dir * (width * 0.6) : inward * (apart + 4.0), 0.0);
        float4 clip = mul(float4(q + ResolvedView.TranslatedWorldCameraOrigin, 1.0), ResolvedView.TranslatedWorldToClip);
        float2 uv = clip.xy / max(clip.w, 1.0) * View.ScreenPositionScaleBias.xy + View.ScreenPositionScaleBias.wz;
        float z = MaterialExpressionSceneDepthWithoutWater(uv, 1e6);
        // Something is there if it hides the probe, and isn't well above the water (a railing or a hand in front of
        // the camera).
        float above = q.z * (z / max(clip.w, 1.0)) - q.z;
        float hit = step(z, clip.w) * saturate(1.5 - above / 30.0);
        if (j < 4) { hits += hit; around = max(around, z - clip.w); }
        else pierces = hit;
    }
    // (Over a gentle bank the probes only find the bank.)
    near = max(near * pierces, saturate(hits * 0.5) * 0.7 * smoothstep(8.0, 30.0, down));
    // Torn into patches even where it touches.
    foam = max(foam, saturate((breakup * 1.4 + near - 1.4) * 2.5) * saturate(near * 3.0) * saturate(strength) * 0.8);
}
foam = max(foam, rapids);
CEWaterBed = max(max(thick, min(around, 1000.0) / 1.5), 12.0);
return float4(n, foam);""".replace('MEDIUM_CYCLE', str(WATER_MEDIUM[1])).replace('SMALL_CYCLE', str(WATER_SMALL[1]))


# Sky dome: the weather's upper / horizon / lower colours by view height, a sun disc with glare, and stars at night.
SKY = """float3 v = -normalize(V);
float up = v.z;
float3 c = up >= 0 ? lerp(Horizon, Upper, pow(saturate(up), 0.5)) : lerp(Horizon, Lower, saturate(-up * 6));
float d = dot(v, normalize(SunDir));
float above = saturate(SunDir.z * 20 + 1);
c += SunColor * smoothstep(0.99985, 0.99992, d) * 8 * above;
c += SunGlare * (pow(saturate(d), 64) * 0.6 + pow(saturate(d), 8) * 0.15) * above;
float3 p = floor(v * 400);
float h = frac(sin(dot(p, float3(12.9898, 78.233, 45.164))) * 43758.5453);
c += Stars * step(0.9985, h) * Night * saturate(up * 8) * 3;
// Cloud layers (the weather's four strongest right now): texture x layer colour, alpha x layer alpha, projected
// onto a flat sky overhead and fading out towards the horizon.
float fade = saturate(up * 5);
float2 base = v.xy / max(up + 0.25, 0.05) * CloudScale;
float4 t;
t = Texture2DSample(C0, C0Sampler, base + Time * S01.xy); c = lerp(c, t.rgb * K0.rgb, saturate(t.a * K0.a * fade));
t = Texture2DSample(C1, C1Sampler, base + Time * S01.zw); c = lerp(c, t.rgb * K1.rgb, saturate(t.a * K1.a * fade));
t = Texture2DSample(C2, C2Sampler, base + Time * S23.xy); c = lerp(c, t.rgb * K2.rgb, saturate(t.a * K2.a * fade));
t = Texture2DSample(C3, C3Sampler, base + Time * S23.zw); c = lerp(c, t.rgb * K3.rgb, saturate(t.a * K3.a * fade));
return c;"""


def make_sky():
    m = fresh('M_CE_Sky', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('two_sided', True)
    m.set_editor_property('is_sky', True)
    code = custom(m, -300, 0, SKY, ['V', 'Upper', 'Lower', 'Horizon', 'SunDir', 'SunColor', 'SunGlare', 'Stars', 'Night',
                                    'C0', 'C1', 'C2', 'C3', 'K0', 'K1', 'K2', 'K3', 'S01', 'S23', 'Time', 'CloudScale'])
    link(expr(m, unreal.MaterialExpressionCameraVectorWS, -700, -200), '', code, 'V')
    params = [('SkyUpper', 'Upper', (0.1, 0.2, 0.45)), ('SkyLower', 'Lower', (0.1, 0.1, 0.1)), ('Horizon', 'Horizon', (0.3, 0.35, 0.4)),
              ('SunDir', 'SunDir', (0, 0, 1)), ('SunColor', 'SunColor', (1, 0.9, 0.7)), ('SunGlare', 'SunGlare', (0.5, 0.4, 0.3)),
              ('StarColor', 'Stars', (0.5, 0.5, 0.5))]
    for i, (param, pin, value) in enumerate(params):
        link(expr(m, unreal.MaterialExpressionVectorParameter, -700, -100 + 100 * i, parameter_name=param,
                  default_value=unreal.LinearColor(value[0], value[1], value[2], 1)), '', code, pin)
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 600, parameter_name='Night', default_value=0.0), '', code, 'Night')
    for i in range(4):
        link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -1000, 700 + 120 * i, parameter_name='Cloud%d' % i, texture=MASKS), '', code, 'C%d' % i)
        link(expr(m, unreal.MaterialExpressionVectorParameter, -700, 700 + 120 * i, parameter_name='CloudColor%d' % i,
                  default_value=unreal.LinearColor(1, 1, 1, 0)), 'RGBA', code, 'K%d' % i)
    for i, name in enumerate(('CloudSpeed01', 'CloudSpeed23')):
        link(expr(m, unreal.MaterialExpressionVectorParameter, -700, 1200 + 120 * i, parameter_name=name,
                  default_value=unreal.LinearColor(0, 0, 0, 0)), 'RGBA', code, 'S%s' % name[-2:])
    link(expr(m, unreal.MaterialExpressionTime, -700, 1450), '', code, 'Time')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 1550, parameter_name='CloudScale', default_value=0.3), '', code, 'CloudScale')
    MEL.connect_material_property(code, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# Over Unreal's sky atmosphere: the weather's cloud layers and stars only, see-through elsewhere (the atmosphere draws
# the sky's colour and the sun). Returns the colour (not premultiplied) and coverage; CloudOpacity scales the layers
# (low under volumetric clouds, which then make most of the cloud).
SKY_OVER = """float3 v = -normalize(V);
float up = v.z;
float3 c = 0;
float a = 0;
float3 p = floor(v * 400);
float h = frac(sin(dot(p, float3(12.9898, 78.233, 45.164))) * 43758.5453);
float star = step(0.9985, h) * Night * saturate(up * 8);
c = Stars * 3; a = saturate(star * dot(Stars, 1.0 / 3.0) * 3);
float fade = saturate(up * 5);
float2 base = v.xy / max(up + 0.25, 0.05) * CloudScale;
float4 t; float k;
t = Texture2DSample(C0, C0Sampler, base + Time * S01.xy); k = saturate(t.a * K0.a * fade * Opacity); c = lerp(c, t.rgb * K0.rgb, k / max(a + k - a * k, 1e-4)); a = a + k - a * k;
t = Texture2DSample(C1, C1Sampler, base + Time * S01.zw); k = saturate(t.a * K1.a * fade * Opacity); c = lerp(c, t.rgb * K1.rgb, k / max(a + k - a * k, 1e-4)); a = a + k - a * k;
t = Texture2DSample(C2, C2Sampler, base + Time * S23.xy); k = saturate(t.a * K2.a * fade * Opacity); c = lerp(c, t.rgb * K2.rgb, k / max(a + k - a * k, 1e-4)); a = a + k - a * k;
t = Texture2DSample(C3, C3Sampler, base + Time * S23.zw); k = saturate(t.a * K3.a * fade * Opacity); c = lerp(c, t.rgb * K3.rgb, k / max(a + k - a * k, 1e-4)); a = a + k - a * k;
return float4(c, a);"""


def make_sky_over():
    m = fresh('M_CE_SkyOver', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_TRANSLUCENT)
    m.set_editor_property('two_sided', True)
    # The dome is the sky itself: no distance fog or cloud fog over it.
    m.set_editor_property('use_translucency_vertex_fog', False)
    code = custom(m, -300, 0, SKY_OVER, ['V', 'Stars', 'Night', 'C0', 'C1', 'C2', 'C3', 'K0', 'K1', 'K2', 'K3', 'S01', 'S23', 'Time',
                                         'CloudScale', 'Opacity'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(expr(m, unreal.MaterialExpressionCameraVectorWS, -700, -200), '', code, 'V')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -700, -100, parameter_name='StarColor',
              default_value=unreal.LinearColor(0.5, 0.5, 0.5, 1)), '', code, 'Stars')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 0, parameter_name='Night', default_value=0.0), '', code, 'Night')
    for i in range(4):
        link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -1000, 100 + 120 * i, parameter_name='Cloud%d' % i, texture=MASKS), '', code, 'C%d' % i)
        link(expr(m, unreal.MaterialExpressionVectorParameter, -700, 100 + 120 * i, parameter_name='CloudColor%d' % i,
                  default_value=unreal.LinearColor(1, 1, 1, 0)), 'RGBA', code, 'K%d' % i)
    for i, name in enumerate(('CloudSpeed01', 'CloudSpeed23')):
        link(expr(m, unreal.MaterialExpressionVectorParameter, -700, 600 + 120 * i, parameter_name=name,
                  default_value=unreal.LinearColor(0, 0, 0, 0)), 'RGBA', code, 'S%s' % name[-2:])
    link(expr(m, unreal.MaterialExpressionTime, -700, 850), '', code, 'Time')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 950, parameter_name='CloudScale', default_value=0.3), '', code, 'CloudScale')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 1050, parameter_name='CloudOpacity', default_value=1.0), '', code, 'Opacity')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, 0, -100, r=True, g=True, b=True, a=False)
    alpha = expr(m, unreal.MaterialExpressionComponentMask, 0, 100, r=False, g=False, b=False, a=True)
    link(code, '', rgb, '')
    link(code, '', alpha, '')
    MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(alpha, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# Leaves gone: put on a foliage species' (Megaplants') leaf slots for the world weather's bare trees (masked, nothing
# kept: Nanite draws none of those triangles, and they cast no shadow).
def make_foliage_hidden():
    m = fresh('M_CE_FoliageHidden', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_MASKED)
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('two_sided', True)
    m.set_editor_property('used_with_skeletal_mesh', True)
    m.set_editor_property('used_with_static_lighting', False)
    for prop in ('used_with_nanite', 'used_with_instanced_static_meshes', 'used_with_voxels'):
        try: m.set_editor_property(prop, True)
        except Exception: pass
    zero = expr(m, unreal.MaterialExpressionConstant, -300, 0, r=0.0)
    MEL.connect_material_property(zero, '', unreal.MaterialProperty.MP_OPACITY_MASK)
    MEL.recompile_material(m)
    save(m)


# Burnt: put on a foliage species' (Megaplants') bark and branch slots once fire weather has set it alight (its leaves
# get M_CE_FoliageHidden): charcoal, cracked with a faint glow of embers that fades with height.
def make_foliage_charred():
    m = fresh('M_CE_FoliageCharred', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', unreal.BlendMode.BLEND_OPAQUE)
    m.set_editor_property('used_with_skeletal_mesh', True)
    m.set_editor_property('used_with_static_lighting', False)
    for prop in ('used_with_nanite', 'used_with_instanced_static_meshes', 'used_with_voxels'):
        try: m.set_editor_property(prop, True)
        except Exception: pass
    pos = expr(m, unreal.MaterialExpressionWorldPosition, -700, 0)
    obj = expr(m, unreal.MaterialExpressionObjectPositionWS, -700, 150)
    time = expr(m, unreal.MaterialExpressionTime, -700, 300)
    code = expr(m, unreal.MaterialExpressionCustom, -350, 0,
        output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT4,
        code=r"""float3 p = P / 37.0;
float n = frac(sin(dot(floor(p), float3(12.9898, 78.233, 37.719))) * 43758.5453);
float m = frac(sin(dot(floor(p * 3.1), float3(39.346, 11.135, 83.155))) * 24634.6345);
float crack = step(0.9, n * 0.6 + m * 0.4);
float low = saturate(1.0 - (P.z - O.z) / 300.0);
float flicker = 0.6 + 0.4 * sin(T * 3.0 + n * 40.0);
float glow = crack * low * flicker * 6.0;
return float4(0.018 + 0.02 * m, glow, 0, 0);""")
    ins = []
    for name in ('P', 'O', 'T'):
        i = unreal.CustomInput(); i.set_editor_property('input_name', name); ins.append(i)
    code.set_editor_property('inputs', ins)
    link(pos, '', code, 'P'); link(obj, '', code, 'O'); link(time, '', code, 'T')
    base = expr(m, unreal.MaterialExpressionComponentMask, 0, -100, r=True, g=False, b=False, a=False)
    glow = expr(m, unreal.MaterialExpressionComponentMask, 0, 100, r=False, g=True, b=False, a=False)
    link(code, '', base, ''); link(code, '', glow, '')
    ember = expr(m, unreal.MaterialExpressionConstant3Vector, 0, 250, constant=unreal.LinearColor(1.0, 0.32, 0.06, 1.0))
    emis = expr(m, unreal.MaterialExpressionMultiply, 200, 150)
    link(glow, '', emis, 'A'); link(ember, '', emis, 'B')
    rough = expr(m, unreal.MaterialExpressionConstant, 200, 0, r=0.95)
    MEL.connect_material_property(base, '', unreal.MaterialProperty.MP_BASE_COLOR)
    MEL.connect_material_property(rough, '', unreal.MaterialProperty.MP_ROUGHNESS)
    MEL.connect_material_property(emis, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


ICE_COLOR = 'float3(0.55, 0.62, 0.68)'


def ice_amount(m, x, y):
    """How frozen water is (MPC_CE_Weather World.z, the world weather's Winter), a float node."""
    c = expr(m, unreal.MaterialExpressionCollectionParameter, x - 200, y, collection=WEATHER_MPC)
    c.set_editor_property('parameter_name', 'World')
    return custom(m, x, y, 'return saturate(W.z);', ['W'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1, links={'W': c})


def make_water(name='M_CE_Water', lod=False):
    m = fresh(name, unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)
    m.set_editor_property('blend_mode', B.BLEND_MASKED if lod else B.BLEND_OPAQUE)
    # Placed water (ponds, creeks) is drawn by the cells' instanced components; without this flag the game
    # silently falls back to the default material.
    m.set_editor_property('used_with_instanced_static_meshes', True)
    if lod:
        # Distant LOD water: hidden in loaded cells (they draw their own), like the other LOD materials.
        keep = custom(m, -300, -900, LOD_KEEP, ['W', 'Info', 'Mask'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        link(expr(m, unreal.MaterialExpressionWorldPosition, -600, -1000), '', keep, 'W')
        link(expr(m, unreal.MaterialExpressionVectorParameter, -600, -900, parameter_name='MaskInfo',
                  default_value=unreal.LinearColor(0, 0, 1, 1)), 'RGBA', keep, 'Info')
        link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -600, -800, parameter_name='LoadedCells',
                  texture=MASKS), '', keep, 'Mask')
        MEL.connect_material_property(keep, '', unreal.MaterialProperty.MP_OPACITY_MASK)
    world = expr(m, unreal.MaterialExpressionWorldPosition, -1600, 0)
    time = expr(m, unreal.MaterialExpressionTime, -1400, 250)
    tile = expr(m, unreal.MaterialExpressionScalarParameter, -1400, 150, parameter_name='TileScale', default_value=1.0 / 1500.0)
    flow = expr(m, unreal.MaterialExpressionVectorParameter, -1400, 350, parameter_name='Flow', default_value=unreal.LinearColor(0, 0, 0, 0))

    def layer_uvs(code, x, y, depth=None):
        """The node of a two-UV code (xy, zw)."""
        uvs = custom(m, x, y, code, ['P', 'Flow', 'Time', 'TileScale'] + (['Depth'] if depth else []),
                     output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
        link(world, '', uvs, 'P')
        link(flow, 'RGBA', uvs, 'Flow')
        link(time, '', uvs, 'Time')
        link(tile, '', uvs, 'TileScale')
        if depth:
            link(depth, '', uvs, 'Depth')
        return uvs

    def layers(code, x, y, depth=None):
        """Two samples of the type's noise map, at the UVs that Code returns."""
        uvs = layer_uvs(code, x, y, depth)
        out = []
        for i in range(2):
            uv = expr(m, unreal.MaterialExpressionComponentMask, x + 200, y + 200 * i, r=i == 0, g=i == 0, b=i == 1, a=i == 1)
            link(uvs, '', uv, '')
            # Sampled as linear colour: the game's water maps are plain RGB normal maps.
            t = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, x + 400, y + 200 * i, parameter_name='Noise',
                     texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
            link(uv, '', t, 'UVs')
            out.append(t)
        return out

    strength = expr(m, unreal.MaterialExpressionScalarParameter, -700, 400, parameter_name='NormalStrength', default_value=0.35 if lod else 0.42)
    if lod:
        normal = custom(m, -300, 0, WATER_NORMAL, ['N1', 'N2', 'Strength'])
        for i, t in enumerate(layers(WATER_UV_BROAD, -1100, 0)):
            link(t, 'RGB', normal, 'N%d' % (i + 1))
        link(strength, '', normal, 'Strength')
        MEL.connect_material_property(normal, '', unreal.MaterialProperty.MP_NORMAL)
        # Ice (the world weather's Winter): an opaque pale layer over the far water too.
        ice = ice_amount(m, -600, 300)
        MEL.connect_material_property(custom(m, -300, 300, 'return lerp(0.14, 0.3, I);', ['I'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1, links={'I': ice}), '', unreal.MaterialProperty.MP_ROUGHNESS)
        solid = ice
        MEL.connect_material_property(custom(m, -300, 400, 'return I * ICE_COLOR;'.replace('ICE_COLOR', ICE_COLOR), ['I'], links={'I': ice}), '', unreal.MaterialProperty.MP_BASE_COLOR)
        MEL.connect_material_property(ice, '', unreal.MaterialProperty.MP_OPACITY)
    else:
        # Waves, shore and crest foam (cell water: a grid with the depth in TexCoord1.x).
        m.set_editor_property('tangent_space_normal', False)
        # Placed water meshes have no depth channel: FixedDepth (>= 0) stands in for it.
        depth = custom(m, -1000, 1300, 'return FixedDepth >= 0 ? FixedDepth : UV.x;', ['UV', 'FixedDepth'],
                       output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        link(expr(m, unreal.MaterialExpressionTextureCoordinate, -1200, 1300, coordinate_index=1), '', depth, 'UV')
        fixed = expr(m, unreal.MaterialExpressionScalarParameter, -1200, 1350, parameter_name='FixedDepth', default_value=-1.0)
        link(fixed, '', depth, 'FixedDepth')
        wind = expr(m, unreal.MaterialExpressionCollectionParameter, -1200, 1400, collection=WIND_MPC)
        wind.set_editor_property('parameter_name', 'Wind')
        amp = expr(m, unreal.MaterialExpressionScalarParameter, -1200, 1500, parameter_name='WaveHeight', default_value=12.0)
        wpo = custom(m, -500, 1300, WAVES_WPO, ['P', 'Depth', 'Wind', 'Amp', 'Time'])
        link(expr(m, unreal.MaterialExpressionWorldPosition, -1200, 1200), '', wpo, 'P')
        for pin_name, node in (('Depth', depth), ('Wind', wind), ('Amp', amp), ('Time', time)):
            link(node, '', wpo, pin_name)
        ice = ice_amount(m, -800, 1900)
        # Frozen water lies still.
        MEL.connect_material_property(custom(m, -300, 1300, 'return W * (1.0 - I);', ['W', 'I'], links={'W': wpo, 'I': ice}), '', unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)
        pix = custom(m, -300, 0, WAVES_PIXEL, ['P', 'Depth', 'Wind', 'Amp', 'Time', 'Broad', 'M0', 'M1', 'NoiseMap', 'SmallUV', 'FineUV',
                                               'Strength', 'FoamDepth', 'Foam', 'Rain', 'Sp0', 'Sp1', 'Sp2', 'Sp3',
                                               'Rel', 'Behind', 'SurfaceDepth', 'Fixed', 'Flow', 'Contact', 'Detail', 'White'],
                     output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
        share_across_outputs(pix, *WATER_SHARED)
        for pin, name in (('Rain', 'Surface'), ('Sp0', 'Splash0'), ('Sp1', 'Splash1'), ('Sp2', 'Splash2'), ('Sp3', 'Splash3')):
            c = expr(m, unreal.MaterialExpressionCollectionParameter, -700, 1700, collection=WEATHER_MPC)
            c.set_editor_property('parameter_name', name)
            link(c, '', pix, pin)
        link(world, '', pix, 'P')
        for pin_name, node in (('Depth', depth), ('Wind', wind), ('Amp', amp), ('Time', time), ('Strength', strength)):
            link(node, '', pix, pin_name)
        # The broad layer's node samples two; here the second is the phased medium layer's instead.
        broad = layers(WATER_UV_BROAD, -1900, 0)[0]
        m0, m1 = layers(water_phased(WATER_UV_PHASED, WATER_MEDIUM), -1900, 300, depth)
        for pin_name, t in (('Broad', broad), ('M0', m0), ('M1', m1)):
            link(t, 'RGB', pix, pin_name)
        # The rest WAVES_PIXEL samples itself, where they show.
        link(layer_uvs(water_phased(WATER_UV_PHASED, WATER_SMALL), -1900, 600, depth), '', pix, 'SmallUV')
        link(layer_uvs(WATER_UV_FINE, -1900, 900), '', pix, 'FineUV')
        link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -700, 0, parameter_name='Noise', texture=NORMAL,
                  sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL), '', pix, 'NoiseMap')
        rel = expr(m, unreal.MaterialExpressionWorldPosition, -700, 1800,
                   world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE)
        surface_depth = expr(m, unreal.MaterialExpressionPixelDepth, -700, 1950)
        # Everything opaque behind the surface: terrain, rocks, boats, characters. (Nothing there, or a pass without it: far.)
        behind_depth = expr(m, unreal.MaterialExpressionSceneDepthWithoutWater, -700, 1900, fallback_depth=1000000.0)
        for pin_name, node in (('Rel', rel), ('Behind', behind_depth), ('SurfaceDepth', surface_depth), ('Fixed', fixed)):
            link(node, '', pix, pin_name)
        link(flow, 'RGBA', pix, 'Flow')
        # Contact: (strength, width in cm).
        link(expr(m, unreal.MaterialExpressionVectorParameter, -700, 600, parameter_name='ContactFoam',
                  default_value=unreal.LinearColor(1, 16, 0, 0)), 'RGBA', pix, 'Contact')
        link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 650, parameter_name='Detail', default_value=1.0), '', pix, 'Detail')
        link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 700, parameter_name='WhiteWater', default_value=1.0), '', pix, 'White')
        link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 500, parameter_name='FoamDepth', default_value=35.0), '', pix, 'FoamDepth')
        link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 550, parameter_name='Foam', default_value=1.0), '', pix, 'Foam')
        n = expr(m, unreal.MaterialExpressionComponentMask, 0, -100, r=True, g=True, b=True, a=False)
        foam = expr(m, unreal.MaterialExpressionComponentMask, 0, 100, r=False, g=False, b=False, a=True)
        link(pix, '', n, '')
        link(pix, '', foam, '')
        # Ice (the world weather's Winter): the surface flattens and turns to an opaque pale layer.
        MEL.connect_material_property(custom(m, 200, -100, 'return normalize(lerp(N, float3(0, 0, 1), I * 0.85));', ['N', 'I'], links={'N': n, 'I': ice}),
                                      '', unreal.MaterialProperty.MP_NORMAL)
        # Foam: an opaque, rough, white layer over the water (single-layer water blends to it by Opacity).
        MEL.connect_material_property(custom(m, 200, 200, 'return lerp(F * float3(0.5, 0.5, 0.48), ICE_COLOR, I);'.replace('ICE_COLOR', ICE_COLOR),
                                             ['F', 'I'], links={'F': foam, 'I': ice}), '', unreal.MaterialProperty.MP_BASE_COLOR)
        # Rougher with distance, standing in for the ripples too small to see there: they spread the sun's glitter
        # into a broad path (without them it shrank to a thin, dim line).
        MEL.connect_material_property(custom(m, 200, 350, 'return lerp(lerp(0.05 + 0.09 * sqrt(saturate(Z / 20000.0)), 0.7, F), 0.3, I);',
                                             ['F', 'I', 'Z'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1,
                                             links={'F': foam, 'I': ice, 'Z': surface_depth}), '', unreal.MaterialProperty.MP_ROUGHNESS)
        solid = custom(m, 200, 450, 'return max(F, I);', ['F', 'I'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1,
                       links={'F': foam, 'I': ice})
        MEL.connect_material_property(solid, '', unreal.MaterialProperty.MP_OPACITY)
        glow = custom(m, -400, 1100, WAVES_GLOW, ['P', 'Depth', 'Wind', 'Amp', 'Time', 'Rel', 'Strength'],
                      output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        for pin_name, node in (('P', world), ('Depth', depth), ('Wind', wind), ('Amp', amp), ('Time', time), ('Rel', rel)):
            link(node, '', glow, pin_name)
        link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 1100, parameter_name='CrestLight', default_value=1.0), '', glow, 'Strength')
    # Water reflects 2% head on (index 1.33, which also sets the refraction); foam and ice like other surfaces. Less
    # under trees and roofs: what screen-space reflections miss falls back to the open sky.
    if lod:
        MEL.connect_material_property(custom(m, 200, 550, 'return lerp(0.255, 0.5, S);', ['S'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1,
                                             links={'S': solid}), '', unreal.MaterialProperty.MP_SPECULAR)
    else:
        sky = add_sky_occlusion(m, WATER_OCCLUSION)
        share_across_outputs(sky, *WATER_SHARED)
        MEL.connect_material_property(custom(m, 200, 550, 'return lerp(0.255, 0.5, S) * lerp(0.35, 1.0, O);', ['S', 'O'],
                                             output=unreal.CustomMaterialOutputType.CMOT_FLOAT1, links={'S': solid, 'O': sky}),
                                      '', unreal.MaterialProperty.MP_SPECULAR)
    out = expr(m, unreal.MaterialExpressionSingleLayerWaterMaterialOutput, 0, 600)
    # Optics from the water type (UCEAssetCache::WaterOptics): Scattering and Absorption per metre, PhaseG how far
    # sunlight carries on forwards; SurfaceOpacity (its shallow alpha) clouds even shallow water. The engine's
    # coefficients are per centimetre.
    scattering = expr(m, unreal.MaterialExpressionVectorParameter, -700, 850, parameter_name='Scattering', default_value=unreal.LinearColor(0.02, 0.03, 0.02, 0))
    absorption = expr(m, unreal.MaterialExpressionVectorParameter, -700, 1000, parameter_name='Absorption', default_value=unreal.LinearColor(0.5, 0.4, 0.5, 0))
    if lod:
        scatter = custom(m, -150, 650, 'return S * 0.01;', ['S'], links={'S': scattering})
    else:
        # The engine gives the scattered light no occlusion, so what the sky's share loses is absorbed instead (by the
        # square root: sunlight shares the coefficient). The crests' glow goes with it.
        scatter = custom(m, -150, 650, 'return S * 0.01 * sqrt(CEWaterSky) * (1.0 + G * float3(0.6, 1.2, 1.1));', ['S', 'G'],
                         links={'S': scattering, 'G': glow})
        share_across_outputs(scatter, *WATER_SHARED)
    if lod:
        absorb = custom(m, -150, 750, 'return A * 0.01;', ['A'], links={'A': absorption})
    else:
        # Bed: the loss of a wet, green stream bed (UCEAssetCache::WaterBedTint; none but on creeks), as an optical depth
        # whatever the water's own. Spread over the water in front of the bed, growing from nothing at the edge to all of it
        # from 12 cm on. (Not by ColorScaleBehindWater: the engine fades that in over 50 cm, deeper than a creek.)
        bed = expr(m, unreal.MaterialExpressionVectorParameter, -700, 1150, parameter_name='BedTint', default_value=unreal.LinearColor(0, 0, 0, 0))
        absorb = custom(m, -150, 750, 'return (A + S * (1.0 - sqrt(CEWaterSky))) * 0.01 + Bed / CEWaterBed;', ['A', 'S', 'Bed'],
                        links={'A': absorption, 'S': scattering, 'Bed': bed})
        share_across_outputs(absorb, *WATER_SHARED)
    behind = custom(m, -150, 850, 'return 1.0 - saturate(A);', ['A'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    link(expr(m, unreal.MaterialExpressionScalarParameter, -400, 900, parameter_name='SurfaceOpacity', default_value=0.0), '', behind, 'A')
    pins = MEL.get_material_expression_input_names(out) if hasattr(MEL, 'get_material_expression_input_names') else []
    unreal.log('CreateMaterials: water output pins %s' % (pins,))
    def pin(*names):
        for n in names:
            if not pins or n in pins:
                return n
        return names[0]
    link(scatter, '', out, pin('Scattering Coefficients', 'ScatteringCoefficients'))
    link(absorb, '', out, pin('Absorption Coefficients', 'AbsorptionCoefficients'))
    link(expr(m, unreal.MaterialExpressionScalarParameter, -400, 1000, parameter_name='PhaseG', default_value=0.2), '', out, pin('PhaseG', 'Phase G'))
    link(behind, '', out, pin('ColorScaleBehindWater', 'Color Scale Behind Water'))
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# Precipitation (rain, snow, ash): every quad of a fixed mesh is one particle. Its seed (TexCoord1.xy, TexCoord2.x)
# places it in a box that wraps round the camera; Phase (box fractions, advanced on the CPU by fall velocity x time)
# moves them all. Rain streaks stretch along the fall direction and turn to face the camera; snow faces it fully.
PRECIP_WPO = r"""
float3 seed = float3(S1.x, S1.y, S2.x);
float3 rel = (frac(seed + Phase - Cam / Box) - 0.5) * Box;
float h = frac(sin(dot(seed, float3(12.9898, 78.233, 37.719))) * 43758.5453);
float ang = Swirl.z * Time + h * 6.2831853;
rel.xy += float2(cos(ang), sin(ang)) * lerp(Swirl.x, Swirl.y, frac(h * 7.31));
float2 c = Corner - 0.5;
float3 toCam = normalize(-rel + float3(0.001, 0.002, 0.003));
float3 axis = Snow > 0.5 ? float3(0, 0, 1) : normalize(Fall);
float3 across = normalize(cross(axis, toCam));
axis = Snow > 0.5 ? cross(toCam, across) : axis;
float keep = S2.y < Count ? 1.0 : 0.0;
// Outer cascades (Inner = the next smaller box) leave the inside to it.
if (Inner > 0.0 && length(rel) < 0.3 * Inner) keep = 0.0;
// Under a roof: a top-down depth capture round the camera (OccInfo = its centre xy and height relative to the camera,
// and its width; cm).
float2 ouv = float2((rel.y - OccInfo.y) / OccInfo.z + 0.5, -(rel.x - OccInfo.x) / OccInfo.z + 0.5);
if (OccOn > 0.5 && all(ouv > 0.0) && all(ouv < 1.0))
{
    // The highest roof within 60 cm: the capture is sharp enough to find every gap between a ruined roof's boards, which
    // the game's coarser map never let rain through.
    float depth = Texture2DSampleLevel(Occ, OccSampler, ouv, 0).r;
    for (int k = 0; k < 8; ++k)
    {
        float2 o = float2(cos(k * 0.7854), sin(k * 0.7854)) * (60.0 / OccInfo.z);
        depth = min(depth, Texture2DSampleLevel(Occ, OccSampler, ouv + o, 0).r);
    }
    if (rel.z < OccInfo.w - depth - 30.0) keep = 0.0;
}
float3 pos = rel + (across * c.x * Size.x - axis * c.y * Size.y) * keep;
return pos - Orig;
"""

PRECIP_PIXEL = r"""
float n = Sub.x * Sub.y;
float idx = floor(frac(S1.x * 13.17 + S1.y * 7.31) * n);
float2 cell = float2(fmod(idx, Sub.x), floor(idx / Sub.x));
float4 t = Texture2DSample(Tex, TexSampler, (Corner + cell) / Sub);
float d = length(Rel);
float near = Inner > 0.0 ? saturate((d - 0.35 * Inner) / (0.15 * Inner)) : saturate((d - 20.0) / 60.0);
float fade = near * saturate((0.5 * Box - d) / (0.15 * Box));
return float4(t.rgb * Light, t.a * Alpha * fade);
"""


DRIFT = r"""
// Drifts (FCEDrifts): banks of snow, or sand in a sand storm (S.w over S.y). Wind-packed snow with a soft sheen;
// sand in ripples across the wind it came in (Drift.xy), a few centimetres apart. Prints press in as on the ground.
struct FD
{
    float hash(float2 i) { return frac(sin(dot(i, float2(12.9898, 78.233))) * 43758.5453); }
    float noise(float2 q)
    {
        float2 i = floor(q), f = frac(q);
        f = f * f * (3.0 - 2.0 * f);
        return lerp(lerp(hash(i), hash(i + float2(1, 0)), f.x), lerp(hash(i + float2(0, 1)), hash(i + float2(1, 1)), f.x), f.y);
    }
};
FD d;
float sandy = saturate(S.w * (1.0 - S.y) / max(S.y + S.w * (1.0 - S.y), 1e-3));
float n = 0.6 * d.noise(P.xy / 90.0) + 0.4 * d.noise(P.xy / 23.0 + 7.1);
float2 wd = normalize(Drift.xy + float2(1e-4, 0));
float along = dot(P.xy, wd), across = dot(P.xy, float2(-wd.y, wd.x));
float wob = (d.noise(float2(across / 60.0, along / 200.0)) - 0.5) * 40.0;
float phase = (along + wob) / 9.0 * 6.2831853;
float rip = sin(phase);
float fw = length(fwidth(P));
float fine = 1.0 - smoothstep(1.0, 4.0, fw);
float printWin = PrC.w > 0.5 ? 1.0 - smoothstep(PrC.z * 0.38, PrC.z * 0.46, max(abs(P.x - PrC.x), abs(P.y - PrC.y))) : 0.0;
float pressed = printWin > 0.0 ? Texture2DSampleLevel(Pr, PrSampler, P.xy / max(PrC.z, 1.0), 0).r * printWin * smoothstep(0.5, 0.8, N.z) : 0.0;
if (Mode < 0.5)
{
    float3 snowC = float3(0.82, 0.84, 0.88) * (0.95 + 0.08 * n);
    float3 sandC = float3(0.62, 0.49, 0.32) * (0.85 + 0.3 * n);
    float3 c = lerp(snowC, sandC, sandy);
    c *= 1.0 + sandy * 0.07 * rip * fine;
    c = lerp(c, c * lerp(float3(0.5, 0.56, 0.68), float3(0.7, 0.64, 0.58), sandy), saturate(pressed));
    return float3(c);
}
if (Mode < 1.5) return float3(lerp(0.6, 0.92, sandy), 0, 0);
// Normal (tangent space: tangent along world x, so near enough world x and y): ripples' slopes, a little lumpiness.
float2 g = wd * cos(phase) * 0.35 * sandy * fine;
g += (float2(d.noise(P.xy / 31.0 + 3.3), d.noise(P.xy / 31.0 + 9.7)) - 0.5) * 0.12;
return normalize(float3(g.x, -g.y, 1.0));
"""


DRIFT_WPO = r"""
// Whoever wades through a drift presses it down round them (FCEDrifts lays its collision a little under the surface,
// so feet sink in; this shapes the hollow round each one). Pn = (x, y, feet z, radius); radius 0: none. The vertex
// colour's red is the snow's depth there (cm / 510), so a hollow never goes deeper than the snow.
float depth = Col.r * 510.0;
float4 q[8] = { P0, P1, P2, P3, P4, P5, P6, P7 };
float dip = 0.0;
for (int i = 0; i < 8; i++)
{
    if (q[i].w <= 0.0) continue;
    float d = length(P.xy - q[i].xy);
    float near = 1.0 - smoothstep(q[i].w * 0.35, q[i].w, d);
    float level = 1.0 - smoothstep(70.0, 170.0, abs(P.z - q[i].z));
    float want = clamp(P.z - (q[i].z - 4.0), 0.0, min(depth * 0.85, 50.0));
    dip = max(dip, want * near * level);
}
return float3(0, 0, -dip);
"""


def make_drift():
    m = fresh('M_CE_Drift', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('used_with_static_lighting', False)
    wpo = custom(m, -300, 700, DRIFT_WPO, ['P', 'Col', 'P0', 'P1', 'P2', 'P3', 'P4', 'P5', 'P6', 'P7'])
    link(expr(m, unreal.MaterialExpressionWorldPosition, -800, 700), '', wpo, 'P')
    link(expr(m, unreal.MaterialExpressionVertexColor, -800, 750), '', wpo, 'Col')
    for i in range(8):
        v = expr(m, unreal.MaterialExpressionVectorParameter, -800, 800 + 50 * i, parameter_name='Push%d' % i,
                 default_value=unreal.LinearColor(0, 0, 0, 0))
        link(v, 'RGBA', wpo, 'P%d' % i)
    MEL.connect_material_property(wpo, '', unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)
    outs = []
    for mode, y in ((0, -300), (1, 0), (2, 300)):
        node = custom(m, -300, y, DRIFT, ['P', 'N', 'S', 'Drift', 'Pr', 'PrC', 'Mode'])
        link(expr(m, unreal.MaterialExpressionWorldPosition, -800, y), '', node, 'P')
        link(expr(m, unreal.MaterialExpressionVertexNormalWS, -800, y + 50), '', node, 'N')
        for pin, name, dy in (('S', 'Surface', 100), ('Drift', 'Drift', 150), ('PrC', 'Prints', 200)):
            c = expr(m, unreal.MaterialExpressionCollectionParameter, -800, y + dy, collection=WEATHER_MPC)
            c.set_editor_property('parameter_name', name)
            link(c, '', node, pin)
        link(expr(m, unreal.MaterialExpressionTextureObject, -800, y + 250, texture=PRINTS), '', node, 'Pr')
        link(expr(m, unreal.MaterialExpressionConstant, -800, y + 280, r=float(mode)), '', node, 'Mode')
        outs.append(node)
    MEL.connect_material_property(outs[0], '', unreal.MaterialProperty.MP_BASE_COLOR)
    rough = expr(m, unreal.MaterialExpressionComponentMask, 0, 0, r=True, g=False, b=False, a=False)
    link(outs[1], '', rough, '')
    MEL.connect_material_property(rough, '', unreal.MaterialProperty.MP_ROUGHNESS)
    MEL.connect_material_property(outs[2], '', unreal.MaterialProperty.MP_NORMAL)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, 0, 200, r=0.35), '', unreal.MaterialProperty.MP_SPECULAR)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


def make_precip():
    m = fresh('M_CE_Precip', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('blend_mode', B.BLEND_TRANSLUCENT)
    # After motion blur: outside the temporal anti-aliasing history, which smeared the flakes and streaks behind the
    # view when running or turning (they carry no motion vectors), so precipitation seemed not to keep up.
    m.set_editor_property('translucency_pass', unreal.MaterialTranslucencyPass.MTP_AFTER_MOTION_BLUR)
    m.set_editor_property('two_sided', True)
    def vec(name, x, y, value=(0, 0, 0, 0)):
        return expr(m, unreal.MaterialExpressionVectorParameter, x, y, parameter_name=name, default_value=unreal.LinearColor(*value))
    def scal(name, x, y, value=0.0):
        return expr(m, unreal.MaterialExpressionScalarParameter, x, y, parameter_name=name, default_value=value)
    s1 = expr(m, unreal.MaterialExpressionTextureCoordinate, -1200, 0, coordinate_index=1)
    s2 = expr(m, unreal.MaterialExpressionTextureCoordinate, -1200, 100, coordinate_index=2)
    corner = expr(m, unreal.MaterialExpressionTextureCoordinate, -1200, 200, coordinate_index=0)
    wpo = custom(m, -400, 400, PRECIP_WPO, ['S1', 'S2', 'Corner', 'Phase', 'Cam', 'Box', 'Swirl', 'Time', 'Fall', 'Snow',
                                           'Count', 'Size', 'Orig', 'Occ', 'OccInfo', 'OccOn', 'Inner'])
    link(s1, '', wpo, 'S1'); link(s2, '', wpo, 'S2'); link(corner, '', wpo, 'Corner')
    link(vec('Phase', -900, 300), 'RGB', wpo, 'Phase')
    link(expr(m, unreal.MaterialExpressionCameraPositionWS, -900, 400), '', wpo, 'Cam')
    box = scal('Box', -900, 500, 1700.0)
    link(box, '', wpo, 'Box')
    link(vec('Swirl', -900, 600), 'RGB', wpo, 'Swirl')
    link(expr(m, unreal.MaterialExpressionTime, -900, 700), '', wpo, 'Time')
    link(vec('Fall', -900, 800, (0, 0, -1, 0)), 'RGB', wpo, 'Fall')
    link(scal('Snow', -900, 900), '', wpo, 'Snow')
    link(scal('Count', -900, 1200, 0.0), '', wpo, 'Count')
    inner = scal('Inner', -900, 1100, 0.0)
    link(inner, '', wpo, 'Inner')
    size = vec('Size', -900, 1300, (2, 30, 0, 0))
    size_rg = expr(m, unreal.MaterialExpressionComponentMask, -700, 1300, r=True, g=True, b=False, a=False)
    link(size, '', size_rg, '')
    link(size_rg, '', wpo, 'Size')
    link(expr(m, unreal.MaterialExpressionWorldPosition, -900, 1400,
              world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE_NO_OFFSETS), '', wpo, 'Orig')
    link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -900, 1500, parameter_name='Occlusion', texture=WHITE), '', wpo, 'Occ')
    link(vec('OcclusionInfo', -900, 1600, (0, 0, 1, 0)), 'RGBA', wpo, 'OccInfo')
    link(scal('OcclusionOn', -900, 1700, 0.0), '', wpo, 'OccOn')
    MEL.connect_material_property(wpo, '', unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)

    pix = custom(m, -400, -300, PRECIP_PIXEL, ['S1', 'Corner', 'Sub', 'Tex', 'Light', 'Alpha', 'Rel', 'Box', 'Inner'],
                 output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(s1, '', pix, 'S1'); link(corner, '', pix, 'Corner')
    link(inner, '', pix, 'Inner')
    sub = vec('SubUV', -900, -500, (1, 1, 0, 0))
    sub_rg = expr(m, unreal.MaterialExpressionComponentMask, -700, -500, r=True, g=True, b=False, a=False)
    link(sub, '', sub_rg, '')
    link(sub_rg, '', pix, 'Sub')
    link(expr(m, unreal.MaterialExpressionTextureObjectParameter, -900, -400, parameter_name='Texture', texture=WHITE), '', pix, 'Tex')
    link(vec('Light', -900, -300, (1, 1, 1, 1)), 'RGB', pix, 'Light')
    link(scal('Alpha', -900, -200, 1.0), '', pix, 'Alpha')
    link(expr(m, unreal.MaterialExpressionWorldPosition, -900, -100,
              world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE), '', pix, 'Rel')
    link(box, '', pix, 'Box')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, -150, -350, r=True, g=True, b=True, a=False)
    alpha = expr(m, unreal.MaterialExpressionComponentMask, -150, -250, r=False, g=False, b=False, a=True)
    link(pix, '', rgb, ''); link(pix, '', alpha, '')
    MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(alpha, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)

FIRE_SPRITE = r"""
// A soft, noisy blob (flame tongue, ember spark or smoke puff) from the particle's colour; each particle's own
// noise (Rnd) so neighbours differ, scrolling up so flames lick and smoke churns.
float2 c = UV * 2.0 - 1.0;
float2 q = UV * 3.0 + float2(Rnd * 17.0, Rnd * 29.0) + float2(0.0, Time * Speed);
float2 i = floor(q), f = frac(q);
f = f * f * (3.0 - 2.0 * f);
#define HASH(v) frac(sin(dot(v, float2(127.1, 311.7))) * 43758.5453)
float n = lerp(lerp(HASH(i), HASH(i + float2(1, 0)), f.x), lerp(HASH(i + float2(0, 1)), HASH(i + float2(1, 1)), f.x), f.y);
float2 q2 = q * 2.1 + 5.3;
i = floor(q2); f = frac(q2); f = f * f * (3.0 - 2.0 * f);
n = n * 0.65 + 0.35 * lerp(lerp(HASH(i), HASH(i + float2(1, 0)), f.x), lerp(HASH(i + float2(0, 1)), HASH(i + float2(1, 1)), f.x), f.y);
#undef HASH
// Flames taper upward (sprite v = 0 at the top); round for sparks and smoke.
float2 s = c * float2(1.0 + Taper * (1.0 - UV.y), 1.0);
float d = length(s + (n - 0.5) * Wobble);
float a = saturate(1.0 - d);
a = a * a * saturate(n * 1.6 - 0.15 + (1.0 - Wobble));
return float4(Color, saturate(Alpha * a));
"""


# A sprite's normal (tangent space, sprite UV): a rounded puff or flame tongue (Bulge: how domed; Taper narrows it
# upward as FIRE_SPRITE does) roughened by the same scrolling noise FIRE_SPRITE draws it with (denser = nearer the
# viewer, so the normal leans off the noise's slope, by Bump).
SPRITE_NORMAL = r"""
struct CESmokeNoise
{
    float Hash(float2 v) { return frac(sin(dot(v, float2(127.1, 311.7))) * 43758.5453); }
    float Value(float2 p)
    {
        float2 i = floor(p), f = frac(p);
        f = f * f * (3.0 - 2.0 * f);
        return lerp(lerp(Hash(i), Hash(i + float2(1, 0)), f.x), lerp(Hash(i + float2(0, 1)), Hash(i + float2(1, 1)), f.x), f.y);
    }
    float Fbm(float2 q) { return Value(q) * 0.65 + 0.35 * Value(q * 2.1 + 5.3); }
};
CESmokeNoise Noise;
float2 c = (UV * 2.0 - 1.0) * float2(1.0 + Taper * (1.0 - UV.y), 1.0);
float2 q = UV * 3.0 + float2(Rnd * 17.0, Rnd * 29.0) + float2(0.0, Time * Speed);
const float e = 0.02;
float n0 = Noise.Fbm(q);
float2 g = float2(Noise.Fbm(q + float2(e * 3.0, 0)) - n0, Noise.Fbm(q + float2(0, e * 3.0)) - n0) / e;
float3 nrm = float3(c * Bulge, sqrt(saturate(1.0 - dot(c, c))) + 0.15);
nrm.xy -= g * Bump;
return normalize(nrm);
"""


def make_particle(name, additive):
    """Niagara sprite materials for fire: additive flames and embers (HDR particle colour), translucent smoke."""
    m = fresh(name, unreal.Material, unreal.MaterialFactoryNew())
    # Flames give light (unlit, additive); smoke takes it (lit by the fires and the sky, cheaply per vertex).
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT if additive else unreal.MaterialShadingModel.MSM_DEFAULT_LIT)
    m.set_editor_property('blend_mode', B.BLEND_ADDITIVE if additive else B.BLEND_TRANSLUCENT)
    if not additive:
        # Per pixel and directional: the puff's normal (SMOKE_NORMAL) shades it lit side to dark side.
        m.set_editor_property('translucency_lighting_mode', unreal.TranslucencyLightingMode.TLM_VOLUMETRIC_DIRECTIONAL)
    m.set_editor_property('two_sided', True)
    m.set_editor_property('used_with_niagara_sprites', True)
    node = custom(m, -400, 0, FIRE_SPRITE, ['UV', 'Color', 'Alpha', 'Rnd', 'Time', 'Speed', 'Taper', 'Wobble'],
                  output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(expr(m, unreal.MaterialExpressionTextureCoordinate, -900, -200), '', node, 'UV')
    pc = expr(m, unreal.MaterialExpressionParticleColor, -900, -100)
    link(pc, '', node, 'Color')
    link(pc, 'A', node, 'Alpha')
    link(expr(m, unreal.MaterialExpressionParticleRandom, -900, 0), '', node, 'Rnd')
    link(expr(m, unreal.MaterialExpressionTime, -900, 100), '', node, 'Time')
    link(expr(m, unreal.MaterialExpressionConstant, -900, 200, r=1.6 if additive else 0.35), '', node, 'Speed')
    link(expr(m, unreal.MaterialExpressionConstant, -900, 300, r=0.9 if additive else 0.0), '', node, 'Taper')
    link(expr(m, unreal.MaterialExpressionConstant, -900, 400, r=0.55 if additive else 0.8), '', node, 'Wobble')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, -150, -50, r=True, g=True, b=True, a=False)
    alpha = expr(m, unreal.MaterialExpressionComponentMask, -150, 50, r=False, g=False, b=False, a=True)
    link(node, '', rgb, ''); link(node, '', alpha, '')
    normal = custom(m, -400, 500, SPRITE_NORMAL, ['UV', 'Rnd', 'Time', 'Speed', 'Taper', 'Bulge', 'Bump'],
                    output=unreal.CustomMaterialOutputType.CMOT_FLOAT3)
    link(expr(m, unreal.MaterialExpressionTextureCoordinate, -900, 500), '', normal, 'UV')
    link(expr(m, unreal.MaterialExpressionParticleRandom, -900, 600), '', normal, 'Rnd')
    link(expr(m, unreal.MaterialExpressionTime, -900, 700), '', normal, 'Time')
    link(expr(m, unreal.MaterialExpressionConstant, -900, 800, r=1.6 if additive else 0.35), '', normal, 'Speed')
    link(expr(m, unreal.MaterialExpressionConstant, -900, 900, r=0.9 if additive else 0.0), '', normal, 'Taper')
    link(expr(m, unreal.MaterialExpressionConstant, -900, 1000, r=0.8), '', normal, 'Bulge')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -900, 1100, parameter_name='FlameBump' if additive else 'SmokeBump',
              default_value=0.2 if additive else 0.12), '', normal, 'Bump')
    if additive:
        # Additive: the colour itself fades (opacity isn't used). Self-lit, so the normal shades the glow itself: hottest
        # and brightest where the flame faces the viewer, cooler (redder, dimmer) where it turns away at its edges.
        mul = expr(m, unreal.MaterialExpressionMultiply, 50, -50)
        link(rgb, '', mul, 'A'); link(alpha, '', mul, 'B')
        shade = custom(m, 250, -50, 'float k = pow(saturate(N.z), 0.7); return Rgb * lerp(Edge, 1.15, k);', ['Rgb', 'N', 'Edge'],
                       output=unreal.CustomMaterialOutputType.CMOT_FLOAT3)
        link(mul, '', shade, 'Rgb')
        link(normal, '', shade, 'N')
        link(expr(m, unreal.MaterialExpressionVectorParameter, 50, 150, parameter_name='FlameEdge',
                  default_value=unreal.LinearColor(0.75, 0.35, 0.15, 1)), 'RGB', shade, 'Edge')
        MEL.connect_material_property(shade, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    else:
        MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_BASE_COLOR)
        MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, 50, 150, r=1.0), '', unreal.MaterialProperty.MP_ROUGHNESS)
        MEL.connect_material_property(normal, '', unreal.MaterialProperty.MP_NORMAL)
        MEL.connect_material_property(alpha, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


def make_tracer(name='M_CE_Tracer'):
    """A shot's tracer and a muzzle's flash card: unlit, additive, Color (HDR) times a soft falloff across the beam
    (a cylinder's U runs around it: bright where it faces the view)."""
    m = fresh(name, unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('blend_mode', B.BLEND_ADDITIVE)
    m.set_editor_property('two_sided', True)
    node = custom(m, -400, 0, """float f = saturate(abs(dot(normalize(N), normalize(V))));
return Color * pow(f, 3.0);""", ['N', 'V', 'Color'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT3)
    link(expr(m, unreal.MaterialExpressionVertexNormalWS, -900, -100), '', node, 'N')
    link(expr(m, unreal.MaterialExpressionCameraVectorWS, -900, 0), '', node, 'V')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -900, 100, parameter_name='Color',
              default_value=unreal.LinearColor(8.0, 4.5, 1.6, 1.0)), '', node, 'Color')
    MEL.connect_material_property(node, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


PRINT_STAMP = """// One print, in the print map (UV 0..1 over its box; the box is turned by the canvas). Value = how far pressed (rim < 0),
// opacity = how much of the old map it replaces. Shape: 0 a boot or shoe (toes at the box's top, V = 0; heel at the bottom),
// 1 a paw, hoof or crater (round, with a rim), 2 something laid or dragged (a soft-edged oval).
float2 p = UV * 2.0 - 1.0;
float v = 0.0, a = 0.0;
if (Shape < 0.5)
{
    // Ball of the foot (front 60%) and heel, with a narrower arch between.
    float ball = length(float2(p.x / 0.9, (p.y + 0.32) / 0.68));
    float heel = length(float2(p.x / 0.72, (p.y - 0.62) / 0.36));
    float arch = length(float2(p.x / 0.5, (p.y - 0.22) / 0.4));
    float inside = min(min(ball, heel), arch);
    a = 1.0 - smoothstep(0.82, 1.0, inside);
    // Tread: bars across the sole.
    v = a * (0.85 + 0.15 * step(0.5, frac(p.y * 6.0)));
}
else if (Shape < 1.5)
{
    float d = length(p);
    v = (1.0 - smoothstep(0.55, 0.8, d)) - 0.35 * exp(-pow((d - 0.88) / 0.09, 2.0));
    a = 1.0 - smoothstep(0.9, 1.0, d);
}
else
{
    float d = length(p);
    a = 1.0 - smoothstep(0.6, 1.0, d);
    v = a;
}
return float2(v * Depth, saturate(a * Strength));"""


def make_print_materials():
    """M_CE_PrintStamp draws one print into RT_CE_Prints (Shape, Depth, Strength); M_CE_PrintFade fades the whole map
    (Amount = the share it loses this step). Both unlit translucent, drawn with a canvas."""
    m = fresh('M_CE_PrintStamp', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('blend_mode', B.BLEND_TRANSLUCENT)
    node = custom(m, -300, 0, PRINT_STAMP, ['UV', 'Shape', 'Depth', 'Strength'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT2)
    link(expr(m, unreal.MaterialExpressionTextureCoordinate, -600, 0, coordinate_index=0), '', node, 'UV')
    for i, (name, value) in enumerate((('Shape', 0.0), ('Depth', 1.0), ('Strength', 1.0))):
        link(expr(m, unreal.MaterialExpressionScalarParameter, -600, 100 + 100 * i, parameter_name=name, default_value=value), '', node, name)
    v = expr(m, unreal.MaterialExpressionComponentMask, 0, -50, r=True, g=False, b=False, a=False)
    a = expr(m, unreal.MaterialExpressionComponentMask, 0, 50, r=False, g=True, b=False, a=False)
    link(node, '', v, '')
    link(node, '', a, '')
    MEL.connect_material_property(v, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(a, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)
    m = fresh('M_CE_PrintFade', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('blend_mode', B.BLEND_TRANSLUCENT)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionConstant, -300, 0, r=0.0), '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(expr(m, unreal.MaterialExpressionScalarParameter, -300, 100, parameter_name='Amount', default_value=0.03),
                                  '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


WORKSHOP_GHOST = '''
// Workshop highlight, drawn over an object's own materials (overlay): a tint with a bright rim, gently pulsing.
float rim = pow(1.0 - saturate(abs(dot(normalize(N), normalize(V)))), 2.0);
float pulse = 0.85 + 0.15 * sin(T * 5.0);
return float4(Color.rgb * (0.6 + 2.0 * rim) * pulse, saturate(0.18 + 0.55 * rim) * Alpha);
'''


def make_workshop_ghost():
    """M_CE_WorkshopGhost: the workshop's highlight on held and selected objects (an overlay material): Color (rgb, a)."""
    m = fresh('M_CE_WorkshopGhost', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('blend_mode', B.BLEND_TRANSLUCENT)
    m.set_editor_property('used_with_instanced_static_meshes', True)
    node = custom(m, -300, 0, WORKSHOP_GHOST, ['N', 'V', 'T', 'Color', 'Alpha'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(expr(m, unreal.MaterialExpressionVertexNormalWS, -600, 0), '', node, 'N')
    link(expr(m, unreal.MaterialExpressionCameraVectorWS, -600, 100), '', node, 'V')
    link(expr(m, unreal.MaterialExpressionTime, -600, 200), '', node, 'T')
    color = expr(m, unreal.MaterialExpressionVectorParameter, -600, 300, parameter_name='Color',
                 default_value=unreal.LinearColor(0.2, 1.0, 0.35, 1.0))
    link(color, '', node, 'Color')
    link(color, 'A', node, 'Alpha')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, 0, -50, r=True, g=True, b=True, a=False)
    a = expr(m, unreal.MaterialExpressionComponentMask, 0, 50, r=False, g=False, b=False, a=True)
    link(node, '', rgb, '')
    link(node, '', a, '')
    MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(a, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)



WORKSHOP_OUTLINE = """
// Workshop highlight: the edges of what's looked at, from its shapes drawn only into custom depth (unseen copies of
// what's drawn, so a grown tree's own branches): a line round its silhouette (bright where nothing is in front of it,
// faint through what is), lines where its own depth steps (inner edges), a faint wash over what of it is seen, pulsing.
// Depths in cm; nothing in custom depth reads very far.
const float Far = 1e6;
float cd = CD.r;
float sd = SD.r;
float3 scene = Scene.rgb;
int R = clamp((int)round(Width * View.ViewSizeAndInvSize.y / 720.0), 1, 4);
float a = 0.0;
if (cd < Far)
{
    bool seen = cd <= sd * 1.01 + 5.0;
    float l = SceneTextureFetch(PPI_CustomDepth, float2(-1, 0)).r, r = SceneTextureFetch(PPI_CustomDepth, float2(1, 0)).r;
    float u = SceneTextureFetch(PPI_CustomDepth, float2(0, -1)).r, d = SceneTextureFetch(PPI_CustomDepth, float2(0, 1)).r;
    if (max(max(l, r), max(u, d)) >= Far)
        a = seen ? 0.95 : 0.35; // its silhouette's inner side
    else if (seen)
    {
        float step = abs(l + r + u + d - 4.0 * cd) / cd;
        a = max(0.12, saturate((step - 0.03) * 12.0) * 0.7);
    }
}
else
{
    // Its silhouette's outer side: the nearest of its depths within R pixels.
    float nearD = Far, nearR = 99.0;
    [loop] for (int y = -R; y <= R; ++y)
    {
        [loop] for (int x = -R; x <= R; ++x)
        {
            float rr = x * x + y * y;
            if (rr > R * R + 0.5) continue;
            float o = SceneTextureFetch(PPI_CustomDepth, float2(x, y)).r;
            if (o < Far) { nearD = min(nearD, o); nearR = min(nearR, sqrt(rr)); }
        }
    }
    if (nearD < Far)
        a = (nearD <= sd * 1.01 + 5.0 ? 0.95 : 0.35) * (1.0 - 0.5 * saturate((nearR - 1.0) / max(R - 1.0, 1.0)));
}
float pulse = 0.82 + 0.18 * sin(T * 5.0);
return lerp(scene, Color.rgb, saturate(a * pulse * Color.a));
"""


def make_workshop_outline():
    """M_CE_WorkshopOutline: the workshop's highlight on what's looked at (post process over shapes drawn only into
    custom depth): Color (rgb, a), Width (line width in pixels at 720 lines)."""
    m = fresh('M_CE_WorkshopOutline', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('material_domain', unreal.MaterialDomain.MD_POST_PROCESS)
    m.set_editor_property('blendable_location', unreal.BlendableLocation.BL_SCENE_COLOR_AFTER_TONEMAPPING)
    node = custom(m, -300, 0, WORKSHOP_OUTLINE, ['Scene', 'CD', 'SD', 'T', 'Color', 'Width'])
    link(expr(m, unreal.MaterialExpressionSceneTexture, -700, -300, scene_texture_id=unreal.SceneTextureId.PPI_POST_PROCESS_INPUT0), 'Color', node, 'Scene')
    link(expr(m, unreal.MaterialExpressionSceneTexture, -700, -150, scene_texture_id=unreal.SceneTextureId.PPI_CUSTOM_DEPTH), 'Color', node, 'CD')
    link(expr(m, unreal.MaterialExpressionSceneTexture, -700, 0, scene_texture_id=unreal.SceneTextureId.PPI_SCENE_DEPTH), 'Color', node, 'SD')
    link(expr(m, unreal.MaterialExpressionTime, -700, 150), '', node, 'T')
    link(expr(m, unreal.MaterialExpressionVectorParameter, -700, 250, parameter_name='Color',
              default_value=unreal.LinearColor(0.2, 1.0, 0.35, 1.0)), 'RGBA', node, 'Color')
    link(expr(m, unreal.MaterialExpressionScalarParameter, -700, 400, parameter_name='Width', default_value=2.0), '', node, 'Width')
    MEL.connect_material_property(node, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.recompile_material(m)
    save(m)

FACE_HIGHLIGHT = '''
// Character creation: the face region chosen, lit on the head (an overlay): a soft glow around each of its bones
// (P0-P15: world position, radius in w; radius 0 unused), gently pulsing.
float4 P[16] = { P0, P1, P2, P3, P4, P5, P6, P7, P8, P9, P10, P11, P12, P13, P14, P15 };
float best = 0;
for (int i = 0; i < 16; ++i)
{
    if (P[i].w <= 0) continue;
    best = max(best, saturate(1.0 - distance(W, P[i].xyz) / P[i].w));
}
best = best * best * (3.0 - 2.0 * best);
float pulse = 0.8 + 0.2 * sin(T * 4.0);
return float4(Color.rgb, best * Color.a * pulse);
'''


def make_face_highlight():
    """M_CE_FaceHighlight: character creation's lit face region (an overlay on the head): P0-P15 (bones), Color (rgb, a)."""
    m = fresh('M_CE_FaceHighlight', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('shading_model', unreal.MaterialShadingModel.MSM_UNLIT)
    m.set_editor_property('blend_mode', B.BLEND_TRANSLUCENT)
    m.set_editor_property('used_with_skeletal_mesh', True)
    m.set_editor_property('used_with_morph_targets', True)
    names = ['P%d' % i for i in range(16)]
    node = custom(m, -300, 0, FACE_HIGHLIGHT, ['W', 'T', 'Color'] + names, output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(expr(m, unreal.MaterialExpressionWorldPosition, -700, -200), '', node, 'W')
    link(expr(m, unreal.MaterialExpressionTime, -700, -100), '', node, 'T')
    color = expr(m, unreal.MaterialExpressionVectorParameter, -700, 0, parameter_name='Color',
                 default_value=unreal.LinearColor(0.75, 1.0, 0.8, 0.45))
    link(color, 'RGBA', node, 'Color')
    for i, n in enumerate(names):
        p = expr(m, unreal.MaterialExpressionVectorParameter, -700, 100 + i * 60, parameter_name=n,
                 default_value=unreal.LinearColor(0.0, 0.0, 0.0, 0.0))
        link(p, 'RGBA', node, n)
    rgb = expr(m, unreal.MaterialExpressionComponentMask, 0, -50, r=True, g=True, b=True, a=False)
    a = expr(m, unreal.MaterialExpressionComponentMask, 0, 50, r=False, g=False, b=False, a=True)
    link(node, '', rgb, '')
    link(node, '', a, '')
    MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(a, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


WIND_MPC = wind_collection()
WEATHER_MPC = weather_collection()
PORES = make_pore_texture()
SKIN_PROFILE = make_skin_profile()
SKY_DEPTH = sky_depth_target()
PRINTS = prints_target()
import os
WORKSHOP_ICON = '''
// A workshop menu icon: a scene capture's HDR colour (alpha = 1 - coverage), gently tone-mapped, see-through where
// nothing was drawn.
float3 c = Icon.rgb * Exposure;
c = c / (1.0 + c * 0.35);
// Mono: its brightness alone (the Pip-Boy's item, coloured by the menu's tint).
c = lerp(c, dot(c, float3(0.299, 0.587, 0.114)).xxx * 1.6, saturate(Mono));
return float4(saturate(c), saturate(1.0 - Icon.a));
'''


def make_workshop_icon():
    """M_CE_WorkshopIcon: draws a rendered picture (Icon: a scene capture target) in a menu: a workshop row's, the Pip-Boy's item (Mono)."""
    m = fresh('M_CE_WorkshopIcon', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('material_domain', unreal.MaterialDomain.MD_UI)
    m.set_editor_property('blend_mode', B.BLEND_TRANSLUCENT)
    # Color sampler: the default texture is sRGB; the capture target put in its place is float (read as is).
    tex = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -700, 0, parameter_name='Icon',
               texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    exposure = expr(m, unreal.MaterialExpressionScalarParameter, -700, 250, parameter_name='Exposure', default_value=1.0)
    mono = expr(m, unreal.MaterialExpressionScalarParameter, -700, 350, parameter_name='Mono', default_value=0.0)
    node = custom(m, -300, 0, WORKSHOP_ICON, ['Icon', 'Exposure', 'Mono'], output=unreal.CustomMaterialOutputType.CMOT_FLOAT4)
    link(tex, 'RGBA', node, 'Icon')
    link(exposure, '', node, 'Exposure')
    link(mono, '', node, 'Mono')
    rgb = expr(m, unreal.MaterialExpressionComponentMask, 0, -50, r=True, g=True, b=True, a=False)
    a = expr(m, unreal.MaterialExpressionComponentMask, 0, 50, r=False, g=False, b=False, a=True)
    link(node, '', rgb, '')
    link(node, '', a, '')
    MEL.connect_material_property(rgb, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(a, '', unreal.MaterialProperty.MP_OPACITY)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)


# A spot light's beam pattern (the light record's gobo texture, as the game projects it): LightVector is the point in
# the light's space (X along the beam), so the picture spans the cone (TanHalf: tan of half its angle). Nothing behind.
LIGHT_GOBO = """if (LV.x <= 0.01) return 0;
float2 uv = 0.5 + 0.5 * LV.yz / (LV.x * max(TanHalf, 0.01));
if (any(uv < 0) || any(uv > 1)) return 0;
// Grey gobos may come single-channel (red only): the brightest channel is the pattern.
float3 g = Gobo.SampleLevel(GoboSampler, uv, 0).rgb;
return lerp(1.0, max(g.r, max(g.g, g.b)) * Strength, saturate(Amount));"""


def make_light_gobo():
    """M_CE_LightGobo: light function projecting a gobo (beam pattern) texture over a spot light's cone."""
    m = fresh('M_CE_LightGobo', unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('material_domain', unreal.MaterialDomain.MD_LIGHT_FUNCTION)
    tex = expr(m, unreal.MaterialExpressionTextureObjectParameter, -900, 0, parameter_name='Gobo', texture=WHITE)
    lv = expr(m, unreal.MaterialExpressionLightVector, -900, -200)
    tan = expr(m, unreal.MaterialExpressionScalarParameter, -900, 200, parameter_name='TanHalf', default_value=0.7)
    strength = expr(m, unreal.MaterialExpressionScalarParameter, -900, 300, parameter_name='Strength', default_value=1.0)
    amount = expr(m, unreal.MaterialExpressionScalarParameter, -900, 400, parameter_name='Amount', default_value=1.0)
    node = custom(m, -400, 0, LIGHT_GOBO, ['LV', 'Gobo', 'TanHalf', 'Strength', 'Amount'])
    link(lv, '', node, 'LV')
    link(tex, '', node, 'Gobo')
    link(tan, '', node, 'TanHalf')
    link(strength, '', node, 'Strength')
    link(amount, '', node, 'Amount')
    MEL.connect_material_property(node, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    save(m)

ONLY = [n for n in os.environ.get('CE_MATERIALS', '').split(',') if n]
CALLS = [
    "make('M_CE_Opaque', B.BLEND_OPAQUE, False)",
    "make('M_CE_Skin', B.BLEND_OPAQUE, False, skin=True)",
    "make('M_CE_Eye', B.BLEND_OPAQUE, False, eye=True)",
    "make('M_CE_OpaqueWind', B.BLEND_OPAQUE, False, wind=True)",
    "make('M_CE_OpaqueTwoSidedWind', B.BLEND_OPAQUE, True, wind=True)",
    "make('M_CE_MaskedWind', B.BLEND_MASKED, False, wind=True)",
    "make('M_CE_MaskedTwoSidedWind', B.BLEND_MASKED, True, wind=True)",
    "make('M_CE_OpaqueTwoSided', B.BLEND_OPAQUE, True)",
    "make('M_CE_Masked', B.BLEND_MASKED, False)",
    "make('M_CE_MaskedTwoSided', B.BLEND_MASKED, True)",
    "make('M_CE_Translucent', B.BLEND_TRANSLUCENT, False)",
    "make('M_CE_LodOpaque', B.BLEND_OPAQUE, False, lod=True)",
    "make('M_CE_LodMasked', B.BLEND_MASKED, False, lod=True)",
    "make('M_CE_LodMaskedTwoSided', B.BLEND_MASKED, True, lod=True)",
    "make_effect('M_CE_Effect', False, False)",
    "make_effect('M_CE_EffectTwoSided', False, True)",
    "make_effect('M_CE_EffectAdditive', True, False)",
    "make_effect('M_CE_EffectAdditiveTwoSided', True, True)",
    "make_refraction('M_CE_Refraction', False)",
    "make_refraction('M_CE_RefractionTwoSided', True)",
    'make_fog()',
    'make_light_gobo()',
    'make_underwater()',
    'make_sun_water()',
    'make_landscape()',
    'make_print_materials()',
    'make_workshop_ghost()',
    'make_workshop_outline()',
    'make_workshop_icon()',
    'make_face_highlight()',
    'make_water()',
    "make_water('M_CE_LodWater', lod=True)",
    'make_sky()',
    'make_sky_over()',
    'make_foliage_hidden()',
    'make_foliage_charred()',
    'make_precip()',
    'make_drift()',
    'make_tint_layer()',
    'make_overlay()',
    'make_decal()',
    "make_particle('M_CE_Fire', True)",
    "make_particle('M_CE_Smoke', False)",
    "make_membrane('M_CE_Membrane', True)",
    "make_membrane('M_CE_MembraneTranslucent', False)",
    'make_stealth()',
    'make_tracer()',
]
for call in CALLS:
    # The asset name, or the maker for those named inside it.
    if not ONLY or any(n in call for n in ONLY):
        eval(call)
unreal.log('CreateMaterials: done')
