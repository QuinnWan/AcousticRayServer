# CMake generated Testfile for 
# Source directory: /Users/qiuxin/学习/AcousticRayServer
# Build directory: /Users/qiuxin/学习/AcousticRayServer/build
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test(OceanNativeTests "/Users/qiuxin/学习/AcousticRayServer/build/OceanNativeTests")
set_tests_properties(OceanNativeTests PROPERTIES  TIMEOUT "60" _BACKTRACE_TRIPLES "/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;94;add_test;/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;0;")
add_test(ModelTests "/Users/qiuxin/学习/AcousticRayServer/build/ModelTests")
set_tests_properties(ModelTests PROPERTIES  TIMEOUT "60" _BACKTRACE_TRIPLES "/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;97;add_test;/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;0;")
add_test(AcousticHttpTests "/Users/qiuxin/学习/AcousticRayServer/build/AcousticHttpTests")
set_tests_properties(AcousticHttpTests PROPERTIES  TIMEOUT "60" _BACKTRACE_TRIPLES "/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;100;add_test;/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;0;")
add_test(SimulationTests "/Users/qiuxin/学习/AcousticRayServer/build/SimulationTests")
set_tests_properties(SimulationTests PROPERTIES  TIMEOUT "60" _BACKTRACE_TRIPLES "/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;103;add_test;/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;0;")
add_test(SimulationResumeTests "/Users/qiuxin/miniforge3/bin/python3.14" "/Users/qiuxin/学习/AcousticRayServer/tests/test_simulation_resume.py" "/Users/qiuxin/学习/AcousticRayServer/build/SimulationRunner" "/Users/qiuxin/学习/AcousticRayServer/scenarios/first_phase.json")
set_tests_properties(SimulationResumeTests PROPERTIES  TIMEOUT "60" _BACKTRACE_TRIPLES "/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;104;add_test;/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;0;")
add_test(SimulationHttpTests "/Users/qiuxin/miniforge3/bin/python3.14" "/Users/qiuxin/学习/AcousticRayServer/tests/test_simulation_http.py" "/Users/qiuxin/学习/AcousticRayServer/build/AcousticRayServer" "/Users/qiuxin/学习/AcousticRayServer/build/SimulationRunner" "/Users/qiuxin/学习/AcousticRayServer/scenarios/first_phase.json")
set_tests_properties(SimulationHttpTests PROPERTIES  TIMEOUT "60" _BACKTRACE_TRIPLES "/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;109;add_test;/Users/qiuxin/学习/AcousticRayServer/CMakeLists.txt;0;")
