# Whole-plugin tests: processor response / stress tests + editor snapshots (PNG).
#   StEqPluginTests [--state-compat] [--snapshot <dir>] [--video <dir> [scene ...]]
# Links the plugin's shared-code library, so it exercises the real processor.
juce_add_console_app(StEqPluginTests PRODUCT_NAME "StEqPluginTests")
target_sources(StEqPluginTests PRIVATE PluginTests.cpp ToneTests.cpp VideoRender.cpp StateCompat.cpp)
target_compile_features(StEqPluginTests PRIVATE cxx_std_20)
target_link_libraries(StEqPluginTests PRIVATE STEQ)
target_include_directories(StEqPluginTests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../Source")
target_include_directories(StEqPluginTests PRIVATE $<TARGET_PROPERTY:STEQ,INCLUDE_DIRECTORIES>)
target_compile_definitions(StEqPluginTests PRIVATE $<TARGET_PROPERTY:STEQ,COMPILE_DEFINITIONS> $<TARGET_PROPERTY:STEQ,INTERFACE_COMPILE_DEFINITIONS>)

# states saved by released versions (see fixtures/README.md), embedded so the tool runs anywhere
file(GLOB STEQ_STATE_FIXTURES CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/fixtures/*.gz" "${CMAKE_CURRENT_LIST_DIR}/fixtures/*.csv")
juce_add_binary_data(StEqStateFixtures HEADER_NAME "StateFixtures.h" NAMESPACE "StateFixtures" SOURCES ${STEQ_STATE_FIXTURES})
target_link_libraries(StEqPluginTests PRIVATE StEqStateFixtures)

if(APPLE)
    target_link_libraries(StEqPluginTests PRIVATE "-framework AudioToolbox")
endif()
