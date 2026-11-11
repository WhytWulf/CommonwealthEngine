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
#   Ambient (vector)              cell ambient light; emissive = base colour * ambient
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


def make(name, blend, two_sided):
    path = '%s/%s' % (FOLDER, name)
    if unreal.load_asset(path) or EAL.does_asset_exist(path):
        EAL.delete_asset(path)
    m = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, FOLDER, unreal.Material, unreal.MaterialFactoryNew())
    m.set_editor_property('blend_mode', blend)
    m.set_editor_property('two_sided', two_sided)
    m.set_editor_property('used_with_instanced_static_meshes', True)
    m.set_editor_property('used_with_static_lighting', False)
    if blend == unreal.BlendMode.BLEND_TRANSLUCENT:
        m.set_editor_property('translucency_lighting_mode', unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING)

    # UV = TexCoord0 * scale + offset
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
    final_uv = expr(m, unreal.MaterialExpressionAdd, -850, 0)
    link(scaled, '', final_uv, 'A')
    link(offset, '', final_uv, 'B')

    diffuse = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, -300, parameter_name='Diffuse',
                   texture=WHITE, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    normal = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 0, parameter_name='Normal',
                  texture=NORMAL, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
    spec = expr(m, unreal.MaterialExpressionTextureSampleParameter2D, -600, 300, parameter_name='SmoothSpec',
                texture=MASKS, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_MASKS)
    for t in (diffuse, normal, spec):
        link(final_uv, '', t, 'UVs')

    vcolor = expr(m, unreal.MaterialExpressionVertexColor, -600, -500)
    base = expr(m, unreal.MaterialExpressionMultiply, -300, -350)
    link(diffuse, 'RGB', base, 'A')
    link(vcolor, '', base, 'B')
    MEL.connect_material_property(base, '', unreal.MaterialProperty.MP_BASE_COLOR)
    ambient = expr(m, unreal.MaterialExpressionVectorParameter, -600, -800, parameter_name='Ambient',
                   default_value=unreal.LinearColor(0, 0, 0, 0))
    emissive = expr(m, unreal.MaterialExpressionMultiply, -150, -800)
    link(base, '', emissive, 'A')
    link(ambient, '', emissive, 'B')
    MEL.connect_material_property(emissive, '', unreal.MaterialProperty.MP_EMISSIVE_COLOR)
    MEL.connect_material_property(normal, 'RGB', unreal.MaterialProperty.MP_NORMAL)
    rough = expr(m, unreal.MaterialExpressionOneMinus, -300, 350)
    link(spec, 'G', rough, '')
    MEL.connect_material_property(rough, '', unreal.MaterialProperty.MP_ROUGHNESS)
    MEL.connect_material_property(spec, 'R', unreal.MaterialProperty.MP_SPECULAR)

    if blend == unreal.BlendMode.BLEND_MASKED:
        # Opacity mask = alpha - threshold + 0.5, clipped at 0.5.
        threshold = expr(m, unreal.MaterialExpressionScalarParameter, -600, -650, parameter_name='AlphaThreshold', default_value=0.5)
        sub = expr(m, unreal.MaterialExpressionSubtract, -300, -650)
        link(diffuse, 'A', sub, 'A')
        link(threshold, '', sub, 'B')
        add = expr(m, unreal.MaterialExpressionAdd, -150, -650, const_b=0.5)
        link(sub, '', add, 'A')
        MEL.connect_material_property(add, '', unreal.MaterialProperty.MP_OPACITY_MASK)
    elif blend == unreal.BlendMode.BLEND_TRANSLUCENT:
        opacity = expr(m, unreal.MaterialExpressionMultiply, -300, -650)
        link(diffuse, 'A', opacity, 'A')
        link(vcolor, 'A', opacity, 'B')
        MEL.connect_material_property(opacity, '', unreal.MaterialProperty.MP_OPACITY)

    MEL.layout_material_expressions(m)
    MEL.recompile_material(m)
    if not EAL.save_asset(path, only_if_is_dirty=False):
        raise RuntimeError('save failed: ' + path)
    unreal.log('CreateMaterials: saved ' + path)


B = unreal.BlendMode
make('M_CE_Opaque', B.BLEND_OPAQUE, False)
make('M_CE_OpaqueTwoSided', B.BLEND_OPAQUE, True)
make('M_CE_Masked', B.BLEND_MASKED, False)
make('M_CE_MaskedTwoSided', B.BLEND_MASKED, True)
make('M_CE_Translucent', B.BLEND_TRANSLUCENT, False)
unreal.log('CreateMaterials: done')
