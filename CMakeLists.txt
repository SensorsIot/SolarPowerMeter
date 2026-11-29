cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(SolarPowerMeter)

# Enable NetBIOS node-status replies so scanners can resolve a name from an IP.
idf_component_get_property(lwip_lib lwip COMPONENT_LIB)
target_compile_definitions(${lwip_lib} PRIVATE LWIP_NETBIOS_RESPOND_NAME_QUERY=1)
