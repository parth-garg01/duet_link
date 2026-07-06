# Developer diagnostic tools. Not part of the shipped product.

# Measures every host stage of the pipeline with the real encoder on the
# machine it runs on. See docs/latency.md for how to read its output.
add_executable(latency_probe latency_probe.cpp)
target_link_libraries(latency_probe PRIVATE ipd_capture ipd_encoder ipd_transport ipd_common)
ipd_set_target_warnings(latency_probe)
