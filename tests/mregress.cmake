# mregress self-test: run tests/regress/smoke.list on msim. Five runs pass and
# one (wrong_expect) must fail and one is a known gap (xfail), then -rerun repeats only that one.
#   cmake -DPY=<python3> -DMSIM=<msim> -DSRC=<source dir> -DOUT=<dir> -P mregress.cmake
set(MR ${PY} ${SRC}/tools/mregress.py)
file(REMOVE_RECURSE ${OUT})
execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT} -seed 7 -j 2
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1)
  message(FATAL_ERROR "mregress exited ${rc}, expected 1\n${out}${err}")
endif()
if(NOT out MATCHES "5 passed, 1 failed, 0 skipped, 1 known gaps")
  message(FATAL_ERROR "unexpected summary:\n${out}")
endif()
if(NOT out MATCHES "FAIL  wrong_expect  seed=7")
  message(FATAL_ERROR "wrong_expect did not fail:\n${out}")
endif()
foreach(f results.json junit.xml report.html runs/adder_seeds_s9/sim.log runs/adder_seeds_s9/cmd.sh)
  if(NOT EXISTS ${OUT}/${f})
    message(FATAL_ERROR "missing ${OUT}/${f}")
  endif()
endforeach()
file(READ ${OUT}/junit.xml junit)
if(NOT junit MATCHES "failures=\"1\"")
  message(FATAL_ERROR "junit.xml does not record one failure:\n${junit}")
endif()
execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT} -rerun
                RESULT_VARIABLE rc OUTPUT_VARIABLE out)
if(NOT out MATCHES "FAIL  wrong_expect" OR out MATCHES "adder_seeds")
  message(FATAL_ERROR "-rerun should repeat only wrong_expect:\n${out}")
endif()
if(NOT out MATCHES "5 passed, 1 failed")
  message(FATAL_ERROR "-rerun lost the earlier passes:\n${out}")
endif()

# Spec mode: //! xfail: (known gap), an xfail that passes (xpass, an error),
# //! exit: <status>, and the per-chapter table.
execute_process(COMMAND ${MR} -spec ${SRC}/tests/regress/spec -exe ${MSIM} -o ${OUT}/spec -q -md ${OUT}/spec/chapters.md
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT out MATCHES "2 passed, 1 failed, 0 skipped, 1 known gaps")
  message(FATAL_ERROR "spec mode: rc=${rc}\n${out}${err}")
endif()
if(NOT out MATCHES "\\| 2 \\| 1 \\| 1 \\| 0 \\| 2-xpass \\(xfail passes\\) \\| 50% \\|")
  message(FATAL_ERROR "spec mode chapter table:\n${out}")
endif()
if(NOT EXISTS ${OUT}/spec/chapters.md)
  message(FATAL_ERROR "missing chapters.md")
endif()

# mbug reads results.json: the failure becomes one issue (dry run, no server).
execute_process(COMMAND ${PY} ${SRC}/tools/mbug.py regress ${OUT}/results.json -project you/repo -dry-run
                        -o ${OUT}/bugs.json
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0 OR NOT out MATCHES "create .*\\[mregress\\] no line matches @pass=this text is never printed")
  message(FATAL_ERROR "mbug dry run: rc=${rc}\n${out}${err}")
endif()
file(READ ${OUT}/bugs.json bugs)
if(NOT bugs MATCHES "-filter '\\^wrong_expect\\$' -seed 7 -seeds 1")
  message(FATAL_ERROR "mbug repro command:\n${bugs}")
endif()

# Farm dispatch through a stand-in launcher: runs go through job.sh, a lost job is submitted again,
# a job that never runs fails with a farm: reason, and the verdicts match the local run.
execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT}/farm -seed 7 -farm-cpus 2 -farm-retries 1
                        -farm "cmd:${PY} ${SRC}/tests/regress/fakefarm.py ${OUT}/farmlog {name} {cpus} {job}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT out MATCHES "4 passed, 2 failed, 0 skipped, 1 known gaps")
  message(FATAL_ERROR "farm run: rc=${rc}\n${out}${err}")
endif()
if(NOT out MATCHES "FAIL  wrong_expect  seed=7" OR NOT out MATCHES "FAIL  unique_case  seed=7 [^\n]*farm: the job did not run \\(submit exit 1, fakefarm: host unreachable\\), 2 attempts")
  message(FATAL_ERROR "farm run: wrong failures\n${out}")
endif()
file(READ ${OUT}/farmlog/submitted sub)
string(REGEX MATCHALL "adder_w8_s7 cpus=2" twice "${sub}")
list(LENGTH twice n)
if(NOT n EQUAL 2)
  message(FATAL_ERROR "the lost job was submitted ${n} time(s), expected 2\n${sub}")
endif()
file(READ ${OUT}/farm/runs/adder_w8_s7/cmd.sh cmd)
if(NOT cmd MATCHES "-threads 2" OR NOT EXISTS ${OUT}/farm/runs/adder_w8_s7/job.rc)
  message(FATAL_ERROR "farm run: -farm-cpus did not reach msim, or no job.rc\n${cmd}")
endif()
# The submit commands of the real schedulers (-farm-dry runs nothing).
foreach(kind lsf slurm sge ssh)
  set(spec ${kind})
  if(kind STREQUAL "ssh")
    set(spec "ssh:hostA,hostB*2")
  endif()
  execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT}/dry -seed 7 -filter adder_w8
                          -farm ${spec} -farm-cpus 4 "-farm-opts=-q regress" -farm-dry
                  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "-farm ${kind} -farm-dry: rc=${rc}\n${out}${err}")
  endif()
  set(dry_${kind} "${out}")
endforeach()
if(NOT dry_lsf MATCHES "^bsub -K -J mregress_[0-9]+_adder_w8_s7 -n 4 -R \"span\\[hosts=1\\]\" -o /dev/null -e /dev/null -q regress sh [^\n]*/runs/adder_w8_s7/job\\.sh\n$")
  message(FATAL_ERROR "lsf submit command:\n${dry_lsf}")
endif()
if(NOT dry_slurm MATCHES "^srun --quiet -J mregress_[0-9]+_adder_w8_s7 -n 1 -c 4 -q regress sh ")
  message(FATAL_ERROR "slurm submit command:\n${dry_slurm}")
endif()
if(NOT dry_sge MATCHES "^qsub -sync y -b y -N mregress_[0-9]+_adder_w8_s7 -pe smp 4 -o /dev/null -e /dev/null -q regress sh ")
  message(FATAL_ERROR "sge submit command:\n${dry_sge}")
endif()
if(NOT dry_ssh MATCHES "^ssh -o BatchMode=yes -q regress HOST sh ")
  message(FATAL_ERROR "ssh submit command:\n${dry_ssh}")
endif()
execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT}/dry -farm pbs RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 2 OR NOT err MATCHES "-farm is lsf, slurm, sge")
  message(FATAL_ERROR "-farm pbs: rc=${rc}\n${out}${err}")
endif()

# Synthetic child-process verdicts, independent of any libuvm setup.
execute_process(COMMAND ${PY} ${SRC}/tests/regress/check_verdicts.py
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "mregress verdict controls: rc=${rc}\n${out}${err}")
endif()

# -runs FILE: only the listed runs (a ranked list from mcov rank -o or
# mplan rank -keep): run paths keep their seed, "NAME SEED" sets one, a bare
# name gets the usual seeds. It fails closed: a line naming no test, or a
# file that selects nothing, is a usage error (2) with nothing run.
file(WRITE ${OUT}/runs.txt "${OUT}/old/runs/unique_case_s5/cov.json\nadder_w8 11\n# a comment\nwrong_expect\n")
file(WRITE ${OUT}/runs_bad.txt "adder_w8 11\nnosuch\n")
file(WRITE ${OUT}/runs_empty.txt "# nothing kept\n")
foreach(f bad empty)
  execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT}/runs_${f} -runs ${OUT}/runs_${f}.txt
                  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc EQUAL 2 OR EXISTS ${OUT}/runs_${f} OR NOT err MATCHES "name no test in the list: nosuch|selects no run")
    message(FATAL_ERROR "-runs ${f} selection: rc=${rc}\n${out}${err}")
  endif()
endforeach()
# A full -cov regression, then a selection into the same directory: the full
# record is kept as results.full.json, results.json records the selection, and
# cov.json merges only the selected runs, not the run directories left over.
execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT}/runs -cov -seed 3 -q
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
execute_process(COMMAND ${MR} ${SRC}/tests/regress/smoke.list -exe ${MSIM} -o ${OUT}/runs -cov -runs ${OUT}/runs.txt -seed 3
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
file(READ ${OUT}/runs/results.json res)
file(READ ${OUT}/runs/results.full.json full)
file(READ ${OUT}/runs/cov.json cov)
string(JSON nexp GET "${res}" selection expected)
string(JSON nfull LENGTH "${full}" runs)
string(JSON ncov LENGTH "${cov}" tests)
string(JSON nres LENGTH "${res}" runs)
set(ran "")
math(EXPR last "${nres} - 1")
foreach(i RANGE ${last})
  string(JSON t GET "${res}" runs ${i} test)
  string(JSON sd GET "${res}" runs ${i} seed)
  list(APPEND ran "${t}_s${sd}")
endforeach()
if(NOT rc EQUAL 1 OR NOT ran STREQUAL "adder_w8_s11;unique_case_s5;wrong_expect_s3" OR NOT nexp EQUAL 3
   OR NOT nfull EQUAL 7 OR NOT ncov EQUAL 3 OR NOT out MATCHES "2 passed, 1 failed"
   OR NOT out MATCHES "a selection of 3 run\\(s\\) from [^\n]*, not a full regression")
  message(FATAL_ERROR "-runs: rc=${rc} ran=${ran} expected=${nexp} full=${nfull} cov=${ncov}\n${out}${err}")
endif()
# -cov with runs that write no database: an old merged cov.json in the same
# directory is removed, results.json says the coverage is incomplete or
# failed with the runs that wrote none, and the exit status is not 0.
file(WRITE ${OUT}/nocov.list "%common -sv\ngood: ${SRC}/examples/cli/adder.sv ${SRC}/examples/cli/adder_tb.sv -top adder_tb\nbad: ${SRC}/examples/cli/no_such_file.sv\n")
foreach(f all part)
  file(MAKE_DIRECTORY ${OUT}/nocov_${f}/cov_html)
  file(WRITE ${OUT}/nocov_${f}/cov.json "{\"stale\": true}")
  file(WRITE ${OUT}/nocov_${f}/cov.json.cnt "stale")
endforeach()
execute_process(COMMAND ${MR} ${OUT}/nocov.list -exe ${MSIM} -o ${OUT}/nocov_all -cov -seed 1 -filter bad -q
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
file(READ ${OUT}/nocov_all/results.json res)
string(JSON st GET "${res}" coverage status)
if(NOT rc EQUAL 1 OR NOT st STREQUAL "failed" OR EXISTS ${OUT}/nocov_all/cov.json OR EXISTS ${OUT}/nocov_all/cov.json.cnt
   OR EXISTS ${OUT}/nocov_all/cov_html OR NOT err MATCHES "coverage failed: 0 of 1 run\\(s\\) wrote a database; missing: bad seed 1")
  message(FATAL_ERROR "-cov, no database: rc=${rc} status=${st}\n${out}${err}")
endif()
execute_process(COMMAND ${MR} ${OUT}/nocov.list -exe ${MSIM} -o ${OUT}/nocov_part -cov -seed 1 -q
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
file(READ ${OUT}/nocov_part/results.json res)
file(READ ${OUT}/nocov_part/cov.json cov)
string(JSON st GET "${res}" coverage status)
string(JSON miss GET "${res}" coverage missing 0)
string(JSON ncov LENGTH "${cov}" tests)
if(NOT rc EQUAL 1 OR NOT st STREQUAL "incomplete" OR NOT miss STREQUAL "bad seed 1" OR NOT ncov EQUAL 1
   OR EXISTS ${OUT}/nocov_part/cov.json.cnt OR NOT err MATCHES "coverage incomplete: 1 of 2 run")
  message(FATAL_ERROR "-cov, one database missing: rc=${rc} status=${st} missing=${miss} merged=${ncov}\n${out}${err}")
endif()
# %fork: the tests and seeds of one design run their shared start once
# (msim -fork-runs, to the testbench's $save) and fork a run each; a define
# makes its own group; verdicts, logs and coverage are per run.
execute_process(COMMAND ${MR} ${SRC}/tests/regress/fork.list -exe ${MSIM} -o ${OUT}/fork -seed 5 -seeds 2 -cov -q
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
file(GLOB groups RELATIVE ${OUT}/fork/fork ${OUT}/fork/fork/*)
list(SORT groups)
file(READ ${OUT}/fork/runs/one_s6/sim.log log)
file(READ ${OUT}/fork/results.json res)
string(JSON st GET "${res}" coverage status)
string(JSON grp GET "${res}" runs 0 fork)
if(NOT rc EQUAL 1 OR NOT out MATCHES "6 passed, 2 failed" OR NOT groups STREQUAL "alone_s5;one_s5" OR NOT st STREQUAL "complete"
   OR NOT log MATCHES "reset done acc=1000\n[^\n]*forked at time 1000\nn=1 acc=1001" OR NOT grp MATCHES "^fork/")
  message(FATAL_ERROR "%fork: rc=${rc} groups=${groups} coverage=${st} fork=${grp}\n${out}${err}\n${log}")
endif()
# A %fork group whose testbench never reaches a $save fails every run with
# the reason, and leaves no coverage file where the shared start ran.
file(WRITE ${OUT}/nosave.list "%fork\na: ${SRC}/examples/cli/init.sv +A\nb: ${SRC}/examples/cli/init.sv +B\n")
execute_process(COMMAND ${MR} ${OUT}/nosave.list -exe ${MSIM} -o ${OUT}/nosave -seed 1 -cov
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT out MATCHES "0 passed, 2 failed" OR NOT out MATCHES "ended before a \\$save or \\$incsave"
   OR EXISTS ${SRC}/examples/cli/cov.json)
  message(FATAL_ERROR "%fork without a $save: rc=${rc}\n${out}${err}")
endif()
# Two tests whose run directories would be one (a/b and a_b) are refused.
file(WRITE ${OUT}/clash.list "a/b: ${SRC}/examples/cli/init.sv\na_b: ${SRC}/examples/cli/init.sv\n")
execute_process(COMMAND ${MR} ${OUT}/clash.list -exe ${MSIM} -o ${OUT}/clash
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 2 OR NOT err MATCHES "tests a/b and a_b would share the run directory a_b")
  message(FATAL_ERROR "run directory clash: rc=${rc}\n${out}${err}")
endif()
# -compile builds one simv per design: tests that differ only in run-time
# plusargs share it (and still see their own plusargs), a define makes its own.
find_program(CXX_FOR_MSIM NAMES c++ g++ clang++)
if(CXX_FOR_MSIM)
  execute_process(COMMAND ${MR} ${SRC}/tests/regress/share.list -exe ${MSIM} -o ${OUT}/share -compile -seed 7 -seeds 2 -j 2
                  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc EQUAL 0 OR NOT out MATCHES "6 passed, 0 failed")
    message(FATAL_ERROR "-compile share: rc=${rc}\n${out}${err}")
  endif()
  file(GLOB builds RELATIVE ${OUT}/share/build ${OUT}/share/build/*)
  list(SORT builds)
  if(NOT builds STREQUAL "big;one")
    message(FATAL_ERROR "-compile share: build directories are '${builds}', expected 'big;one'")
  endif()
  file(READ ${OUT}/share/runs/two_s8/cmd.sh cmd)
  if(NOT cmd MATCHES "/share/build/one'? " OR NOT cmd MATCHES "-compile")
    message(FATAL_ERROR "-compile share: two does not use one's build\n${cmd}")
  endif()
  foreach(t one two big)
    file(READ ${OUT}/share/runs/${t}_s7/sim.log log)
    if(log MATCHES "using the interpreter")
      message(FATAL_ERROR "-compile share: ${t} did not run compiled\n${log}")
    endif()
  endforeach()
endif()
