# SPDX-License-Identifier: Apache-2.0
list(APPEND RGUI_TEST_SOURCES
    headless_platform.cpp
    page_random.cpp
    test_app_docx.cpp
    test_app_emoji.cpp
    test_app_latency.cpp
    test_app_safefile.cpp
    test_app_model.cpp
    test_app_pageedit.cpp
    test_app_pagefast.cpp
    test_app_pagerandom.cpp
    test_app_pictures.cpp
    test_app_scroll_bench.cpp
    test_app_sourcemap.cpp
    test_app_window.cpp)

# Keystroke -> preview latency in documents of 1 to 700 copies of tester.md (prints p50 / p99
# before and after, and the UI thread's time per keystroke).
add_test(NAME rayomd-gui-bench-latency COMMAND rayomd-gui-tests bench.preview_latency)
# A frame's cost while the preview and the editor scroll (prints p50 / p99 / max).
add_test(NAME rayomd-gui-bench-scroll COMMAND rayomd-gui-tests bench.scroll)
