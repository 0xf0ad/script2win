# Turns a file into a C++ source file holding its bytes:
#   cmake -DINPUT=file -DOUTPUT=out.cpp -DNAME=symbol -P embed.cmake
# defines `const unsigned char NAME[]` (with a NUL after the data) and
# `const size_t NAME_size`.
file(READ "${INPUT}" hex HEX)
string(LENGTH "${hex}" digits)
math(EXPR size "${digits} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
file(WRITE "${OUTPUT}.tmp"
    "/* Generated from ${INPUT} by embed.cmake; do not edit. */\n"
    "#include <stddef.h>\n"
    "extern const unsigned char ${NAME}[];\n"
    "extern const size_t ${NAME}_size;\n"
    "const unsigned char ${NAME}[] = {${bytes}0};\n"
    "const size_t ${NAME}_size = ${size};\n")
file(RENAME "${OUTPUT}.tmp" "${OUTPUT}")
