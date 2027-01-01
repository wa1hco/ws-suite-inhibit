cmake_minimum_required(VERSION 3.10)

option(WSJT_DEEPCW "Build the DeepCW neural CW decoder" ON)
# The build uses the DeepCW models in lib/cw/deepcw/models. The latest ones
# from the DeepCW repository decoded worse (DG2YCB), so they are fetched only
# on request. A new name, so build trees configured with the old
# WSJT_DEEPCW_DOWNLOAD_MODELS=ON go back to the models in the source too.
option(WSJT_DEEPCW_DOWNLOAD_LATEST_MODELS
  "Download the latest DeepCW model files instead of using the ones in the source tree" OFF)
if (NOT WSJT_DEEPCW)
  return()
endif ()

# FFTW3 comes from the top level, as for map65, qmap and the tests: its
# FFTW3_LIBRARIES and FFTW3_INCLUDE_DIRS are visible here. A second search
# from this folder failed with JTSDK ("Could NOT find FFTW3 (missing:
# FFTW3F_LIBRARY)"). Only a build of this folder on its own searches itself.
if (NOT FFTW3_FOUND)
  find_package(FFTW3 COMPONENTS single REQUIRED)
endif ()

# ONNX Runtime is needed at run time only. We vendor the C API header (pinned
# to ORT_API_VERSION 23); deepcw_session.cpp loads the library when CW starts,
# on every platform, so ws starts without it and the build does not need it.
set(_ort_root ${ONNXRUNTIME_ROOT} $ENV{ONNXRUNTIME_ROOT})

if (WIN32)
  # Nothing to link on Windows: deepcw_session.cpp loads onnxruntime.dll at
  # run time from the folder of the program (never the old one in System32,
  # which is what a linked program got and why CW decoded nothing). The DLL
  # only has to lie next to ws.exe: from ONNXRUNTIME_ROOT, the unpacked
  # onnxruntime-win-x64-<version>.zip (1.23 or newer) of
  # https://github.com/microsoft/onnxruntime/releases, it is copied into the
  # build tree and installed with the program.
  set(ONNXRUNTIME_LIBRARY "")
  find_file(ONNXRUNTIME_DLL
    NAMES onnxruntime.dll
    HINTS ${_ort_root}
    PATH_SUFFIXES lib bin
    NO_DEFAULT_PATH)
  if (ONNXRUNTIME_DLL)
    message(STATUS "DeepCW: using ONNX Runtime ${ONNXRUNTIME_DLL}")
    get_filename_component(_ort_dll_dir "${ONNXRUNTIME_DLL}" DIRECTORY)
    set(_ort_dlls "${ONNXRUNTIME_DLL}")
    if (EXISTS "${_ort_dll_dir}/onnxruntime_providers_shared.dll")
      list(APPEND _ort_dlls "${_ort_dll_dir}/onnxruntime_providers_shared.dll")
    endif ()
    file(COPY ${_ort_dlls} DESTINATION "${CMAKE_BINARY_DIR}")
    install(FILES ${_ort_dlls} DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT runtime)
  elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../contrib/onnx/onnxruntime.dll")
    # The copy in contrib/onnx, which the top level installs with the program.
    # Copied into the build tree as well, so ws.exe run from there has DeepCW.
    message(STATUS "DeepCW: using ONNX Runtime from contrib/onnx")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../../../contrib/onnx/onnxruntime.dll"
      DESTINATION "${CMAKE_BINARY_DIR}")
  else ()
    # Not an error: without it CW decodes with GT (32-bit Windows 7 has no
    # ONNX Runtime 1.23).
    message(STATUS
      "DeepCW: onnxruntime.dll not found, CW decodes with GT until the "
      "onnxruntime.dll of ONNX Runtime 1.23 or newer lies next to ws.exe. "
      "Unpack onnxruntime-win-x64-<version>.zip from "
      "https://github.com/microsoft/onnxruntime/releases and configure with "
      "-DONNXRUNTIME_ROOT=<that folder>, or copy its lib/onnxruntime.dll "
      "next to ws.exe by hand.")
  endif ()
  # Its Visual C++ runtime, which the top level installs with the program
  # (see there), into the build tree too.
  if (CMAKE_SIZEOF_VOID_P EQUAL 8)
    foreach (_vc msvcp140 msvcp140_1 vcruntime140 vcruntime140_1)
      if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../contrib/onnx/${_vc}.dll")
        file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../../../contrib/onnx/${_vc}.dll"
          DESTINATION "${CMAKE_BINARY_DIR}")
      endif ()
    endforeach ()
  endif ()
else ()
  # Linux and macOS: nothing to link either. libonnxruntime.so.1 (macOS:
  # libonnxruntime.dylib) is loaded when CW starts: from the program's own
  # lib (Linux) or Frameworks (ws.app) folder, then the system search,
  # /usr/local/lib and /opt/homebrew/lib. Without it ws runs and CW
  # decodes with GT.
  set(ONNXRUNTIME_LIBRARY "")
  message(STATUS "DeepCW: ONNX Runtime is loaded at run time (libonnxruntime 1.23 or newer)")
endif ()

add_library(deepcw STATIC
  deepcw_types.cpp
  deepcw_stft.cpp
  deepcw_spectrogram.cpp
  deepcw_ctc.cpp
  deepcw_stitch.cpp
  deepcw_session.cpp
  deepcw_decoder.cpp
)

target_include_directories(deepcw PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${FFTW3_INCLUDE_DIRS}
)

target_link_libraries(deepcw PUBLIC
  ${FFTW3_LIBRARIES}
  ${ONNXRUNTIME_LIBRARY}
  ${CMAKE_DL_LIBS}
)
if (WIN32)
  # GetFileVersionInfo: the version of the Visual C++ runtime onnxruntime.dll gets
  target_link_libraries(deepcw PUBLIC version)
endif ()

target_compile_features(deepcw PUBLIC cxx_std_17)

# Development runs from the build tree find the models next to the executable;
# installed builds find them under share/ws/models/deepcw.  The build tree
# copy is authoritative so a patch-only checkout can fetch the latest models.
set(DEEPCW_MODEL_URL
  "https://raw.githubusercontent.com/e04/deepcw-engine/main"
  CACHE STRING "Base URL for DeepCW model downloads")
set(DEEPCW_MODEL_NAMES
  model.onnx
  model.onnx.json
  model_narrow.onnx
  model_narrow.onnx.json)
set(DEEPCW_MODEL_DIR "${CMAKE_BINARY_DIR}/models/deepcw")
file(MAKE_DIRECTORY "${DEEPCW_MODEL_DIR}")
set(DEEPCW_MODEL_FILES)
foreach(_name IN LISTS DEEPCW_MODEL_NAMES)
  set(_dst "${DEEPCW_MODEL_DIR}/${_name}")
  set(_src "${CMAKE_CURRENT_SOURCE_DIR}/models/${_name}")
  if (WSJT_DEEPCW_DOWNLOAD_LATEST_MODELS)
    # Once per build tree (the marker), then kept.
    if (NOT EXISTS "${_dst}.downloaded")
      message(STATUS "DeepCW: downloading ${_name} from ${DEEPCW_MODEL_URL}")
      file(DOWNLOAD "${DEEPCW_MODEL_URL}/${_name}" "${_dst}"
           STATUS _download_status TLS_VERIFY ON TIMEOUT 120)
      list(GET _download_status 0 _download_result)
      if (_download_result EQUAL 0)
        file(WRITE "${_dst}.downloaded" "")
      else ()
        list(GET _download_status 1 _download_message)
        message(WARNING "DeepCW: failed to download ${_name}: ${_download_message}")
        file(REMOVE "${_dst}")
      endif ()
    endif ()
  else ()
    file(REMOVE "${_dst}.downloaded")
  endif ()
  if (NOT WSJT_DEEPCW_DOWNLOAD_LATEST_MODELS OR NOT EXISTS "${_dst}")
    if (EXISTS "${_src}")
      # Copied again whenever the one in the source changes; replaces a
      # downloaded file left in the build tree.
      configure_file("${_src}" "${_dst}" COPYONLY)
    else ()
      message(FATAL_ERROR
        "DeepCW model file is missing: ${_src}\n"
        "Configure with -DWSJT_DEEPCW_DOWNLOAD_LATEST_MODELS=ON to download "
        "it from ${DEEPCW_MODEL_URL}, or -DWSJT_DEEPCW=OFF to build CW with "
        "GT only.")
    endif ()
  endif ()
  list(APPEND DEEPCW_MODEL_FILES "${_dst}")
endforeach()
# On macOS inside the bundle (ws.app/Contents/Resources/ws/models/deepcw):
# share/ws would land outside ws.app, where the program never looks.
if (APPLE)
  set (_deepcw_model_dest ${CMAKE_INSTALL_DATADIR}/${WS_DATA_DIR_NAME}/models/deepcw)
else ()
  set (_deepcw_model_dest share/ws/models/deepcw)
endif ()
install(FILES ${DEEPCW_MODEL_FILES}
        DESTINATION ${_deepcw_model_dest})

# Linux and macOS: ws loads ONNX Runtime with dlopen, so neither fixup_bundle
# nor the package tools pick it up. The copy found here is installed where
# deepcw_session.cpp looks first: ws.app/Contents/Frameworks (macOS), lib/ws
# beside bin (Linux, /usr/lib/ws in the .deb). It is the unpacked
# onnxruntime-<os>-<arch>-<version>.tgz of
# https://github.com/microsoft/onnxruntime/releases, in ONNXRUNTIME_ROOT,
# else /opt/onnxruntime*, on Linux also /usr/local, on macOS also
# ~/onnxruntime* and ~/Downloads/onnxruntime*. Never a copy of the
# distribution or Homebrew: that one needs more of their libraries (and
# Debian 13 has 1.21, too old). The first one that fits is taken: 1.23 or
# newer, on macOS built for the processor ws is built for (Apple Silicon
# arm64 or Intel x86_64, both for a universal build). Without one the
# package has no ONNX Runtime and CW decodes with GT until the user
# installs it.
if (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # The program's folder replaced (no "..": CMP0177): ws.app/Contents/MacOS
  # -> ws.app/Contents/Frameworks, bin -> lib/ws.
  if (APPLE)
    set(_ort_name libonnxruntime.dylib)
    string(REGEX REPLACE "[^/]+$" "Frameworks" _ort_dest "${CMAKE_INSTALL_BINDIR}")
    file(GLOB _ort_opt $ENV{HOME}/onnxruntime* $ENV{HOME}/Downloads/onnxruntime* /opt/onnxruntime*)
    set(_ort_hints ${_ort_root} ${_ort_opt})
    if (CMAKE_OSX_ARCHITECTURES)
      set(_ort_archs ${CMAKE_OSX_ARCHITECTURES})
    else ()
      set(_ort_archs ${CMAKE_SYSTEM_PROCESSOR})
    endif ()
  else ()
    set(_ort_name libonnxruntime.so.1)
    string(REGEX REPLACE "[^/]+$" "lib/ws" _ort_dest "${CMAKE_INSTALL_BINDIR}")
    file(GLOB _ort_opt /opt/onnxruntime*)
    set(_ort_hints ${_ort_root} /usr/local ${_ort_opt})
  endif ()
  set(_ort_lib "")
  foreach (_dir IN LISTS _ort_hints)
    foreach (_sub "" /lib /lib64)
      set(_cand "${_dir}${_sub}/${_ort_name}")
      if (_ort_lib OR NOT EXISTS "${_cand}")
        continue ()
      endif ()
      get_filename_component(_real "${_cand}" REALPATH)
      get_filename_component(_file "${_real}" NAME)
      # libonnxruntime.so.1.23.2, libonnxruntime.1.23.2.dylib
      set(_minor 23)
      if (_file MATCHES "[.]1[.]([0-9]+)[.][0-9]+")
        set(_minor ${CMAKE_MATCH_1})
      endif ()
      set(_why "")
      if (_minor LESS 23)
        set(_why "older than ONNX Runtime 1.23")
      elseif (APPLE)
        # "arm64", "x86_64" or "x86_64 arm64" (universal2)
        execute_process(COMMAND lipo -archs "${_real}"
                        OUTPUT_VARIABLE _have
                        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        string(REPLACE " " ";" _have_list "${_have}")
        foreach (_arch IN LISTS _ort_archs)
          if (_have AND NOT _arch IN_LIST _have_list)
            set(_why "${_have}, not ${_arch}")
          endif ()
        endforeach ()
      endif ()
      if (_why)
        message(STATUS "DeepCW: ${_real} not bundled: ${_why}")
      else ()
        set(_ort_lib "${_real}")
      endif ()
    endforeach ()
  endforeach ()
  if (_ort_lib)
    message(STATUS "DeepCW: bundling ${_ort_lib} into ${_ort_dest}")
    install(FILES "${_ort_lib}"
            DESTINATION ${_ort_dest}
            RENAME ${_ort_name})
  else ()
    message(STATUS "DeepCW: no ${_ort_name} that fits found (ONNXRUNTIME_ROOT), not bundled")
  endif ()
endif ()
