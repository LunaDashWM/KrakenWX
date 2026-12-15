# One shader source for both renderers: GLSL text for OpenGL ES (ShaderSources.hpp) and
# SPIR-V for Vulkan (<Name>.inc, a C array initializer).
glslc = find_program('glslc', native: true)

embedded_shaders = files(
    'Prelude.glsl',
    'QuadParams.glsl',
    'Coverage.glsl',
    'Quad.vert',
    'Texture.frag',
    'Rect.frag',
    'Fullscreen.vert',
    'Encode.frag',
    'EffectParams.glsl',
    'Effect.glsl',
    'EffectMain.glsl',
    'effects/Backdrop.glsl',
    'effects/Border.glsl',
    'effects/ColorMatrix.glsl',
    'effects/Dissolve.glsl',
    'effects/KawaseDown.glsl',
    'effects/KawaseUp.glsl',
    'effects/Shadow.glsl',
)

shader_sources_header = custom_target(
    'shader-sources',
    input: embedded_shaders,
    output: 'ShaderSources.hpp',
    command: [python, files('../../../tools/embed-shaders.py'), '@OUTPUT@', '@INPUT@'],
)

# name: [stage, sources after Prelude.glsl]
spirv_programs = {
    'QuadVert': ['vert', ['QuadParams.glsl', 'Quad.vert']],
    'TextureFrag': ['frag', ['QuadParams.glsl', 'Coverage.glsl', 'Texture.frag']],
    'RectFrag': ['frag', ['QuadParams.glsl', 'Coverage.glsl', 'Rect.frag']],
    'FullscreenVert': ['vert', ['Fullscreen.vert']],
    'EncodeFrag': ['frag', ['Encode.frag']],
}

spirv_headers = []
foreach name, program : spirv_programs
    spirv_headers += custom_target(
        name + '.inc',
        input: files('Prelude.glsl', program[1]),
        output: name + '.inc',
        command: [
            python, files('../../../tools/compile-shader.py'),
            glslc, program[0], '@OUTPUT@', '@INPUT@',
        ],
    )
endforeach
