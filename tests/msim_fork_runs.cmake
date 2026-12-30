# msim -fork-runs FILE (src/annexd.inc): the run goes once to its first
# $save, then forks one run per line of FILE; each goes on from that state
# in its own directory with its own plusargs and seed. A forked run must
# print what a whole run with the same plusargs prints.
#   cmake -DMSIM=<msim> -DSRC=<source dir> -DOUT=<dir> -P msim_fork_runs.cmake
file(REMOVE_RECURSE ${OUT})
file(MAKE_DIRECTORY ${OUT})
file(COPY ${SRC}/tests/restore/forkruns.sv DESTINATION ${OUT})
file(WRITE ${OUT}/runs.txt "r1 +TEST=a +N=3\nr2 +TEST=b +N=7 -seed 5   # a new seed\nr3 +TEST=bad\n\nr4 -seed 5 +TEST=b +N=7\n")

function(expect text re)
  if(NOT text MATCHES "${re}")
    message(FATAL_ERROR "no match for '${re}' in\n${text}")
  endif()
endfunction()
function(line file var)   # the "test ..." line of a run's log
  file(STRINGS ${file} l REGEX "^test ")
  set(${var} "${l}" PARENT_SCOPE)
endfunction()

# The whole run with run r1's plusargs, for comparison.
execute_process(COMMAND ${MSIM} ${OUT}/forkruns.sv +TEST=a +N=3 WORKING_DIRECTORY ${OUT} OUTPUT_VARIABLE whole RESULT_VARIABLE rc)
expect("${whole}" "test a cnt=102 boot=42 r=[0-9]+ at 1025\n")
string(REGEX MATCH "test [^\n]*" whole "${whole}")

foreach(jobs 4 1)
  file(REMOVE_RECURSE ${OUT}/r1 ${OUT}/r2 ${OUT}/r3 ${OUT}/r4)
  execute_process(COMMAND ${MSIM} forkruns.sv -fork-runs runs.txt -fork-jobs ${jobs} -vcd w.vcd +TEST=shared
                  WORKING_DIRECTORY ${OUT} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc EQUAL 1)   # run r3 ends in $fatal
    message(FATAL_ERROR "-fork-runs exited ${rc}: ${err}\n${out}")
  endif()
  # The shared start ran once; one line per run, in file order.
  expect("${out}" "^boot done at 995\nmsim: run r1: passed \\(exit status 0\\)\nmsim: run r2: passed \\(exit status 0\\)\nmsim: run r3: failed \\(exit status 1\\)\nmsim: run r4: passed \\(exit status 0\\)\nmsim: 4 runs forked at time 995\n$")
  line(${OUT}/r1/msim.log l1)
  if(NOT l1 STREQUAL whole)
    message(FATAL_ERROR "run r1 printed '${l1}', the whole run '${whole}'")
  endif()
  # The same seed gives the same values; the run's own plusargs win over the shared ones.
  line(${OUT}/r2/msim.log l2)
  line(${OUT}/r4/msim.log l4)
  expect("${l2}" "^test b cnt=106 boot=42 r=[0-9]+ at 1065$")
  if(NOT l2 STREQUAL l4)
    message(FATAL_ERROR "runs r2 and r4 have seed 5 but printed '${l2}' and '${l4}'")
  endif()
  file(READ ${OUT}/r3/msim.log l3)
  expect("${l3}" "bad test")
  # Each run has its own waveform, from the fork time.
  file(READ ${OUT}/r1/w.vcd vcd)
  expect("${vcd}" "\\$enddefinitions \\$end\n#995\n\\$dumpvars\n")
  expect("${vcd}" "\n#1025\n")
endforeach()

# No $save: nothing is forked, and msim says so.
file(WRITE ${OUT}/nosave.sv "module top; initial $display(\"hi\"); endmodule\n")
execute_process(COMMAND ${MSIM} nosave.sv -fork-runs runs.txt WORKING_DIRECTORY ${OUT} RESULT_VARIABLE rc
                OUTPUT_VARIABLE out ERROR_VARIABLE err)
expect("${out}" "^hi\n$")
expect("${err}" "no runs were forked")
