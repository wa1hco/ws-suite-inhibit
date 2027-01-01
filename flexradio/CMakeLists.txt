# FlexRadio driver shared by WS-MAP (and later WS): the Flex bridge's own
# SmartSDR-API driver (n6nu/sdr-bridges, radios/flex) plus the panadapter band
# table. C++17 (Qt 5.15's MinGW 8.1 has no C++20), in a library of its own so
# the rest of the tree keeps its C++ standard; CMake picks the flag the
# compiler knows (gnu++17 or gnu++1z) and puts it after the tree's own.
# The radio panel (FlexPanelWidget) is a widget with two .ui forms (AUTOUIC)
# and its own icons; radiopanel.cpp is its window, WS-MAP's, EME65's and WS's.
# FlexPanelRelay carries WS's FlexRadio rig snapshots to that window.
qt5_add_resources (flexradio_RCC panel.qrc)
add_library (flexradio STATIC
  FlexRadioDevice.cpp
  FlexBands.cpp
  Resampler.cpp
  FlexPanelWidget.cpp
  AntennaGenius.cpp
  radiopanel.cpp
  FlexPanelRelay.cpp
  FlexDiscovery.cpp
  ${flexradio_RCC}
  )
target_include_directories (flexradio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories (flexradio PRIVATE ${CMAKE_SOURCE_DIR})   # SettingsGroup.hpp (radiopanel.cpp)
set_target_properties (flexradio PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
target_compile_options (flexradio PRIVATE -Wno-error)
target_link_libraries (flexradio Qt5::Network Qt5::Widgets)
