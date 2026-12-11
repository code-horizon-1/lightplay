# Warnings-as-errors for LightPlay's own code. Third-party headers are
# included as SYSTEM wherever possible so their warnings never gate us.
function(lightplay_enable_warnings target)
    if(MSVC)
        # /utf-8: sources contain UTF-8 Arabic literals (embedded
        # translation); without it MSVC decodes them in the system code
        # page and the Arabic UI would be mojibake despite compiling.
        target_compile_options(${target} PRIVATE
            /W4 /WX /permissive- /Zc:__cplusplus /utf-8
            /wd4100  # unreferenced parameter (Qt slot signatures)
            # /bigobj: a COFF .obj holds at most 65,279 sections by
            # default; /bigobj raises that to 2^32. Large translation
            # units (main_window.cpp with 50+ Qt headers + windows.h)
            # and AUTOMOC's merged mocs_compilation.cpp can exceed the
            # default and fail with C1128. Microsoft documents this as
            # the fix for generated/template-heavy code; it changes
            # only the object-file format capacity, not the generated
            # code, runtime behaviour, or performance. Applied here so
            # every current and future target inherits it.
            /bigobj
        )
        target_compile_definitions(${target} PRIVATE
            _WIN32_WINNT=0x0A00 WINVER=0x0A00 NOMINMAX WIN32_LEAN_AND_MEAN
        )
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Werror
            -Wshadow -Wconversion -Wno-sign-conversion
        )
    endif()
endfunction()
