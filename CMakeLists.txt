cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS components)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Stack gate (tools/stack_gate.py, review-3 M1): every object also writes its frame sizes (.su) and its call graph
# with them (.ci). Neither changes the generated code.
idf_build_set_property(COMPILE_OPTIONS "-fstack-usage;-fcallgraph-info=su" APPEND)
project(SilbapRemoteStick)
