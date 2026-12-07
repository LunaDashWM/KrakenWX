# cmake -DGLSLC=<glslc> -DSTAGE=<vert|frag> -DOUTPUT=<file.inc> -DSOURCES=<a;b;...>
#       -P CompileShader.cmake
# Joins the sources into one GLSL ES program and compiles it to SPIR-V words
# for a C array initializer.
set(text "#version 320 es\n")
foreach(source IN LISTS SOURCES)
    file(READ "${source}" part)
    string(APPEND text "${part}")
endforeach()
set(joined "${OUTPUT}.glsl")
file(WRITE "${joined}" "${text}")
execute_process(
    COMMAND "${GLSLC}" --target-env=vulkan1.3 -O -fshader-stage=${STAGE}
            -mfmt=num -o "${OUTPUT}" "${joined}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "glslc failed for ${OUTPUT}")
endif()
