# Every execution mode must print the same. The reference is the interpreter
# with only event-driven processes, on one thread. The default interpreter
# (static schedule, clocked functions, partitions, every hardware thread),
# the same on one thread, and msim -compile must match it.
# -O1 keeps the C++ builds quick. Called with -DMSIM=<msim> -DSRC=<source dir> -DOUT=<scratch dir>,
# and -DSHARD=<k> -DSHARDS=<n> to run only every n-th case from the k-th
# (CMakeLists.txt registers msim_compile_0 .. _<n-1>: each build compiles
# the kernel, about 20 s, so the cases run in parallel test processes).
if(NOT DEFINED SHARDS)
  set(SHARDS 1)
  set(SHARD 0)
endif()
set(ran 0)
set(CASES
  "examples/compound.sv"
  "examples/div.sv"
  "examples/signed.sv"
  "examples/strengths.sv"
  "examples/tasks.sv"
  "examples/autotask.sv"
  "examples/flatsub.sv"
  "examples/flatshare.sv"
  "-cfiles 3 examples/flatshare.sv"
  "examples/coseg.sv"
  "-no-cycle examples/coshare.sv"
  "-no-cycle -cfiles 3 examples/coshare.sv"
  "-no-cycle examples/costrlit.sv"
  "examples/nbatemp.sv"
  "examples/tmppart.sv"
  "examples/breakcont.sv"
  "examples/hierarchy.sv"
  "examples/checks.sv"
  "examples/comb.sv"
  "examples/cycle.sv"
  "examples/memories.sv"
  "examples/assertions.sv"
  "-cfiles 3 examples/memories.sv"
  "-cfiles 3 examples/assertions.sv"
  "-cfiles 3 examples/islands.sv"
  "-cfiles 3 examples/deadcopy.sv"
  "-cfiles 3 examples/widesplit.sv"
  "-cfiles 3 examples/timeps.sv"
  "examples/loopreset.sv"
  "-cfiles 3 examples/loopreset.sv"
  "examples/seqtemp.sv"
  "examples/seqtmpidx.sv +define+LFSR"
  "examples/atstarpriv.sv"
  "examples/emptycall.sv"
  "examples/privtmp.sv"
  "examples/wideslice.sv"
  "examples/nbadelay.sv"
  "examples/conek.sv"
  "examples/xassign.sv"
  "examples/directnba.sv"
  "examples/startorder.sv"
  "-x-assign 0 -x-initial 0 examples/directnba.sv"
  "examples/dircomb.sv"
  "-x-assign 0 -x-initial 0 examples/dircomb.sv"
  "examples/constprop.sv"
  "-x-assign 0 -x-initial 0 examples/constprop.sv"
  "examples/sliceoob.sv"
  "examples/seqsys.sv"
  "-x-assign 0 -x-initial 0 examples/seqsys.sv"
  "-x-assign 0 -x-initial 0 examples/xassign.sv"
  "-x-assign 0 -x-initial 0 examples/xinit2state.sv"
  "-x-initial 0 examples/xinitlevel.sv"
  "-x-assign 0 -x-initial 0 examples/xinitlevel.sv"
  "-x-assign 0 -x-initial 0 examples/xinitopen.sv"
  "examples/widesel.sv"
  "examples/wideops.sv"
  "-cfiles 3 examples/atstarpriv.sv"
  "-cfiles 3 examples/seqtemp.sv"
  "examples/shareinst.sv"
  "-no-cycle examples/shareev.sv"
  "-no-cycle -cfiles 3 examples/shareev.sv"
  "examples/shareport.sv"
  "examples/privpart.sv"
  "-x-assign 0 -x-initial 0 examples/privpart.sv"
  "-noassert examples/noassert.sv"
  "examples/parpub.sv"
  "examples/cdly.sv"
  "examples/partchain.sv"
  "examples/snapnba.sv"
  "-x-assign 0 -x-initial 0 examples/snapnba.sv"
  "examples/privarr.sv"
  "-x-assign 0 -x-initial 0 examples/privarr.sv"
  "examples/caseswitch.sv"
  "-x-assign 0 -x-initial 0 examples/caseswitch.sv"
  "examples/clkgate.sv"
  "-x-assign 0 -x-initial 0 examples/clkgate.sv"
  "examples/constsel.sv"
  "-x-assign 0 -x-initial 0 examples/constsel.sv"
  "examples/deadseq.sv"
  "-x-assign 0 -x-initial 0 examples/deadseq.sv"
  "examples/procorder.sv"
  "examples/onebitclk.sv"
  "examples/twostore.sv"
  "-x-assign 0 -x-initial 0 examples/twostore.sv"
  "examples/dirmark.sv"
  "-x-assign 0 -x-initial 0 examples/dirmark.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/dirmark.sv"
  "examples/actwide.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/actwide.sv"
  "examples/conerst.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/conerst.sv"
  "examples/actchain.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/actchain.sv"
  "examples/widefw.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/widefw.sv"
  "examples/widepart.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/widepart.sv"
  "examples/armzero.sv"
  "-2state-only -x-assign 0 examples/armzero.sv"
  "examples/mergegate.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/mergegate.sv"
  "examples/fullpart.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/fullpart.sv"
  "examples/selfchain.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/selfchain.sv"
  "examples/evslice.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/evslice.sv"
  "-x-assign 0 -x-initial 0 examples/armev.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/armev.sv"
  "-x-assign 0 -x-initial 0 examples/widearr.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/widearr.sv"
  "-x-assign 0 -x-initial 0 examples/widecopy.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/widecopy.sv"
  "examples/repwide.sv"
  "-2state-only examples/repwide.sv"
  "examples/fncopy.sv"
  "-2state-only examples/fncopy.sv"
  "examples/unroll_calls.sv"
  "-2state-only examples/unroll_calls.sv"
  "examples/unroll_bounds.sv"
  "-2state-only examples/unroll_bounds.sv"
  "examples/pass_glitch.sv"
  "-2state-only examples/pass_glitch.sv"
  "examples/pass_edges.sv"
  "-2state-only examples/pass_edges.sv"
  "examples/dyn_field_pick.sv"
  "-2state-only examples/dyn_field_pick.sv"
  "-no-cycle examples/dyn_field_pick.sv"
  "examples/dynslice_in2.sv"
  "-2state-only examples/dynslice_in2.sv"
  "-no-cycle -2state-only examples/dynslice_in2.sv"
  "tests/spec/11.5.1-dynslice-oracle.sv"
  "examples/split_wire_wait.sv"
  "-no-cycle examples/split_wire_wait.sv"
  "examples/seqassert.sv"
  "-x-assign 0 -x-initial 0 examples/seqassert.sv"
  "-2state-only -x-assign 0 -x-initial 0 examples/seqassert.sv"
  "-x-assign 0 -x-initial 0 examples/procorder.sv"
  "-x-assign 0 -x-initial 0 examples/parpub.sv"
  "examples/manygroups.sv"
  "examples/vecclk.sv"
  "examples/icgclk.sv"
  "examples/forceinit.sv"
  "examples/forcemix.sv"
  "-x-assign 0 -x-initial 0 examples/vecclk.sv"
  "-x-assign 0 -x-initial 0 examples/icgclk.sv"
  "examples/islands.sv"
  "examples/combbranch.sv"
  "examples/combcycle.sv"
  "examples/ringcycle.sv"
  "examples/meshshare.sv"
  "examples/combsplit.sv"
  "examples/combbidx.sv"
  "examples/clkcone.sv"
  "examples/combcall.sv"
  "examples/rstcopy.sv"
  "examples/deadcopy.sv"
  "examples/widesplit.sv"
  "examples/timeps.sv"
  "bench/chain.sv +define+END_TIME=2000"
  "examples/cli/init.sv"
  "examples/cli/adder.sv examples/cli/adder_tb.sv -top adder_tb +define+WIDTH=8"
  "examples/cli/spin.sv -maxtime 25"
  "bench/lanes.sv +define+END_TIME=2000"
  "tests/spec/35.5.6-arg-types.sv tests/spec/data/dpi/types.c"
  "tests/spec/35.5.6-shortreal.sv tests/spec/data/dpi/shortreal.c"
  "examples/mixed.sv"
  "-cfiles 3 examples/mixed.sv"
  "examples/nomix.sv"
  "examples/widebits.sv"
  "examples/wiresub.sv"
  "examples/wiresubgate.sv"
  "examples/wiresubpart.sv"
  "examples/icglatch.sv"
  "examples/combdly.sv"
  "examples/boxnet.sv"
  "examples/combring.sv"
  "examples/romfold.sv"
  "examples/fusepar.sv"
  "-no-cycle examples/nbaskip.sv"
  "-no-cycle examples/nbaskippart.sv"
  "-no-cycle examples/bigseq.sv"
  "-no-cycle examples/setpart.sv"
  "-no-cycle examples/seqtmp_bidx.sv"
  "-no-cycle -2state-only examples/seqtmp_bidx.sv"
  "examples/seqtmp_bidx.sv"
  "examples/seqtmp_bidx2.sv"
  "-no-cycle examples/seqtmp_bidx2.sv"
  "-2state-only examples/seqtmp_bidx2.sv"
  "-no-cycle -2state-only examples/seqtmp_bidx2.sv"
  "-xprop examples/seqtmp_bidx2.sv"
  "examples/seqtmp_bidx_x.sv"
  "-no-cycle examples/seqtmp_bidx_x.sv"
  "examples/loopcall_pick.sv"
  "-no-cycle examples/loopcall_pick.sv"
  "-2state-only examples/loopcall_pick.sv"
  "examples/dynfield_sel.sv"
  "-no-cycle examples/dynfield_sel.sv"
  "-2state-only examples/dynfield_sel.sv"
  "-no-cycle -2state-only examples/dynfield_sel.sv"
  "examples/dynfield_x.sv"
  "-no-cycle examples/dynfield_x.sv"
  "examples/widesame.sv"
  "-no-cycle examples/widesame.sv"
  "examples/selfcount.sv"
  "-no-cycle examples/seqgroup.sv"
  "examples/seqgroup.sv"
  "-no-cycle examples/sliceof.sv"
  "examples/sliceof.sv"
  "-no-cycle examples/quiettmp.sv"
  "examples/quiettmp.sv"
  "-no-cycle examples/pubpart.sv"
  "examples/pubpart.sv"
  "-no-cycle examples/bitrun.sv"
  "examples/bitrun.sv"
  "-no-cycle examples/arrread.sv"
  "examples/arrread.sv"
  "-no-cycle examples/lazymemo.sv"
  "examples/lazymemo.sv"
  "-no-cycle examples/inlinewire.sv"
  "examples/inlinewire.sv"
  "-no-cycle examples/reppure.sv"
  "examples/reppure.sv"
  "tests/spec/25.9-vif-nba-clocked.sv"
  "tests/spec/24.3.1-program-reactive.sv"
  "tests/spec/38.10-vpi-primitives.sv tests/spec/data/vpi/prims.c"
  "tests/spec/6.20.2-unpacked-struct-parameter.sv"
  "tests/spec/23.3.3.7-port-passes-strength.sv"
  "-no-static-comb tests/spec/9.2.2.2-comb-cycle-defaults-event.sv")
set(n 0)
foreach(c IN LISTS CASES)
  math(EXPR mine "${n} % ${SHARDS}")
  if(NOT mine EQUAL SHARD)
    math(EXPR n "${n} + 1")
    continue()
  endif()
  math(EXPR ran "${ran} + 1")
  separate_arguments(args UNIX_COMMAND "${c}")
  set(files "")
  foreach(a IN LISTS args)
    if(a MATCHES "\\.(sv|c)$")
      list(APPEND files "${SRC}/${a}")
    else()
      list(APPEND files "${a}")
    endif()
  endforeach()
  execute_process(COMMAND ${MSIM} -threads 1 -no-static-comb -no-static-seq -no-partition ${files}
                  OUTPUT_VARIABLE want RESULT_VARIABLE r1)
  execute_process(COMMAND ${MSIM} -threads 1 ${files} OUTPUT_VARIABLE one RESULT_VARIABLE r4)
  if(NOT r4 EQUAL 0 OR NOT want STREQUAL one)
    message(FATAL_ERROR "${c}: -threads 1 differs\n--- event-driven\n${want}--- -threads 1\n${one}")
  endif()
  execute_process(COMMAND ${MSIM} ${files} OUTPUT_VARIABLE lev RESULT_VARIABLE r3)
  if(NOT r3 EQUAL 0 OR NOT want STREQUAL lev)
    message(FATAL_ERROR "${c}: static combinational schedule differs\n--- event-driven\n${want}--- levelized\n${lev}")
  endif()
  if(c MATCHES "bigseq")
    set(ENV{MSIM_OUTLINEMIN} 1)
    set(ENV{MSIM_SPLITPIECE} 1500)
    set(ENV{MSIM_EXECGB} 0)   # the C++ build in a fresh msim (msim.cpp runPlan)
  endif()
  if(c MATCHES "coseg")
    set(ENV{MSIM_OUTLINEMIN} 1)   # split even a small coroutine
    set(ENV{MSIM_COPIECE} 100)    # into pieces of a few lines
  endif()
  if(c MATCHES "flatsub")
    set(ENV{MSIM_FLATSUBMIN} 0)   # outline the plain task bodies of a small process
    set(ENV{MSIM_COLDMIN} 1)      # and compile every process function at -O0
  endif()
  if(c MATCHES "flatshare")
    set(ENV{MSIM_FLATSUBMIN} 0)     # outline the tasks of a small process
    set(ENV{MSIM_SHAREFLATMIN} 0)   # and share the same-shaped ones however small
  endif()
  # The slang AST freed before codegen (msim.cpp; on its own only past
  # 4 GB, e.g. XiangShan): nothing after it may read the AST.
  set(ENV{MSIM_FREEAST} 1)
  execute_process(COMMAND ${MSIM} -compile -O1 -o ${OUT}/c${n} ${files}
                  OUTPUT_VARIABLE got RESULT_VARIABLE r2 ERROR_VARIABLE err)
  unset(ENV{MSIM_FREEAST})
  unset(ENV{MSIM_OUTLINEMIN})
  unset(ENV{MSIM_SPLITPIECE})
  unset(ENV{MSIM_EXECGB})
  unset(ENV{MSIM_FLATSUBMIN})
  unset(ENV{MSIM_COLDMIN})
  unset(ENV{MSIM_SHAREFLATMIN})
  unset(ENV{MSIM_COPIECE})
  if(NOT r1 EQUAL 0 OR NOT r2 EQUAL 0)
    message(FATAL_ERROR "${c}: exit ${r1} (interpreter) / ${r2} (-compile)\n${err}")
  endif()
  if(err MATCHES "using the interpreter")
    message(FATAL_ERROR "${c}: -compile fell back to the interpreter\n${err}")
  endif()
  # A constant forced on a signal nothing else writes stays compiled.
  if(c STREQUAL "examples/forceinit.sv" AND err MATCHES "interpreted")
    message(FATAL_ERROR "${c}: the force ran in mixed mode\n${err}")
  endif()
  if(NOT want STREQUAL got)
    message(FATAL_ERROR "${c}: -compile output differs\n--- interpreter\n${want}--- compiled\n${got}")
  endif()
  # Run-time field reads in place (codegen.hpp, Op::Slice of a DynSlice
  # chain): the same with that path off, which copies the whole value.
  if(c MATCHES "dynfield" AND NOT c MATCHES "-no-cycle")
    set(ENV{MSIM_NOWIDEBITS} 1)
    execute_process(COMMAND ${MSIM} -compile -O1 -o ${OUT}/c${n}nw ${files}
                    OUTPUT_VARIABLE gotnw RESULT_VARIABLE rnw ERROR_VARIABLE errnw)
    unset(ENV{MSIM_NOWIDEBITS})
    if(NOT rnw EQUAL 0 OR NOT want STREQUAL gotnw)
      message(FATAL_ERROR "${c}: MSIM_NOWIDEBITS=1 differs (exit ${rnw})\n--- interpreter\n${want}--- compiled\n${gotnw}\n${errnw}")
    endif()
  endif()
  # Monitors per instance with their own strings and constants: one
  # coroutine for three of them (the fourth's constant is too far off).
  if(c MATCHES "coshare")
    file(GLOB csrc ${OUT}/c${n}/*.cpp ${OUT}/c${n}/*.hpp)
    set(gen "")
    foreach(f ${csrc})
      file(READ ${f} ct)
      string(APPEND gen "${ct}")
    endforeach()
    string(REGEX MATCHALL "Task procS[_0-9a-f]+\\(const void\\* x_\\) {" hits "${gen}")
    list(LENGTH hits nh)
    if(NOT nh EQUAL 1 OR NOT gen MATCHES "SLIT|AAT\\[")
      message(FATAL_ERROR "${c}: ${nh} shared coroutines (expected 1, with its literals as slots)")
    endif()
  endif()
  # -2state-only: a private signal is 8 bytes (its value), the output the same.
  if(c MATCHES "-2state-only")
    file(GLOB psrc ${OUT}/c${n}/*.cpp ${OUT}/c${n}/*.hpp)
    set(gen "")
    foreach(f ${psrc})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    if(NOT gen MATCHES "static_assert\\(sizeof\\(PSig\\) == 8\\)")
      message(FATAL_ERROR "${c}: private signals are not 8 bytes")
    endif()
    # The clock's own cone runs on its edges, the reset's large cone apart.
    if(c MATCHES "conerst" AND NOT gen MATCHES "addComb\\(combConeK, nullptr, \\{0\\}\\)")
      message(FATAL_ERROR "${c}: the clock cone is not split from the reset's")
    endif()
  endif()
  # Clocked blocks with immediate assertions run in the cycle domain:
  # the condition compiled, no coroutine calling runAssert.
  if(c MATCHES "seqassert")
    file(GLOB asrc ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${asrc})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    if(NOT gen MATCHES "runAssertOk\\(AI" OR gen MATCHES "runAssert\\(AI")
      message(FATAL_ERROR "${c}: an asserting clocked block is not in the cycle domain")
    endif()
  endif()
  # Same-shaped monitors with their own string literals (firtool's
  # filename = "Foo.scala"): one shared coroutine, the literal a slot.
  if(c MATCHES "costrlit")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "mkstr\\(SLIT\\[")
      message(FATAL_ERROR "${c}: the string literals are not shared slots")
    endif()
  endif()
  if(c MATCHES "coseg")
    file(READ ${OUT}/c${n}/design.cpp gen)
    string(REGEX MATCHALL "static int proc[0-9]+_c[0-9]+\\(int at\\)" hits "${gen}")
    list(LENGTH hits nh)
    if(nh LESS 4)
      message(FATAL_ERROR "${c}: ${nh} coroutine pieces (expected at least 4)")
    endif()
  endif()
  if(c MATCHES "flatsub")
    file(GLOB fsrc ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${fsrc})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    string(REGEX MATCHALL "bool proc[0-9]+_s[0-9]+\\(\\) {" hits "${gen}")
    list(LENGTH hits nh)
    if(NOT nh EQUAL 3)
      message(FATAL_ERROR "${c}: ${nh} task bodies outlined (expected 3: inc, twice, stop)")
    endif()
    string(REGEX MATCHALL "MSIM_O0 (static |inline )?(bool|int|void|Task) proc" cold "${gen}")
    list(LENGTH cold nc)
    if(nc LESS 3)
      message(FATAL_ERROR "${c}: ${nc} process functions marked -O0 with MSIM_COLDMIN=1 (expected at least 3)")
    endif()
  endif()
  if(c MATCHES "flatshare")
    file(GLOB fsrc ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${fsrc})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    string(REGEX MATCHALL "return proc[0-9a-z_]+\\(d\\);" hits "${gen}")   # split builds name functions by hash
    list(LENGTH hits nh)
    if(NOT nh EQUAL 3)
      message(FATAL_ERROR "${c}: ${nh} reset tasks call a shared template (expected 3)")
    endif()
  endif()
  # A list naming a vector by its full range joins the static comb
  # schedule.
  if(c MATCHES "-2state-only.*evslice")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHYATSTAR=1 ${MSIM} -compile -o ${OUT}/c${n}e ${files}
                    OUTPUT_VARIABLE gote RESULT_VARIABLE re ERROR_VARIABLE erre)
    if(NOT re EQUAL 0 OR NOT want STREQUAL gote OR NOT erre MATCHES "@\\* rotated: 1\n")
      message(FATAL_ERROR "${c}: expected one rotated block and the interpreter's output\n${gote}\n${erre}")
    endif()
  endif()
  # -2state-only by activity: the @* blocks arm where actQ sees an input
  # change (armHit), not by armChk's scan.
  if(c MATCHES "-2state-only.*armev")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_COMBACTMIN=1 MSIM_QCHUNK=1 MSIM_WHYCYCLE=1 ${MSIM} -compile -o ${OUT}/c${n}v ${files}
                    OUTPUT_VARIABLE gotv RESULT_VARIABLE rv ERROR_VARIABLE errv)
    if(NOT rv EQUAL 0 OR NOT want STREQUAL gotv OR NOT errv MATCHES "4 @\\* arms, 4 armed by actQ")
      message(FATAL_ERROR "${c}: expected 4 arms armed by actQ and the interpreter's output\n${gotv}\n${errv}")
    endif()
  endif()
  # A wide memory read port becomes private pieces, each read from its
  # slice of the array element in place (bitsV), not a copy of the element.
  if(c MATCHES "-2state-only.*widearr")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHYCYCLE=1 MSIM_PASTAT=1 ${MSIM} -compile -o ${OUT}/c${n}w ${files}
                    OUTPUT_VARIABLE gotw RESULT_VARIABLE rw ERROR_VARIABLE errw)
    file(GLOB wsrc ${OUT}/c${n}w/*.cpp)
    set(wgen "")
    foreach(f ${wsrc})
      file(READ ${f} t)
      string(APPEND wgen "${t}")
    endforeach()
    if(NOT rw EQUAL 0 OR NOT want STREQUAL gotw OR NOT errw MATCHES "2 wide signals kept as 6 pieces" OR NOT wgen MATCHES "bitsV\\(S\\.sigs\\[")
      message(FATAL_ERROR "${c}: expected both read ports in pieces read in place, and the interpreter's output\n${gotw}\n${errw}")
    endif()
    # PA holds the private signals only (codegen.hpp slotOf), not a slot
    # for every signal number.
    string(REGEX MATCH "PA: ([0-9]+) slots, ([0-9]+) private" pam "${errw}")
    if(NOT pam OR NOT CMAKE_MATCH_1 EQUAL CMAKE_MATCH_2)
      message(FATAL_ERROR "${c}: PA is not compact: ${pam}")
    endif()
  endif()
  # The cycle domain's 2-state pass by activity (codegen.hpp actQ), on
  # every design here with one unit per call: the same output as above.
  if(c MATCHES "^bench/|xinit|wiresub|domain|cycle|clk|gate|dirmark|actwide|conerst|actchain|widefw|widepart|armzero|mergegate|fullpart|selfchain|evslice|armev|widearr|widecopy")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_COMBACTMIN=1 MSIM_QCHUNK=1 ${MSIM} -compile -O1 -o ${OUT}/c${n}a ${files}
                    OUTPUT_VARIABLE gota RESULT_VARIABLE ra ERROR_VARIABLE erra)
    if(NOT ra EQUAL 0 OR NOT want STREQUAL gota)
      message(FATAL_ERROR "${c}: -compile with the activity pass differs\n--- interpreter\n${want}--- activity\n${gota}\n${erra}")
    endif()
    # Registers stored at their NBA mark their changes (PDM): actQ checks
    # those instead of scanning every one each pass.
    if(c MATCHES "dirmark")
      file(GLOB asrc ${OUT}/c${n}a/*.cpp)
      set(agen "")
      foreach(f ${asrc})
        file(READ ${f} t)
        string(APPEND agen "${t}")
      endforeach()
      if(NOT agen MATCHES "ADLN = [1-9]")
        message(FATAL_ERROR "${c}: no direct register is checked by its change mark")
      endif()
    endif()
    # -2state-only: each call's wrapper checks its private outputs inline,
    # marking the later stages and not its own call.
    if(c MATCHES "-2state-only.*actchain")
      file(GLOB asrc ${OUT}/c${n}a/*.cpp)
      set(agen "")
      foreach(f ${asrc})
        file(READ ${f} t)
        string(APPEND agen "${t}")
      endforeach()
      if(NOT agen MATCHES "QW0\\(\\) \\{ [^}]*const uint64_t v = P[0-9]+\\.v; if \\(v != h\\.v\\) \\{ h\\.v = v; CDW\\[0\\] \\|= 0x[0-9a-f]*[26ae]ULL;")
        message(FATAL_ERROR "${c}: no inline output check in the call wrappers")
      endif()
      # One copy of the domain: no 4-state comb pass, the clocked functions
      # call their 2-state bodies.
      if(agen MATCHES "void combP" OR NOT agen MATCHES "static void ds[0-9]+\\(\\) \\{ ds[0-9]+_2\\(\\); \\}")
        message(FATAL_ERROR "${c}: -2state-only emitted a 4-state copy of the cycle domain")
      endif()
    endif()
    # -2state-only: wide comb writes compare words in place (a memory read
    # port from its element, a shifted field, a wide xor).
    if(c MATCHES "-2state-only.*widefw")
      file(GLOB asrc ${OUT}/c${n}a/*.cpp)
      set(agen "")
      foreach(f ${asrc})
        file(READ ${f} t)
        string(APPEND agen "${t}")
      endforeach()
      if(NOT agen MATCHES "S\\.fw\\([0-9]+, S\\.sigs\\[a_\\]\\.val\\)" OR NOT agen MATCHES "FWSF\\([0-9]+, " OR NOT agen MATCHES "FWW\\([0-9]+, ")
        message(FATAL_ERROR "${c}: a wide comb write builds a Val (expected the in-place element read, FWSF and FWW)")
      endif()
    endif()
    # -2state-only: a wide part of a wider signal reads its words in place
    # (shifted at an odd offset), not through the whole 16387-bit value.
    if(c MATCHES "-2state-only.*widepart")
      file(GLOB asrc ${OUT}/c${n}a/*.cpp)
      set(agen "")
      foreach(f ${asrc})
        file(READ ${f} t)
        string(APPEND agen "${t}")
      endforeach()
      if(NOT agen MATCHES "\\(limbV\\(S\\.sigs\\[[0-9]+\\]\\.val, 0\\) >> 7\\) \\| \\(limbV\\(S\\.sigs\\[[0-9]+\\]\\.val, 1\\) << 57\\)")
        message(FATAL_ERROR "${c}: a wide slice of a wide signal is not read from its words")
      endif()
    endif()
    # A wide register only the commit writes is not scanned each pass;
    # the one the initial block also writes is.
    if(c MATCHES "actwide")
      file(GLOB asrc ${OUT}/c${n}a/*.cpp)
      set(agen "")
      foreach(f ${asrc})
        file(READ ${f} t)
        string(APPEND agen "${t}")
      endforeach()
      if(NOT agen MATCHES "ASRCN *= *1;")
        message(FATAL_ERROR "${c}: expected exactly one scanned source (w2)")
      endif()
    endif()
    file(REMOVE_RECURSE ${OUT}/c${n}a)
  endif()
  # The benchmark's registers and wires must stay plain variables of the
  # cycle domain (codegen.hpp privateSigs): without them it runs 10x slower
  # and prints the same.
  if(c MATCHES "^bench/lanes")
    file(READ ${OUT}/c${n}/design.cpp gen)
    string(REGEX MATCHALL "PSig&? P[0-9]+" hits "${gen}")
    list(LENGTH hits nh)
    if(nh LESS 48)
      message(FATAL_ERROR "${c}: only ${nh} signals private to the cycle domain (expected 48)")
    endif()
  endif()
  # Nothing unknown is left, so the cycle domain runs 2-state: a register
  # piece -compile made starts at 0 (PINIT), and a read past a table's end
  # is 0 (g_oobZero), as with Verilator's --x-assign 0.
  if(c MATCHES "xinit2state")
    if(NOT got MATCHES "acc=38 pick=11 last=0")
      message(FATAL_ERROR "${c}: an unknown value is left\n${got}")
    endif()
    set(ENV{MSIM_WHY4} 50)
    execute_process(COMMAND ${OUT}/c${n}/simv OUTPUT_VARIABLE w4o ERROR_VARIABLE w4)
    unset(ENV{MSIM_WHY4})
    if(w4 MATCHES "4-state")
      message(FATAL_ERROR "${c}: the cycle domain stays 4-state\n${w4}")
    endif()
  endif()
  # -x-initial 0: level-sensitive blocks whose inputs never change ran
  # once at time 0 (msim.cpp levelBlocksAtZero), as in Verilator and in
  # 4-state, where the X-to-0 change at reset runs them.
  if(c MATCHES "xinitlevel")
    if(NOT got MATCHES "m0=1 m1=1 b0=1 s=11 acc=90")
      message(FATAL_ERROR "${c}: a level-sensitive block did not run at time 0\n${got}")
    endif()
  endif()
  # -x-initial 0: an input port left open reads 0 (msim.cpp xInitialZero).
  if(c MATCHES "xinitopen")
    if(NOT got MATCHES "a=0 b=0000 n=5 part=0011 wide=00000003fffffffffffffffff")
      message(FATAL_ERROR "${c}: an open input is not 0\n${got}")
    endif()
  endif()
  # Shifted wide vectors sliced to 64 bits: from 64-bit words (wshf, all
  # three shift kinds), the same answer as the interpreter and Icarus.
  if(c STREQUAL "examples/widesel.sv")
    if(NOT got MATCHES "acc=bbf717d4")
      message(FATAL_ERROR "${c}: wrong field of a shifted wide vector\n${got}")
    endif()
    file(GLOB srcs ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${srcs})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    foreach(k 0 1 2)
      if(NOT gen MATCHES "wshf\\(W_, [0-9]+, [0-9]+, ${k},")
        message(FATAL_ERROR "${c}: shift kind ${k} still goes through Val")
      endif()
    endforeach()
  endif()
  # 2-state operators on values wider than 64 bits computed in words (WV<N>,
  # codegen fxW): the same answer as the interpreter and Icarus.
  if(c STREQUAL "examples/wideops.sv")
    if(NOT got MATCHES "acc=372a1b20")
      message(FATAL_ERROR "${c}: wrong wide 2-state result\n${got}")
    endif()
    file(GLOB srcs ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${srcs})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    foreach(k wvAdd wvAnd wvCmp wvEq wvAny wvAll wvParity wvShift wvPutW wvMul wvSlice vShlField)
      if(NOT gen MATCHES "${k}[<(]")
        message(FATAL_ERROR "${c}: ${k} not used: the wide operator still goes through Val")
      endif()
    endforeach()
  endif()
  # u0's debug registers: written only while a waveform watches (deadSeq).
  if(c STREQUAL "examples/deadseq.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "__builtin_expect\\(S\\.observed, 0\\)")
      message(FATAL_ERROR "${c}: the clocked writes nothing reads still run every cycle")
    endif()
  endif()
  # The 2-state copy of a direct clocked write stores the value word alone
  # (codegen.hpp pwv2).
  if(c STREQUAL "examples/twostore.sv")
    file(GLOB srcs ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${srcs})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    if(NOT gen MATCHES "if \\(P[0-9]+\\.v != n_\\) { P[0-9]+\\.v = n_; PDM\\(P[0-9]+\\); }")
      message(FATAL_ERROR "${c}: no 2-state clocked write stores the value word alone (and marks a change)")
    endif()
    # ... and the commit list stores value words alone while pclean holds.
    if(NOT gen MATCHES "if \\(C0TWO\\)")
      message(FATAL_ERROR "${c}: the commit list has no value-only path")
    endif()
  endif()
  # Mixed mode (codegen.hpp Codegen::mix): the compiled part is a library
  # msim loads, and what it cannot compile runs in msim's interpreter.
  if(c MATCHES "mixed\\.sv|^tests/spec/(25\\.9|24\\.3|38\\.10)")
    if(NOT EXISTS ${OUT}/c${n}/design.so)
      message(FATAL_ERROR "${c}: no mixed-mode library\n${err}")
    endif()
    if(c MATCHES "mixed\\.sv" AND NOT err MATCHES "processes interpreted")
      message(FATAL_ERROR "${c}: nothing left to the interpreter\n${err}")
    endif()
  endif()
  # A named initial nothing disables, a clocked block with a $display and an
  # automatic task writing bits of its output: all compiled, no mixed mode.
  if(c MATCHES "nomix\\.sv")
    # (by its messages: a design.so there may be another case's from an earlier run)
    if(err MATCHES "interpreted|mixed mode")
      message(FATAL_ERROR "${c}: mixed mode\n${err}")
    endif()
  endif()
  # Run-time bit selects of a wide vector read and write it in place.
  if(c STREQUAL "examples/widebits.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "bitsV\\(S\\.sigs" OR NOT gen MATCHES "S\\.setBitsV\\(")
      message(FATAL_ERROR "${c}: the wide selects copy the whole vector")
    endif()
  endif()
  # Whole-signal copies are read through their source and dropped
  # (msim.cpp substituteWires); the forced one, the net with two drivers
  # and the loop of copies stay.
  if(c STREQUAL "examples/wiresub.sv")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHYWIRESUB=1 ${MSIM} -compile -O1 -cc /bin/false -o ${OUT}/c${n}w ${files}
                    OUTPUT_QUIET ERROR_VARIABLE werr)
    if(NOT werr MATCHES "wire substitution: 16 of 19 copies")
      message(FATAL_ERROR "${c}: copies not substituted as expected\n${werr}")
    endif()
  endif()
  # Delayed gates elsewhere do not turn the substitution off; a copy of a
  # delayed gate's output stays.
  if(c STREQUAL "examples/wiresubgate.sv")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHYWIRESUB=1 ${MSIM} -compile -O1 -cc /bin/false -o ${OUT}/c${n}w ${files}
                    OUTPUT_QUIET ERROR_VARIABLE werr)
    if(NOT werr MATCHES "wire substitution: 8 of 9 copies")
      message(FATAL_ERROR "${c}: copies not substituted as expected\n${werr}")
    endif()
  endif()
  # A comb block with NBAs and a full list is ranked as comb logic.
  if(c STREQUAL "examples/combdly.sv")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHYATSTAR=1 ${MSIM} -compile -O1 -cc /bin/false -o ${OUT}/c${n}d ${files}
                    OUTPUT_QUIET ERROR_VARIABLE derr)
    if(NOT derr MATCHES "@\\* rotated: 1")
      message(FATAL_ERROR "${c}: the NBA comb block was not ranked\n${derr}")
    endif()
  endif()
  # Latch clock gates, one under another, all join clk's group.
  if(c STREQUAL "examples/icglatch.sv")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHYCYCLE=1 ${MSIM} -compile -O1 -cc /bin/false -o ${OUT}/c${n}g ${files}
                    OUTPUT_QUIET ERROR_VARIABLE gerr)
    if(NOT gerr MATCHES "3 clock gates kept, 0 used beside" OR NOT gerr MATCHES "clock group of 3: clk/1")
      message(FATAL_ERROR "${c}: latch clock gates not merged\n${gerr}")
    endif()
  endif()
  # A function with nested loops behind a net: unrolled, inlined, and its
  # one-bit copies merged into one copy per 16-bit lane (msim.cpp
  # mergeBitRuns), which then go to the lanes' own storage.
  if(c STREQUAL "examples/boxnet.sv")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHYCONST=1 ${MSIM} -compile -O1 -cc /bin/false -o ${OUT}/c${n}b ${files}
                    OUTPUT_QUIET ERROR_VARIABLE berr)
    if(NOT berr MATCHES "bit runs: 375 one-bit copies merged")
      message(FATAL_ERROR "${c}: the unrolled bit copies are not merged\n${berr}")
    endif()
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(gen MATCHES "v_insert\\(")
      message(FATAL_ERROR "${c}: a bit write copies the whole vector")
    endif()
  endif()
  # The blocks of a comb cycle too large to merge are marked in the compiled
  # schedule (Sim::Comb::onCycle), so only their final writes wake the next.
  if(c STREQUAL "examples/combring.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "S\\.combs\\[combBase \\+ \\(size_t\\)k\\]\\.onCycle = true")
      message(FATAL_ERROR "${c}: the ring's blocks are not marked as on a cycle")
    endif()
  endif()
  # Parameter array reads at constant indices are folded (no AREAD left).
  if(c STREQUAL "examples/romfold.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    string(REGEX MATCHALL "DSL\\(" dsl "${gen}")
    list(LENGTH dsl ndsl)   # 1: the helper's definition
    if(gen MATCHES "AREAD\\(AS" OR ndsl GREATER 1)
      message(FATAL_ERROR "${c}: parameter array reads or constant +: selects are left at run time")
    endif()
  endif()
  # Unchanged NBAs of sole-writer registers are left out (Sim::nbaKeep): q, c, w and e's two.
  if(c STREQUAL "-no-cycle examples/nbaskip.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    string(REGEX MATCHALL "S\\.nbaKeep\\(" keep "${gen}")
    list(LENGTH keep nkeep)
    if(NOT nkeep EQUAL 5)
      message(FATAL_ERROR "${c}: ${nkeep} NBAs checked by nbaKeep (expected 5: q, c, w and e's two)")
    endif()
  endif()
  # Unchanged constant part-select NBAs are left out too (Sim::nbaKeepPart):
  # p's four, h's two halves and g; not o (overlapping parts on one path).
  if(c STREQUAL "-no-cycle examples/nbaskippart.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    string(REGEX MATCHALL "S\\.nbaKeepPart\\(" keep "${gen}")
    list(LENGTH keep nkeep)
    if(NOT nkeep EQUAL 7)
      message(FATAL_ERROR "${c}: ${nkeep} NBAs checked by nbaKeepPart (expected 7: p's four, h's two and g)")
    endif()
  endif()
  # A large clocked block splits into pieces (codegen.hpp splitSeq) and its
  # straight runs of NBAs move to helpers that take the NBA list (outlineRuns).
  if(c STREQUAL "-no-cycle examples/bigseq.sv")
    file(GLOB srcs ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${srcs})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    if(NOT gen MATCHES "s_[0-9]+: seq[0-9a-f_op]+\\(nb\\);")
      message(FATAL_ERROR "${c}: the clocked block was not split or outlined")
    endif()
  endif()
  # DPI-C imports are called from simv itself (codegen.hpp dpiCall).
  if(c MATCHES "^tests/spec/35")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "cdpiSym\\(")
      message(FATAL_ERROR "${c}: the DPI-C import is not called from compiled code")
    endif()
  endif()
  # A cycle of comb blocks runs as one merged block, a function per member
  # (msim.cpp mergeCombCycles), and the clocked block stays in the cycle
  # domain: run-time index writes go through the kernel's list (DNB).
  if(c STREQUAL "examples/ringcycle.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "cyAT?[0-9]+(_[0-9]+)?\\(" OR NOT gen MATCHES "DNB->push_back")
      message(FATAL_ERROR "${c}: the comb cycle is not merged or the clocked block left the cycle domain")
    endif()
    if(gen MATCHES "static void seq[0-9]+\\(")
      message(FATAL_ERROR "${c}: the clocked block runs as a kernel process")
    endif()
  endif()
  # A testbench clock toggles through the direct one-bit edge (Sim::setOneBit).
  if(c STREQUAL "examples/onebitclk.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    file(GLOB parts ${OUT}/c${n}/part*.cpp)
    foreach(f ${parts})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    if(NOT gen MATCHES "S\\.setOneBit\\(")
      message(FATAL_ERROR "${c}: the one-bit clock write does not use setOneBit")
    endif()
  endif()
  # Instances of one module share one copy of its code (codegen.hpp
  # shareChunks, emitDomainFns).
  if(c STREQUAL "examples/shareinst.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "dsT[0-9]+\\(" OR NOT gen MATCHES "combPT[0-9]+_0\\(")
      message(FATAL_ERROR "${c}: the instances do not share their code")
    endif()
  endif()
  # ...and outside the cycle domain too: one comb and one clocked function
  # per module, called with each instance's distances (codegen.hpp shareEv;
  # with -cfiles the names carry a hash).
  if(c MATCHES "examples/shareev")
    file(GLOB srcs ${OUT}/c${n}/*.cpp)
    set(gen "")
    foreach(f ${srcs})
      file(READ ${f} t)
      string(APPEND gen "${t}")
    endforeach()
    if(NOT gen MATCHES "void comb[cv]?S[0-9a-f_]+\\(const void\\* x_" OR NOT gen MATCHES "void seqS[0-9a-f_]+\\(const void\\* x_")
      message(FATAL_ERROR "${c}: the instances' comb and clocked functions are not shared")
    endif()
  endif()
  # The tiles of a generate mesh (soc.row[r].col[c].t) share one copy of
  # their comb code (codegen.hpp instKey).
  if(c STREQUAL "examples/meshshare.sv")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "combPT[0-9]+_0\\(")
      message(FATAL_ERROR "${c}: the tiles of the mesh do not share their comb code")
    endif()
  endif()
  # Public registers and run-time array NBAs still run the cycle domain
  # in parallel groups (codegen.hpp GSt, gnbApply).
  if(c MATCHES "examples/parpub")
    file(READ ${OUT}/c${n}/design.cpp gen)
    if(NOT gen MATCHES "gnbApply\\(GS")
      message(FATAL_ERROR "${c}: the cycle domain does not run in parallel groups")
    endif()
  endif()
  math(EXPR n "${n} + 1")
endforeach()
# Power-aware simulation (msim -upf, IEEE 1801-2024): simv runs the same
# power intent from msim's snapshot (upf_rt.inc). Domains switched off and
# on, isolation, corruption, retention of flops and latches, isolation cells
# by their functional model (HDL ports on supply nets), replayed initial
# blocks, a process whose domain powers down in the middle of its body, and
# the low-power coverage report.
foreach(t gating retlatch isomodel replay restart)
  math(EXPR mine "${n} % ${SHARDS}")
  if(NOT mine EQUAL SHARD)
    math(EXPR n "${n} + 1")
    continue()
  endif()
  math(EXPR ran "${ran} + 1")
  set(files ${SRC}/tests/upf/${t}.sv -upf ${SRC}/tests/upf/${t}.upf)
  execute_process(COMMAND ${MSIM} ${files} OUTPUT_VARIABLE want RESULT_VARIABLE r1)
  execute_process(COMMAND ${MSIM} -compile -O1 -o ${OUT}/upf_${t} ${files}
                  OUTPUT_VARIABLE got RESULT_VARIABLE r2 ERROR_VARIABLE err)
  if(NOT r1 EQUAL 0 OR NOT r2 EQUAL 0)
    message(FATAL_ERROR "upf ${t}: exit ${r1} (interpreter) / ${r2} (-compile)\n${err}")
  endif()
  if(err MATCHES "using the interpreter")
    message(FATAL_ERROR "upf ${t}: -compile fell back to the interpreter\n${err}")
  endif()
  if(NOT want STREQUAL got)
    message(FATAL_ERROR "upf ${t}: -compile output differs\n--- interpreter\n${want}--- compiled\n${got}")
  endif()
  math(EXPR n "${n} + 1")
endforeach()
math(EXPR mine "${n} % ${SHARDS}")
if(mine EQUAL SHARD)
  execute_process(COMMAND ${MSIM} -compile -O1 -o ${OUT}/upf_lpcov ${SRC}/tests/upf/retlatch.sv -upf ${SRC}/tests/upf/lpcov.upf
                          -upf_cov ${OUT}/lpcov.cov
                  RESULT_VARIABLE rc ERROR_VARIABLE err)
  file(READ ${SRC}/tests/upf/lpcov.cov want)
  file(READ ${OUT}/lpcov.cov got)
  if(NOT rc EQUAL 0 OR NOT want STREQUAL got)
    message(FATAL_ERROR "upf lpcov: -compile coverage differs: ${rc}\n${err}--- got\n${got}--- want\n${want}")
  endif()
  math(EXPR ran "${ran} + 1")
endif()
# $fatal: the same exit status and output from the compiled simv.
math(EXPR n "${n} + 1")
math(EXPR mine "${n} % ${SHARDS}")
if(mine EQUAL SHARD)
  execute_process(COMMAND ${MSIM} -threads 1 ${SRC}/examples/fatalexit.sv OUTPUT_VARIABLE want RESULT_VARIABLE r1 ERROR_VARIABLE e1)
  execute_process(COMMAND ${MSIM} -compile -O1 -o ${OUT}/fatalexit ${SRC}/examples/fatalexit.sv
                  OUTPUT_VARIABLE got RESULT_VARIABLE r2 ERROR_VARIABLE err)
  if(err MATCHES "using the interpreter")
    message(FATAL_ERROR "fatalexit: -compile fell back to the interpreter\n${err}")
  endif()
  if(NOT r1 EQUAL 1 OR NOT r2 EQUAL 1 OR NOT want STREQUAL got)
    message(FATAL_ERROR "fatalexit: exit ${r1} / ${r2} (want 1)\n--- interpreter\n${want}--- compiled\n${got}")
  endif()
  math(EXPR ran "${ran} + 1")
endif()
# -x-assign 0 -x-initial 0: no X left, the counter counts, and -compile
# stays on its 2-state path (MSIM_WHY4 names nothing).
math(EXPR n "${n} + 1")
math(EXPR mine "${n} % ${SHARDS}")
if(mine EQUAL SHARD)
  execute_process(COMMAND ${MSIM} -x-assign 0 -x-initial 0 ${SRC}/examples/xassign.sv OUTPUT_VARIABLE got RESULT_VARIABLE r1)
  if(NOT r1 EQUAL 0 OR got MATCHES "=x" OR NOT got MATCHES "cnt=04 dc=00 w=00 a=00 r=1 c=3 y=05 wide=0 eqx=0")
    message(FATAL_ERROR "xassign: X left or wrong values\n${got}")
  endif()
  execute_process(COMMAND ${MSIM} ${SRC}/examples/xassign.sv OUTPUT_VARIABLE got RESULT_VARIABLE r1)
  if(NOT got MATCHES "cnt=xx dc=xx w=xx a=xx r=1 c=7 y=63 wide=x eqx=1")
    message(FATAL_ERROR "xassign: 4-state run changed\n${got}")
  endif()
  execute_process(COMMAND ${MSIM} -compile -O1 -o ${OUT}/xassign -x-assign 0 -x-initial 0 ${SRC}/examples/xassign.sv
                  RESULT_VARIABLE r2 ERROR_VARIABLE err)
  execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHY4=3 ${OUT}/xassign/simv OUTPUT_VARIABLE got2 ERROR_VARIABLE why)
  if(NOT r2 EQUAL 0 OR err MATCHES "using the interpreter" OR why MATCHES "4-state")
    message(FATAL_ERROR "xassign: -compile left its 2-state path\n${err}${why}")
  endif()
  math(EXPR ran "${ran} + 1")
endif()
# -2state-only: an unknown input from the testbench reads as 0 in the
# compiled domain, which stays on its 2-state path (no x check of S.sigs).
math(EXPR n "${n} + 1")
math(EXPR mine "${n} % ${SHARDS}")
if(mine EQUAL SHARD)
  execute_process(COMMAND ${MSIM} -compile -O1 -2state-only -o ${OUT}/twox ${SRC}/examples/twox.sv
                  RESULT_VARIABLE r2 ERROR_VARIABLE err)
  execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_WHY4=3 ${OUT}/twox/simv OUTPUT_VARIABLE got ERROR_VARIABLE why)
  if(NOT r2 EQUAL 0 OR err MATCHES "using the interpreter" OR why MATCHES "4-state" OR NOT got MATCHES "acc=50")
    message(FATAL_ERROR "twox: -2state-only left its 2-state path or read X as other than 0\n${got}${err}${why}")
  endif()
  execute_process(COMMAND ${MSIM} ${SRC}/examples/twox.sv OUTPUT_VARIABLE got)
  if(NOT got MATCHES "acc=x")
    message(FATAL_ERROR "twox: the 4-state run changed\n${got}")
  endif()
  file(REMOVE_RECURSE ${OUT}/twox)
  math(EXPR ran "${ran} + 1")
endif()
message(STATUS "${ran} of ${n} designs match (shard ${SHARD} of ${SHARDS})")
