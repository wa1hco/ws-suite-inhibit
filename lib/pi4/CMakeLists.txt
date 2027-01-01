# PI4 decoder + test TX synthesizer, ported from MSHV (LZ2HV). Qt-free,
# C++17, links only FFTW3 (single precision, as found by the top level —
# MSHV itself used FFTW double; see pi4_decoder.cpp header comment).
# Nothing here is installed; the library is not yet linked into ws/wsmap.

add_library (pi4 STATIC pi4_decoder.cpp pi4_tx.cpp)
target_compile_features (pi4 PRIVATE cxx_std_17)
# The top level puts --std=gnu++11 into CMAKE_CXX_FLAGS; CMake omits the
# -std flag for cxx_std_17 when the compiler default already satisfies it,
# so the gnu++11 would win. Append an explicit -std, which comes last.
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options (pi4 PRIVATE -std=gnu++17)
endif ()
target_include_directories (pi4 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${FFTW3_INCLUDE_DIRS})
target_link_libraries (pi4 ${FFTW3_LIBRARIES} ${LIBM_LIBRARIES})

add_executable (pi4_test pi4_test.cpp)
target_link_libraries (pi4_test pi4)

# pi4_file: command line decoder for beacon recordings. Reads 6k or 12k WAV,
# finds minute-aligned PI4 slots from the _HHMMSS_ in the file name (or slides
# over the file if absent), decodes each slot, and can write WS-importable
# 32 s slices (12k mono) starting 3 s before each slot:
#   pi4_file [-w outdir] datei.wav ...     decode (and write slices)
#   pi4_file -s slice.wav ...              decode pre-sliced (aligned) files
add_executable (pi4_file pi4_file.cpp)
target_link_libraries (pi4_file pi4)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options (pi4_file PRIVATE -std=gnu++17)
endif ()
