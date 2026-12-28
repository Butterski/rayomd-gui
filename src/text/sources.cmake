# SPDX-License-Identifier: Apache-2.0
list(APPEND RGUI_CORE_SOURCES
    text/cff_outlines.cpp
    text/$<IF:$<BOOL:${RAYOMD_EMOJI}>,emoji,emoji_off>.cpp
    text/fontchoice.cpp
    text/fontindex.cpp
    text/glyf.cpp
    text/glyphcache.cpp
    text/mapped_file.cpp
    text/sfnt.cpp
    text/textlayout.cpp
    text/unicode.cpp)

# The choice of the interface font, once.
list(APPEND RGUI_SMALL_SOURCES
    text/fontchoice.cpp)
