set (qmap_CXXSRCS
  about.cpp
  astro.cpp
  bandmap.cpp
  jttychat.cpp
  devsetup.cpp
  displaytext.cpp
  getfile.cpp
  main.cpp
  mainwindow.cpp
  ft8wide.cpp
  jttywide.cpp
  logfile.cpp
  meterwidget.cpp
  plotter.cpp
  qmplayer.cpp
  runtime_paths.cpp
  signalmeter.cpp
  soundin.cpp
  widegraph.cpp
  ../Network/PSKReporter.cpp
  ../Network/PSKReporterIPFIX.cpp
  )

if (WIN32)
  set (qmap_CXXSRCS ${qmap_CXXSRCS})
endif (WIN32)

set (qmap_UISRCS
  about.ui
  astro.ui
  devsetup.ui
  mainwindow.ui
  widegraph.ui
)

set (qmap_C_and_CXXSRCS
  ${qmap_CSRCS}
  ${qmap_CXXSRCS}
  )
set_property (SOURCE ${qmap_C_and_CXXSRCS} APPEND_STRING PROPERTY COMPILE_FLAGS " -include wsjtx_config.h")
set_property (SOURCE ${qmap_C_and_CXXSRCS} APPEND PROPERTY OBJECT_DEPENDS ${CMAKE_BINARY_DIR}/wsjtx_config.h)

# build the subdirectories
add_subdirectory (libqmap)

# UI generation
qt5_wrap_ui (qmap_GENUISRCS ${qmap_UISRCS})

# Resource generation (the program icon)
qt5_add_resources (qmap_RESOURCES_RCC wsmap.qrc)

# The resource compiler is not dependency-scanned: without this a changed
# icon never reaches wsmap.exe in an existing build tree.
set_source_files_properties (qmap.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/wsjt.ico)

# Built-in FlexRadio, RTL-SDR and SDRplay inputs on the shared code in ../flexradio.
# They include its C++17 headers, so they build in a library of their own too.
# librtlsdr and the SDRplay API are loaded at run time, so neither is a build
# dependency. The SDRplay headers come from an installed SDRplay API when there
# is one, else from contrib/sdrplay/inc (3.15, redistributable, see its README).
# The API itself is always the user's own install, loaded at run time.
add_library (qmap_flex STATIC flexinput.cpp rtlinput.cpp sdrplayinput.cpp sdrplaypanel.cpp sdrwindow.cpp xpolwindow.cpp)
set_target_properties (qmap_flex PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
target_compile_options (qmap_flex PRIVATE -Wno-error)
target_link_libraries (qmap_flex PUBLIC flexradio Qt5::Network)
find_path (SDRPLAY_API_INCLUDE_DIR sdrplay_api.h
  PATHS "$ENV{ProgramFiles}/SDRplay/API/inc" /usr/local/include /opt/homebrew/include
        ${CMAKE_SOURCE_DIR}/contrib/sdrplay/inc)
if (SDRPLAY_API_INCLUDE_DIR)
  target_include_directories (qmap_flex PRIVATE ${SDRPLAY_API_INCLUDE_DIR})
  message (STATUS "WS-MAP SDRplay input: API headers in ${SDRPLAY_API_INCLUDE_DIR}")
else ()
  message (STATUS "WS-MAP SDRplay input: no SDRplay API headers, built greyed out")
endif ()

add_executable (qmap ${qmap_CXXSRCS} ${qmap_CSRCS} ${qmap_GENUISRCS} ${qmap_RESOURCES_RCC} qmap.rc)
# Binary is wsmap.exe; the CMake target keeps its old name so the many
# target_link_libraries/-_include_directories references need no churn.
set_target_properties (qmap PROPERTIES OUTPUT_NAME wsmap)
target_include_directories (qmap PRIVATE ${CMAKE_SOURCE_DIR} ${FFTW3_INCLUDE_DIRS})
target_link_libraries (qmap wsjt_qt qmap_impl qmap_flex ${FFTW3_LIBRARIES} Qt5::Widgets Qt5::Network Usb::Usb)

if (WSJT_CREATE_WINMAIN)
  set_target_properties (qmap PROPERTIES WIN32_EXECUTABLE ON)
endif (WSJT_CREATE_WINMAIN)

install (
  TARGETS qmap
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT runtime
  BUNDLE DESTINATION . COMPONENT runtime
  )

