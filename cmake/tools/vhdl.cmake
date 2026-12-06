# msim's VHDL front end (src/vhdl/, docs/VHDL.md): VHDL tests whose expected
# output was made with GHDL, mixed SystemVerilog/VHDL tests, and the vhdl2sv
# debug aid that prints the SystemVerilog msim simulates.
include_guard(GLOBAL)
if(NOT MINISIM_GHDL_REFERENCE_ONLY)
  add_executable(vhdl2sv ${CMAKE_SOURCE_DIR}/src/vhdl2sv.cpp)
  target_include_directories(vhdl2sv PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()
if(TARGET msim OR MINISIM_GHDL_REFERENCE_ONLY)
  find_program(GHDL ghdl)
  if(MINISIM_GHDL_REFERENCE_ONLY AND NOT GHDL)
    message(FATAL_ERROR "GHDL reference-only suite requires GHDL")
  endif()
  get_filename_component(VT "${CMAKE_CURRENT_LIST_DIR}/../../tests/vhdl" ABSOLUTE)
  # top | files | "ghdl" to re-check the golden with GHDL | data files | exit code
  set(VHDL_TESTS
    "counter_tb|counter.vhd,counter_tb.vhd|ghdl"
    "pkg_types|pkg_types.vhd|ghdl"
    "structure|structure.vhd|ghdl"
    "seq|seq.vhd|ghdl"
    "textio_math|textio_math.vhd|ghdl|textio_math.txt|1"
    "rom_records|rom_records.vhd|ghdl"
    "protected_tb|protected.vhd|ghdl"
    "access_tb|access.vhd|ghdl"
    "generic_pkg_tb|generic_pkg.vhd|ghdl"
    "sim_order_tb|sim_order.vhd|ghdl"
    "uncon_ports_tb|uncon_ports.vhd|ghdl"
    "sigattr_tb|sigattr.vhd|ghdl"
    "config_tb|config.vhd|ghdl"
    "top_cfg|config.vhd|ghdl"
    "gentype_tb|gentype.vhd|ghdl"
    "rangechk_tb|rangechk.vhd|ghdl||1"
    "portconv_tb|portconv.vhd|ghdl"
    "realimg_tb|realimg.vhd|ghdl"
    "blockhdr_tb|blockhdr.vhd|ghdl"
    "localpkg_tb|localpkg.vhd|ghdl"
    "subgen_tb|subgen.vhd|"
    "guarded_tb|guarded.vhd|ghdl"
    "std9_tb|std9.vhd|ghdl"
    "ioconv_tb|ioconv.vhd|ghdl"
    "localpkg2_tb|localpkg2.vhd|"
    "pkggen_tb|pkggen.vhd|ghdl"
    "pkggen_types_tb|pkggen_types.vhd|"
    "vhdl2019_tb|vhdl2019.vhd|"
    "vhdl2019b_tb|vhdl2019b.vhd|"
    "vhdl2019c_tb|vhdl2019c.vhd|"
    "vhdl2019_assert_tb|vhdl2019_assert.vhd|"
    "vhdl2019_views_tb|vhdl2019_views.vhd|"
    "vhdl2019_env_tb|vhdl2019_env.vhd|"
    "dir2019_tb|dir2019.vhd|"
    "callpath2019_tb|callpath2019.vhd|"
    "reflect2019_tb|reflect2019.vhd|"
    "mixed_sv_top|counter.vhd,mixed_sv_top.sv|"
    "mixed_vhdl_top|mixed_adder.sv,mixed_vhdl_top.vhd|"
    "mixed_uncon|uncon_ports.vhd,mixed_uncon.sv|")
  foreach(t ${VHDL_TESTS})
    string(REPLACE "|" ";" parts "${t}")
    list(GET parts 0 top)
    list(GET parts 1 files)
    list(GET parts 2 ghdl)
    list(LENGTH parts np)
    set(data "")
    set(rcarg "")
    set(ghdl_rc 0)
    if(np GREATER 3)
      list(GET parts 3 data)
    endif()
    if(np GREATER 4)
      list(GET parts 4 wrc)
      set(rcarg -DWANT_RC=${wrc})
      set(ghdl_rc ${wrc})
    endif()
    string(REPLACE "," ";" files "${files}")
    if(TARGET msim)
      add_test(NAME vhdl_${top}
               COMMAND ${CMAKE_COMMAND} -DMSIM=$<TARGET_FILE:msim> -DSRC=${VT} -DTOP=${top} "-DFILES=${files}"
                       "-DDATA=${data}" ${rcarg} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/vhdl_${top} -P ${VT}/run_vhdl.cmake)
    endif()
    if(ghdl STREQUAL "ghdl" AND GHDL)
      add_test(NAME vhdl_ghdl_${top}
               COMMAND ${CMAKE_COMMAND} "-DGHDL=${GHDL}" -DSRC=${VT} -DTOP=${top} "-DFILES=${files}"
                       "-DDATA=${data}" "-DWANT_RC=${ghdl_rc}" -DOUT=${CMAKE_CURRENT_BINARY_DIR}/vhdl_ghdl_${top} -P ${VT}/ghdl_check.cmake)
    endif()
  endforeach()
  if(MINISIM_GHDL_REFERENCE_ONLY)
    return()
  endif()
  # +define+ names a VHDL conditional analysis identifier (1076-2019 24.2)
  add_test(NAME vhdl_cond_define
           COMMAND ${CMAKE_COMMAND} -DMSIM=$<TARGET_FILE:msim> -DSRC=${VT} -DTOP=vhdl2019b_tb "-DFILES=vhdl2019b.vhd"
                   -DEXTRA=+define+MY_MODE=fast -DGOLDEN=vhdl2019b_define.out
                   -DOUT=${CMAKE_CURRENT_BINARY_DIR}/vhdl_cond_define -P ${VT}/run_vhdl.cmake)
endif()
