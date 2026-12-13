cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBWMA_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_wma.c
        ${CMAKE_CURRENT_SOURCE_DIR}/wma_decode.c
)

# librbwma.a as build_thirdparties.sh builds it: Rockbox's libwma and the
# bitstream and MDCT code it uses, over rockbox-shim.
SET(LIBWMA_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/librbwma.a
)

SET(LIBWMA_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/rockbox
        ${CMAKE_CURRENT_SOURCE_DIR}/include/rockbox/shim
        ${CMAKE_CURRENT_SOURCE_DIR}/include/rockbox/codecs/lib
        ${CMAKE_CURRENT_SOURCE_DIR}/include/rockbox/codecs/libwma
)

add_filter(libwma
        "${LIBWMA_SRC}"
        "${LIBWMA_LIBS}"
        []
        ""
        "${LIBWMA_INC}"
        ""
        "1")
