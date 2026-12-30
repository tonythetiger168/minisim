# mvplat: the virtual platform (docs/VPLAT.md). RISC-V harts, a memory map of
# the bundled peripheral models, a JSON platform file. Plain C++20 and
# threads. Its engine headers (src/vp) are installed with the core package,
# so an extension library (vp/ext.hpp) builds against the same engine.
include_guard(GLOBAL)
find_package(Threads REQUIRED)
add_executable(mvplat src/mvplat.cpp)
target_include_directories(mvplat PRIVATE src ${CMAKE_BINARY_DIR}/gen)
target_link_libraries(mvplat PRIVATE Threads::Threads ${CMAKE_DL_LIBS})

# mvplat as DiffTest's reference model (src/vp/difftest_ref.cpp): the C
# functions NEMU and Spike export, loaded by DiffTest with dlopen.
add_library(mvplat_ref MODULE src/vp/difftest_ref.cpp)
set_target_properties(mvplat_ref PROPERTIES PREFIX "lib" OUTPUT_NAME mvplat_ref
                      C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
target_include_directories(mvplat_ref PRIVATE src ${CMAKE_BINARY_DIR}/gen)
target_link_libraries(mvplat_ref PRIVATE Threads::Threads)
add_executable(difftest_check tests/vplat/difftest_check.cpp)
target_include_directories(difftest_check PRIVATE src)
target_link_libraries(difftest_check PRIVATE ${CMAKE_DL_LIBS})

find_program(MVPLAT_BASH bash)
if(MVPLAT_BASH)
  # Programs, interrupts, harts on threads, PMP, the trace, platform errors.
  add_test(NAME mvplat
           COMMAND ${MVPLAT_BASH} ${CMAKE_SOURCE_DIR}/tests/mvplat.sh $<TARGET_FILE:mvplat>
                   ${CMAKE_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/mvplat_test)
  # The RISC-V architecture tests; skipped without clang for riscv32 or git.
  add_test(NAME mvplat_isa
           COMMAND ${MVPLAT_BASH} ${CMAKE_SOURCE_DIR}/tests/mvplat_isa.sh $<TARGET_FILE:mvplat>
                   ${CMAKE_CURRENT_BINARY_DIR}/mvplat_isa)
  set_tests_properties(mvplat_isa PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
  # The DiffTest reference library, driven as DiffTest drives it.
  add_test(NAME mvplat_difftest_ref
           COMMAND ${MVPLAT_BASH} ${CMAKE_SOURCE_DIR}/tests/mvplat_difftest.sh $<TARGET_FILE:difftest_check>
                   $<TARGET_FILE:mvplat_ref> ${CMAKE_SOURCE_DIR})
endif()

include(GNUInstallDirs)
install(TARGETS mvplat RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS mvplat_ref LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/minisim)
install(FILES src/vp/bus.hpp src/vp/devices.hpp src/vp/elf.hpp src/vp/ext.hpp src/vp/fdt.hpp src/vp/fpu.hpp src/vp/json.hpp
              src/vp/machine.hpp src/vp/rv32.hpp src/vp/vector.inc src/vp/vcrypto.inc src/vp/virtio.hpp src/vp/xj_e2.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/minisim/vp)
install(FILES docs/VPLAT.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
