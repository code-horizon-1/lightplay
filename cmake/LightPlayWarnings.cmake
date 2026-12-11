# Warnings-as-errors for LightPlay's own code. Third-party headers are
# included as SYSTEM wherever possible so their warnings never gate us.
function(lightplay_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4 /WX /permissive- /Zc:__cplusplus /utf-8
            /wd4100  # unreferenced parameter (Qt slot signatures)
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
