add_library(inputnext_input STATIC
    gestures/motion.cpp
    gestures/pair_motion.cpp
    gestures/path.cpp
    gestures/rotation_gap.cpp
    gestures/routes.cpp
    gestures/types.cpp
    gyro_tracker.cpp
    latest_value.cpp
    pointer_gestures.cpp
    pointer_tracker.cpp
    program.cpp
    program_builder.cpp
    program_execution.cpp
    touch_resolver.cpp
)
target_include_directories(inputnext_input
    PUBLIC "${PROJECT_SOURCE_DIR}/include"
    PRIVATE "${PROJECT_SOURCE_DIR}/src"
)
inputnext_configure_target(inputnext_input)
