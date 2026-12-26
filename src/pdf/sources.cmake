# SPDX-License-Identifier: Apache-2.0
list(APPEND RGUI_CORE_SOURCES
    pdf/approx.cpp
    pdf/ccitt.cpp
    pdf/cmap.cpp
    pdf/colorspace.cpp
    pdf/content.cpp
    pdf/eexec.cpp
    pdf/encodings.cpp
    pdf/filters.cpp
    pdf/font_cid.cpp
    pdf/font_simple.cpp
    pdf/font_substitute.cpp
    pdf/font_type1.cpp
    pdf/font_type3.cpp
    pdf/fonts.cpp
    pdf/function.cpp
    pdf/function_eval.cpp
    pdf/images.cpp
    pdf/interpreter.cpp
    pdf/interpreter_effects.cpp
    pdf/interpreter_tiles.cpp
    pdf/interpreter_xobject.cpp
    pdf/jbig2.cpp
    pdf/jbig2_coding.cpp
    pdf/jbig2_regions.cpp
    pdf/jpeg.cpp
    pdf/jpx.cpp
    pdf/jpx_codestream.cpp
    pdf/jpx_dwt.cpp
    pdf/jpx_t1.cpp
    pdf/pixel_rows.cpp
    pdf/reader.cpp
    pdf/renderer.cpp
    pdf/shading.cpp
    pdf/shading_mesh.cpp
    pdf/stream_rows.cpp
    pdf/syntax.cpp)

# Read once a page, a font or an image.
list(APPEND RGUI_SMALL_SOURCES
    pdf/cmap.cpp
    pdf/encodings.cpp
    pdf/filters.cpp
    pdf/font_substitute.cpp
    pdf/font_type1.cpp
    pdf/font_type3.cpp
    pdf/fonts.cpp
    pdf/function.cpp
    pdf/images.cpp
    pdf/jbig2.cpp
    pdf/jbig2_coding.cpp
    pdf/jpx.cpp
    pdf/jpx_codestream.cpp
    pdf/stream_rows.cpp)
