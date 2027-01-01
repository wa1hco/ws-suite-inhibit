add_executable (test_adif_log
  test_adif_log.cpp
  ${CMAKE_SOURCE_DIR}/logbook/AdifLog.cpp
)
set_target_properties (test_adif_log PROPERTIES AUTOMOC FALSE)
target_include_directories (test_adif_log PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries (test_adif_log PRIVATE Qt5::Core)
add_test (NAME test_adif_log COMMAND test_adif_log)
set_tests_properties (test_adif_log PROPERTIES
  PASS_REGULAR_EXPRESSION "test_adif_log: all checks passed"
)
