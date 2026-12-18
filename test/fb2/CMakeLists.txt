add_executable(Fb2Test
  Fb2Test.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Fb2.cpp
  ${REPO_ROOT}/lib/Epub/Epub/BookMetadataCache.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(Fb2Test PRIVATE
  ${REPO_ROOT}/test/book_metadata_cache/stubs
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
)
target_link_libraries(Fb2Test PRIVATE crosspoint_test_common GTest::gtest_main expat)
gtest_discover_tests(Fb2Test)
