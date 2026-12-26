# SPDX-License-Identifier: Apache-2.0
list(APPEND RGUI_CORE_SOURCES
    doc/compose.cpp
    doc/css.cpp
    doc/direction.cpp
    doc/docx_reader.cpp
    doc/docx_styles.cpp
    doc/epub_blocks.cpp
    doc/epub_reader.cpp
    doc/fonts.cpp
    doc/gif.cpp
    doc/layout.cpp
    doc/markdown_document.cpp
    doc/markdown_inline.cpp
    doc/math.cpp
    doc/mathml.cpp
    doc/omml.cpp
    doc/package.cpp
    doc/pagemap.cpp
    doc/pictures.cpp
    doc/references.cpp
    doc/tex_writer.cpp
    doc/xml.cpp)

# Run once a build or for an opened file; the others read a character at a time on every keystroke.
list(APPEND RGUI_SMALL_SOURCES
    doc/css.cpp
    doc/direction.cpp
    doc/docx_styles.cpp
    doc/epub_reader.cpp
    doc/fonts.cpp
    doc/gif.cpp
    doc/markdown_document.cpp
    doc/markdown_inline.cpp
    doc/math.cpp
    doc/mathml.cpp
    doc/omml.cpp
    doc/package.cpp
    doc/pagemap.cpp
    doc/pictures.cpp
    doc/references.cpp
    doc/tex_writer.cpp)
