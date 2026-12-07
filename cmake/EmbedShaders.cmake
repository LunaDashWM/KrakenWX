# cmake -DOUTPUT=<header> -DSOURCES=<a;b;...> -P EmbedShaders.cmake
# Writes each shader source as a std::string_view named after its file.
set(content "#pragma once\n\n#include <string_view>\n\nnamespace kwx::render::shaders {\n")
foreach(source IN LISTS SOURCES)
    get_filename_component(name "${source}" NAME)
    string(REGEX REPLACE "[^A-Za-z0-9]" "_" name "${name}")
    file(READ "${source}" text)
    string(APPEND content "\ninline constexpr std::string_view ${name} = R\"kwx(${text})kwx\";\n")
endforeach()
string(APPEND content "\n} // namespace kwx::render::shaders\n")
file(WRITE "${OUTPUT}.tmp" "${content}")
file(COPY_FILE "${OUTPUT}.tmp" "${OUTPUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUTPUT}.tmp")
