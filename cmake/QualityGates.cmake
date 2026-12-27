include_guard(GLOBAL)

find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
  set(MOSAIC_PYTHON_EXE "${Python3_EXECUTABLE}")

  add_custom_target(mosaic_quality_gates
    COMMAND "${MOSAIC_PYTHON_EXE}" -B scripts/verify.py --checks-only --compact
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Running Mosaic quality gate checks"
    VERBATIM
  )
endif()
