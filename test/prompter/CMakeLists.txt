add_executable(PrompterTest
  PrompterTest.cpp
  ${REPO_ROOT}/src/activities/reader/TeleprompterScript.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(PrompterTest PRIVATE
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/src/activities/reader
)
target_link_libraries(PrompterTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PrompterTest)
