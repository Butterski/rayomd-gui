# SPDX-License-Identifier: Apache-2.0
list(APPEND RGUI_CORE_SOURCES
    ui/compositor.cpp
    ui/displaylist.cpp
    ui/emojipictures.cpp
    ui/icons.cpp
    ui/markdownedit.cpp
    ui/markdownhighlight.cpp
    ui/markdownnames.cpp
    ui/settingsfile.cpp
    ui/texteditor.cpp
    ui/textbuffer.cpp
    ui/textwrap.cpp
    ui/theme.cpp
    ui/tokens.cpp
    ui/ui.cpp
    ui/widgets.cpp)

# Read at startup and when the theme or the settings change.
list(APPEND RGUI_SMALL_SOURCES
    ui/icons.cpp
    ui/settingsfile.cpp
    ui/theme.cpp
    ui/tokens.cpp)
