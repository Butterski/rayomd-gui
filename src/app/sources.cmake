# SPDX-License-Identifier: Apache-2.0
list(APPEND RGUI_CORE_SOURCES
    app/app.cpp
    app/args.cpp
    app/buildworker.cpp
    app/convertfile.cpp
    app/document.cpp
    app/documentloader.cpp
    app/editorpopup.cpp
    app/exportsettings.cpp
    app/flowbuild.cpp
    app/flowpaint.cpp
    app/flowview.cpp
    app/mainwindow.cpp
    app/notes.cpp
    app/pageeditor.cpp
    app/pdfpictures.cpp
    app/picturestore.cpp
    app/previewpages.cpp
    app/safefile.cpp
    app/shownfiles.cpp
    app/sourcemap.cpp
    app/themeselect.cpp
    app/version.cpp)

# Run once a frame, a key press, a build or a file: all but what draws the pages.
list(APPEND RGUI_SMALL_SOURCES
    app/app.cpp
    app/args.cpp
    app/buildworker.cpp
    app/convertfile.cpp
    app/document.cpp
    app/documentloader.cpp
    app/editorpopup.cpp
    app/exportsettings.cpp
    app/flowbuild.cpp
    app/flowview.cpp
    app/mainwindow.cpp
    app/notes.cpp
    app/pageeditor.cpp
    app/pdfpictures.cpp
    app/picturestore.cpp
    app/safefile.cpp
    app/shownfiles.cpp
    app/themeselect.cpp
    app/version.cpp)
