# AI control (docs/help/ai-control.md): the shared parts, and the real bridge end to end.
gigchain_add_test(tst_mcp_wire SOURCES tst_mcp_wire.cpp LIBS gigchain_mcp)
gigchain_add_test(tst_mcp_bridge SOURCES tst_mcp_bridge.cpp LIBS gigchain_ui)
target_compile_definitions(tst_mcp_bridge PRIVATE GCK_MCP_BRIDGE="$<TARGET_FILE:gigchain_mcp_bridge>")
add_dependencies(tst_mcp_bridge gigchain_mcp_bridge) # (it runs the bridge)
