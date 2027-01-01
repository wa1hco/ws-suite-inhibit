# FSK441 / FSK315 decoder + encoder, ported from MSHV (LZ2HV). Qt-free,
# C++17, links only FFTW3 (single precision, as found by the top level).
# Nothing here is installed; the library is not yet linked into ws/wsmap/eme65.

add_library (fsk441 STATIC fsk441.cpp fsk441_gen.cpp)
target_compile_features (fsk441 PRIVATE cxx_std_17)
# The top level puts --std=gnu++11 into CMAKE_CXX_FLAGS; CMake omits the
# -std flag for cxx_std_17 when the compiler default already satisfies it,
# so the gnu++11 would win. Append an explicit -std, which comes last.
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options (fsk441 PRIVATE -std=gnu++17)
endif ()
target_include_directories (fsk441 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${FFTW3_INCLUDE_DIRS})
target_link_libraries (fsk441 ${FFTW3_LIBRARIES} ${LIBM_LIBRARIES})

add_executable (fsk441_test fsk441_test.cpp)
target_link_libraries (fsk441_test fsk441)
