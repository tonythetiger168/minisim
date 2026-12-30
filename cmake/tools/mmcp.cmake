# mmcp: the minisim engines as MCP tools for AI agents (docs/MCP.md).
# Python standard library only. The test runs the protocol and plug-in checks
# everywhere, and the engine checks when msim, mlint and mdebug are built.
include_guard(GLOBAL)
include(GNUInstallDirs)
install(PROGRAMS tools/mmcp.py DESTINATION ${CMAKE_INSTALL_BINDIR} RENAME mmcp)
install(DIRECTORY DESTINATION ${CMAKE_INSTALL_DATADIR}/minisim/mcp)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  if(TARGET msim AND TARGET mlint AND TARGET mdebug)
    add_test(NAME mmcp
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/mmcp_test.py ${CMAKE_SOURCE_DIR} $<TARGET_FILE_DIR:msim>)
  else()
    add_test(NAME mmcp
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/mmcp_test.py ${CMAKE_SOURCE_DIR})
  endif()
endif()

# magent: verification agents judged by the engines (docs/AGENTS.md), on mmcp.
install(PROGRAMS tools/magent.py DESTINATION ${CMAKE_INSTALL_BINDIR} RENAME magent)
# magent ask / chat search the manuals with msupport's index (a library here,
# not a program: msupport itself is not installed until it goes online).
install(FILES tools/msupport.py DESTINATION ${CMAKE_INSTALL_DATADIR}/minisim/agent)
# magent improve: the benchmark tasks it learns on by default (tests/agent_bench).
install(DIRECTORY tests/agent_bench/ DESTINATION ${CMAKE_INSTALL_DATADIR}/minisim/agent/bench)
install(DIRECTORY docs/ DESTINATION ${CMAKE_INSTALL_DATADIR}/minisim/manuals FILES_MATCHING PATTERN "*.md")
if(Python3_FOUND)
  if(TARGET msim AND TARGET mlint AND TARGET mdebug)
    add_test(NAME magent
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/magent_test.py ${CMAKE_SOURCE_DIR} $<TARGET_FILE_DIR:msim>)
  else()
    add_test(NAME magent
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/magent_test.py ${CMAKE_SOURCE_DIR})
  endif()
endif()

# examples/noca: mmcp registered with a computer-use agent, and a GUI smoke test
# of the mdebug viewer through the agent's browser service (run when
# GUI_SMOKE_URL names one; otherwise that part is skipped).
if(Python3_FOUND)
  if(TARGET msim AND TARGET mlint AND TARGET mdebug)
    add_test(NAME noca_example
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/noca_example_test.py ${CMAKE_SOURCE_DIR} $<TARGET_FILE_DIR:msim>)
  else()
    add_test(NAME noca_example
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/noca_example_test.py ${CMAKE_SOURCE_DIR})
  endif()
endif()
