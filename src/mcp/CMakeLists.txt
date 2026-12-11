# AI control (docs/help/ai-control.md): the wire, the tool list and the MCP
# session the app and its bridge share. Qt Core and Network only.
add_library(gigchain_mcp STATIC
    McpWire.h McpWire.cpp
    McpCatalog.h McpCatalog.cpp
    McpSession.h McpSession.cpp
    AppLink.h AppLink.cpp
    PeerCheck.h
)
# Who is at the other end of the socket (PeerCheck_win/_linux/_mac.cpp).
gigchain_platform_sources(gigchain_mcp PeerCheck)
if(WIN32)
    target_compile_definitions(gigchain_mcp PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(gigchain_mcp PRIVATE advapi32) # (OpenProcessToken, GetTokenInformation)
endif()
qt_add_resources(gigchain_mcp gigchain_mcp_tools PREFIX /gigchain/mcp FILES tools.json)
set_target_properties(gigchain_mcp PROPERTIES AUTOMOC ON)
target_include_directories(gigchain_mcp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gigchain_mcp PUBLIC gigchain::core Qt6::Core Qt6::Network)
gigchain_target_defaults(gigchain_mcp)

# The bridge an AI app starts (MCP on stdin/stdout), next to the app.
qt_add_executable(gigchain_mcp_bridge main.cpp)
set_target_properties(gigchain_mcp_bridge PROPERTIES OUTPUT_NAME ${PRODUCT_EXECUTABLE}Mcp AUTOMOC ON)
if(WIN32) # a console program: the AI app talks to it through stdin/stdout
    set_target_properties(gigchain_mcp_bridge PROPERTIES WIN32_EXECUTABLE OFF)
endif()
if(APPLE) # inside the app's bundle, next to its executable
    set_target_properties(gigchain_mcp_bridge PROPERTIES MACOSX_BUNDLE OFF
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${PRODUCT_NAME}.app/Contents/MacOS")
endif()
target_link_libraries(gigchain_mcp_bridge PRIVATE gigchain_mcp)
gigchain_target_defaults(gigchain_mcp_bridge)
gigchain_version_resource(gigchain_mcp_bridge "${PRODUCT_NAME} MCP bridge")
