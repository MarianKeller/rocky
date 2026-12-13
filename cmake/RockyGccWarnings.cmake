option(ROCKY_ENABLE_GCC_WARNINGS "Enable additional GCC warnings for Rocky targets" OFF)

# Apply diagnostics privately to Rocky-owned C++ targets without changing consumer compiler flags.
function(rocky_enable_gcc_warnings target)
    if(ROCKY_ENABLE_GCC_WARNINGS)
        set(warnings
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wsign-conversion
            -Wshadow
            -Wdouble-promotion
            -Wformat=2
            -Wnull-dereference
            -Wimplicit-fallthrough
            -Wnon-virtual-dtor
            -Woverloaded-virtual
            -Wcast-align
            -Wcast-qual
            -Wundef
            -Wswitch-enum
            -Werror=return-type
        )
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:${warnings}>")
    endif()
endfunction()
