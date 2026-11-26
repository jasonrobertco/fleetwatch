file(REMOVE_RECURSE "${WORKDIR}")
execute_process(
  COMMAND "${SIL_RUN}" --scenario "${SCENARIO}" --mode realtime --duration 1 --out "${WORKDIR}"
  RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "realtime sil_run failed: ${err}")
endif()
file(READ "${WORKDIR}/nominal.run.json" json)
if(NOT json MATCHES "\"mode\": \"realtime\"")
  message(FATAL_ERROR "run.json does not record realtime mode")
endif()
file(STRINGS "${WORKDIR}/nominal.candump.log" lines)
list(LENGTH lines n)
# 1 s at 1 kHz plant + ECU frames is about 2000 frames; allow generous slack for a loaded CI box.
if(n LESS 1000)
  message(FATAL_ERROR "realtime log has only ${n} lines")
endif()
message(STATUS "realtime smoke: ${n} frames")
