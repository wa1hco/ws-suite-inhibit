onnxruntime.dll    ONNX Runtime 1.31.1, win-x64, from
                   https://github.com/microsoft/onnxruntime/releases (LICENSE:
                   MIT). Loaded by DeepCW (lib/cw/deepcw/deepcw_session.cpp)
                   from the folder of the program when CW starts.

msvcp140.dll       The Microsoft Visual C++ runtime that onnxruntime.dll
msvcp140_1.dll     imports, 14.44.35211.0 x64, from the Visual Studio 2022
vcruntime140.dll   redistributable folder VC\Redist\MSVC\14.44.35112\x64\
vcruntime140_1.dll Microsoft.VC143.CRT (redistributable under the Visual
                   Studio license terms). onnxruntime.dll was built with
                   toolset 14.44 (the linker version in its PE header) and
                   needs this runtime or a newer one. With an older
                   msvcp140.dll in System32 it ended the program as CW
                   started (DJ7YP, 2026-11-24); next to it these are taken
                   first. Replace them with the runtime of the new toolset
                   whenever onnxruntime.dll is updated.
