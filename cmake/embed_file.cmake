# 把二进制文件转成 C 字节数组头文件：cmake -DINPUT=<dll> -DOUTPUT=<header> -P embed_file.cmake
file(READ "${INPUT}" hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
file(WRITE "${OUTPUT}"
  "#pragma once\nstatic const unsigned char kEmbeddedHelperDll[] = {${bytes}};\nstatic const unsigned int kEmbeddedHelperDllSize = sizeof(kEmbeddedHelperDll);\n")
