cmake_minimum_required(VERSION 3.10)

project(cw_modem_tests LANGUAGES CXX)

enable_testing()

if (NOT FFTW3_FOUND)   # found by the top level, see ../deepcw/CMakeLists.txt
  find_package(FFTW3 COMPONENTS single REQUIRED)
endif ()

add_executable(test_cw_morse_table test_cw_morse_table.cpp)
target_link_libraries(test_cw_morse_table PRIVATE cw_modem ${FFTW3_LIBRARIES})
add_test(NAME test_cw_morse_table COMMAND test_cw_morse_table)

add_executable(test_cw_modem test_cw_modem.cpp)
target_link_libraries(test_cw_modem PRIVATE cw_modem ${FFTW3_LIBRARIES})
add_test(NAME test_cw_modem COMMAND test_cw_modem)

add_executable(test_cw_gt_demod test_cw_gt_demod.cpp)
target_link_libraries(test_cw_gt_demod PRIVATE cw_modem ${FFTW3_LIBRARIES})
add_test(NAME test_cw_gt_demod COMMAND test_cw_gt_demod)

if (TARGET deepcw)
  add_executable(test_deepcw test_deepcw.cpp)
  target_link_libraries(test_deepcw PRIVATE cw_modem deepcw ${FFTW3_LIBRARIES})
  target_compile_definitions(test_deepcw PRIVATE
    DEEPCW_MODEL_DIR="${CMAKE_BINARY_DIR}/models/deepcw")
  if (WIN32)
    # next to onnxruntime.dll, which is loaded from the folder of the program
    set_target_properties (test_deepcw PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  endif ()
  add_test(NAME test_deepcw COMMAND test_deepcw)
  # 77: no ONNX Runtime 1.23 here (CW then decodes with GT): skipped
  set_tests_properties (test_deepcw PROPERTIES
    PASS_REGULAR_EXPRESSION "test_deepcw: all checks passed"
    SKIP_RETURN_CODE 77
  )
endif ()
