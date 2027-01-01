Use the minisim tools to check the design, and your terminal to edit files.
In /work/rtl there is a design and in /work/tb its testbench (top module tb). Lint the design with mlint_check and fix every error
it reports. Then run the testbench with msim_run with coverage on, and if it
fails, use mdebug_query on the waveform to find the assignment that gave the
failing signal its value, fix it and run again. Stop when msim_run reports
status pass and mlint_check reports no errors. Reply with the changes you made
(file and line) and the final coverage numbers from mcov_report.
