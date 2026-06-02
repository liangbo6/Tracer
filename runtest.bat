cmake --build build --config Release
build\test_x64\Release\test_x64.exe test/hello_world_64.exe 0x1330 --output test/hello_world.exe.txt
python test/compare_trace.py test/hello_world.exe.txt test/hello_world.exe_ok.txt

build\test_x64\Release\test_x64.exe test\xmm.exe  0x1125 --output test\xmm.txt > test\xmm_output.txt
python test/check_xmm_output.py

@REM build\test_x64\Release\test_x64.exe test/hello_world_64.vmp.exe 0x17506d --output test/hello_world.vmp.exe.txt