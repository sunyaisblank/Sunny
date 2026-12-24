# Arguments, environment values and narrow filesystem paths are UTF-8 throughout
# Sunny. Windows otherwise converts them through the machine's legacy code page.
function(sunny_use_utf8_code_page target)
    if(MSVC)
        target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/cmake/utf8.manifest")
    endif()
endfunction()
