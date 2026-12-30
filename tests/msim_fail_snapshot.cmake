# Failure snapshots (src/minisim.cpp snap::, docs/CHECKPOINT.md): the run
# keeps snapshots of itself; when it fails, the newest one runs again to
# the failure with a waveform and a log. A C model asks for a snapshot
# (msim_snapshot_now), knows the replay (msim_in_replay) and fails the run
# (msim_fail). Interpreted, then compiled (simv).
#   cmake -DMSIM=<msim> -DSRC=<source dir> -DOUT=<dir> -P msim_fail_snapshot.cmake
file(REMOVE_RECURSE ${OUT})
file(MAKE_DIRECTORY ${OUT})
file(COPY ${SRC}/tests/restore/failsnap.sv ${SRC}/tests/restore/failsnap.c DESTINATION ${OUT})

function(expect text re)
  if(NOT text MATCHES "${re}")
    message(FATAL_ERROR "no match for '${re}' in\n${text}")
  endif()
endfunction()
function(sim seconds want_rc)   # MSIM_SNAPSHOT_SECONDS, the exit status, then msim's arguments
  file(GLOB old ${OUT}/msim_fail_*)
  if(old)
    file(REMOVE ${old})
  endif()
  execute_process(COMMAND ${CMAKE_COMMAND} -E env MSIM_SNAPSHOT_SECONDS=${seconds} ${MSIM} ${ARGN}
                  WORKING_DIRECTORY ${OUT} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc EQUAL want_rc)
    message(FATAL_ERROR "msim ${ARGN} exited ${rc}, not ${want_rc}:\n${out}\n${err}")
  endif()
  set(out "${out}" PARENT_SCOPE)
  set(err "${err}" PARENT_SCOPE)
endfunction()

foreach(mode interp compile)
  if(mode STREQUAL compile)
    set(extra -compile -o ${OUT}/cbuild)
  else()
    set(extra)
  endif()
  # The model fails the run at cnt 300 (time 3005); the snapshot it asked
  # for at cnt 200 (time 2005) is taken at the end of that time slot.
  sim(1000 1 failsnap.sv failsnap.c ${extra})
  expect("${err}" "msim: failure at time 3005: model mismatch at cnt 300\n")
  expect("${err}" "msim: failed at time 3005: replayed from time 2005 into msim_fail_3005.vcd and msim_fail_3005.log\n")
  if(out MATCHES "replay reached")
    message(FATAL_ERROR "${mode}: the run itself says it is the replay:\n${out}")
  endif()
  file(READ ${OUT}/msim_fail_3005.log log)
  expect("${log}" "replay from the snapshot at time 2005 to the failure at time 3005\n")
  expect("${log}" "model: replay reached cnt 300\n")
  expect("${log}" "failure at time 3005: model mismatch at cnt 300")
  file(READ ${OUT}/msim_fail_3005.vcd vcd)
  expect("${vcd}" "\\$enddefinitions \\$end\n#2005\n\\$dumpvars\n")
  expect("${vcd}" "\n#3005\n")

  # $fatal, with snapshots by time: the newest one before the failure replays.
  sim(0.000001 1 failsnap.sv failsnap.c +fatal ${extra})
  expect("${err}" "msim: failed at time 3005: replayed from time [0-9]+ into msim_fail_3005.vcd")
  file(READ ${OUT}/msim_fail_3005.log log)
  expect("${log}" "cnt reached 300")

  # A run that passes keeps nothing.
  sim(0.000001 0 failsnap.sv failsnap.c +pass ${extra})
  file(GLOB left ${OUT}/msim_fail_*)
  if(left OR err MATCHES "replay")
    message(FATAL_ERROR "${mode}: a passing run left ${left}\n${err}")
  endif()
endforeach()
