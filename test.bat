cmake --build build --config Release
build\test_x64\Release\test_x64.exe test_x64/hello_world_64.exe 0x1330 > test/hello_world.exe.txt
python test/compare_trace.py test/hello_world.exe.txt test/hello_world.exe02.txt
@REM build\test_x64\Release\test_x64.exe test_x64/hello_world_64.vmp.exe 0x17506d >test/hello_world.vmp.exe.txt