add_executable(PiccoAbMarkerTest
  PiccoAbMarkerTest.cpp
  ${REPO_ROOT}/src/network/PiccoAbMarker.cpp
)

target_include_directories(PiccoAbMarkerTest PRIVATE
  ${REPO_ROOT}/src/network
)

target_compile_definitions(PiccoAbMarkerTest PRIVATE FREEINK_DEVICE_PICCO=1)

target_link_libraries(PiccoAbMarkerTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(PiccoAbMarkerTest)
