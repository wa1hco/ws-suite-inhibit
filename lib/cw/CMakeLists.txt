cmake_minimum_required(VERSION 3.10)

project(cw_modem LANGUAGES C CXX)

set(CW_SOURCES
    cw_modem.cpp
    cw_morse_table.cpp
    # The GridTracker CW decoder (GT): plain C, with kissFFT (BSD-3-Clause).
    # It runs everywhere, also where DeepCW cannot (no ONNX Runtime 1.23 for
    # Windows 7 or a 32-bit build).
    cw_gtdemod.cpp
    gt/gt_cwdecoder.c
    gt/kissfft/kiss_fft.c
    gt/kissfft/kiss_fftr.c
)

add_library(cw_modem STATIC ${CW_SOURCES})

target_include_directories(cw_modem PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}
)
target_include_directories(cw_modem PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/gt
    ${CMAKE_CURRENT_SOURCE_DIR}/gt/kissfft
)
if (CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  # -fno-openmp for the GT/kissFFT sources: kiss_fft.c carries an
  # "#ifdef _OPENMP / #pragma omp parallel for" block. The global CMAKE_C_FLAGS
  # carry -fopenmp (find_package(OpenMP)), so on the first CW (GT) FFT OpenMP
  # spawns one thread per logical core and each reserves ~16 MB of stack. In the
  # 32-bit build (2 GB user address space) that, together with the 512 MB heap
  # reservation and the large program image, exhausts the address space and
  # libgomp calls exit(1) - the program dies as soon as CW audio arrives (it
  # never happens in the 64-bit build, and DeepCW never runs on 32-bit because
  # the bundled onnxruntime.dll is x64-only, so GT is always used). The FFT
  # result is bit-identical without OpenMP (the small FFTs are even faster
  # serial), so disable OpenMP here. Source COMPILE_FLAGS are appended after
  # the global CMAKE_C_FLAGS, so -fno-openmp overrides the global -fopenmp and
  # _OPENMP stays undefined (the parallel block is compiled out).
  set_source_files_properties(
      gt/gt_cwdecoder.c
      gt/kissfft/kiss_fft.c
      gt/kissfft/kiss_fftr.c
      PROPERTIES COMPILE_FLAGS "-Wno-unused-parameter -Wno-sign-compare -fno-openmp")
endif ()

target_compile_features(cw_modem PUBLIC cxx_std_17)

# The DeepCW neural decoder, the other receive engine (-DWSJT_DEEPCW=OFF
# leaves it out; CW then has GT only).
add_subdirectory(deepcw)
if (TARGET deepcw)
  target_link_libraries(cw_modem PUBLIC deepcw)
  target_compile_definitions(cw_modem PUBLIC WSJT_HAVE_DEEPCW=1)
endif ()

if (WSJT_GENERATE_DOCS)
    target_sources(cw_modem PRIVATE
        cw_modem.hpp
        cw_morse_table.hpp
        cw_gtdemod.hpp
    )
endif()

# Unit tests
enable_testing()
add_subdirectory(test)
