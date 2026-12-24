# SPDX-License-Identifier: Apache-2.0
list(APPEND RGUI_CORE_SOURCES
    pdf/approx.cpp
    pdf/colorspace.cpp
    pdf/content.cpp
    pdf/filters.cpp
    pdf/fonts.cpp
    pdf/function.cpp
    pdf/images.cpp
    pdf/interpreter.cpp
    pdf/interpreter_xobject.cpp
    pdf/jpeg.cpp
    pdf/reader.cpp
    pdf/renderer.cpp
    pdf/syntax.cpp)

# Read once a page or a font; their loops are the kernels'.
list(APPEND RGUI_SMALL_SOURCES
    pdf/filters.cpp
    pdf/function.cpp)
