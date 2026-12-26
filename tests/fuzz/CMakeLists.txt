# SPDX-License-Identifier: Apache-2.0
# The libFuzzer executables rgui-fuzz-<harness> and the seed generator rgui-fuzz-seeds (RGUI_FUZZ=ON,
# preset linux-fuzz; the top-level CMakeLists.txt instruments every object for coverage, ASan and
# UBSan). run_fuzzers.sh runs them. The same harness sources are in rayomd-gui-tests (tests/fuzz.cmake).
add_library(rgui_fuzz_harnesses STATIC
    harness_common.cpp
    fuzz_pdf.cpp
    fuzz_jpeg.cpp
    fuzz_color.cpp
    fuzz_pdf_font.cpp
    fuzz_image.cpp
    fuzz_ccitt.cpp
    fuzz_jbig2.cpp
    fuzz_jpx.cpp
    fuzz_font.cpp
    fuzz_emoji.cpp
    fuzz_theme.cpp
    fuzz_fontconf.cpp
    fuzz_settings.cpp
    fuzz_markdown.cpp
    fuzz_highlight.cpp
    fuzz_package.cpp
    fuzz_picture.cpp
    ../doc_testing.cpp
    ../emoji_font.cpp
    fuzz_css.cpp
    fuzz_epub.cpp
    fuzz_docx.cpp
    fuzz_formula.cpp
    fuzz_xkb.cpp
    fuzz_compose.cpp
    fuzz_dbus.cpp
    fuzz_wl_wire.cpp)
target_link_libraries(rgui_fuzz_harnesses PUBLIC rayomd_gui_linux)
target_include_directories(rgui_fuzz_harnesses PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
rgui_flags(rgui_fuzz_harnesses)

foreach(entry pdf:FuzzPdf jpeg:FuzzJpeg color:FuzzColor pdf_font:FuzzPdfFont image:FuzzImage ccitt:FuzzCcitt jbig2:FuzzJbig2 jpx:FuzzJpx font:FuzzFont emoji:FuzzEmoji
              theme:FuzzTheme fontconf:FuzzFontconf settings:FuzzSettings markdown:FuzzMarkdown highlight:FuzzHighlight package:FuzzPackage picture:FuzzPicture
              css:FuzzCss epub:FuzzEpub docx:FuzzDocx formula:FuzzFormula xkb:FuzzXkb compose:FuzzCompose
              dbus:FuzzDbus wl_wire:FuzzWlWire)
    string(REPLACE ":" ";" parts ${entry})
    list(GET parts 0 name)
    list(GET parts 1 function)
    add_executable(rgui-fuzz-${name} fuzz_main.cpp)
    target_compile_definitions(rgui-fuzz-${name} PRIVATE RGUI_FUZZ_HARNESS=${function})
    target_link_libraries(rgui-fuzz-${name} PRIVATE rgui_fuzz_harnesses)
    target_link_options(rgui-fuzz-${name} PRIVATE -fsanitize=fuzzer)
    rgui_flags(rgui-fuzz-${name})
endforeach()

add_executable(rgui-fuzz-seeds make_seeds.cpp)
target_link_libraries(rgui-fuzz-seeds PRIVATE rgui_fuzz_harnesses)
rgui_flags(rgui-fuzz-seeds)
