# Run sil_run twice per scenario in deterministic mode and require identical bytes.
# Invoked by ctest: cmake -DSIL_RUN=... -DSCENARIO_DIR=... -DWORKDIR=... -P determinism.cmake
foreach(name IN ITEMS nominal sensor_stuck bus_off frame_loss clock_drift latency_spike setpoint_unreachable)
  foreach(run IN ITEMS a b)
    set(out "${WORKDIR}/${name}_${run}")
    file(REMOVE_RECURSE "${out}")
    execute_process(
      COMMAND "${SIL_RUN}" --scenario "${SCENARIO_DIR}/${name}.ini" --mode deterministic
              --duration 12 --out "${out}"
      RESULT_VARIABLE rc ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
      message(FATAL_ERROR "sil_run failed for ${name}: ${err}")
    endif()
  endforeach()
  foreach(file IN ITEMS candump.log run.json)
    file(SHA256 "${WORKDIR}/${name}_a/${name}.${file}" ha)
    file(SHA256 "${WORKDIR}/${name}_b/${name}.${file}" hb)
    file(SIZE "${WORKDIR}/${name}_a/${name}.${file}" size)
    if(size EQUAL 0)
      message(FATAL_ERROR "${name}.${file} is empty")
    endif()
    if(NOT ha STREQUAL hb)
      message(FATAL_ERROR "${name}.${file} differs between two deterministic runs")
    endif()
  endforeach()
  message(STATUS "${name}: identical (${ha})")
endforeach()
