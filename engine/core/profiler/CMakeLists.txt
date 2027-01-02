# The CPU profiler: scoped zones per thread (profiler.h); profiler.cpp holds
# each thread's buffer and zone stack (fiber-local on MinGW, see there).
# live_switches.cpp: the debug switches, set by their variables and changeable live.
add_library(gws_profiler STATIC profiler.cpp live_switches.cpp)

target_include_directories(gws_profiler
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)
target_link_libraries(gws_profiler PUBLIC spdlog::spdlog)
target_compile_features(gws_profiler PUBLIC cxx_std_20)

# The trace recorder (trace.h): the raw timeline of the last N frames -- every
# thread's zones, the GPU's, counters, logged warnings -- written as Chrome
# trace JSON for ui.perfetto.dev.
add_library(gws_trace STATIC trace.cpp memtrack.cpp gpumem.cpp capture.cpp sampler.cpp memwatch.cpp watch.cpp)
target_include_directories(gws_trace PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(gws_trace PUBLIC gws_profiler spdlog::spdlog)
target_link_libraries(gws_trace PRIVATE gws_compression)   # captures sent to another computer (watch.h)
target_compile_features(gws_trace PUBLIC cxx_std_20)
if(WIN32)
    target_link_libraries(gws_trace PUBLIC psapi)   # the process's memory (GetProcessMemoryInfo), its modules (the sampler)
    target_link_libraries(gws_trace PUBLIC ws2_32)  # watch.h
    target_link_libraries(gws_trace PUBLIC winmm)   # the sampler's 1 ms timer (timeBeginPeriod)
endif()

# The global operator new / delete, replaced to count every C++ allocation
# (memtrack.h). An OBJECT library, linked into each executable that wants it:
# from a static library the replacement would only win if nothing else defined
# operator new first.
add_library(gws_memhook OBJECT memhook.cpp)
target_link_libraries(gws_memhook PUBLIC gws_trace)
