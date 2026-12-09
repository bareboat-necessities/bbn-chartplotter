# Writes a header holding each vertical datum grid's text as a byte array.
# Inputs: INPUTS (a ;-separated list of .vgrid files) and OUTPUT.
set(arrays "")
set(views "")
set(index 0)
foreach(input IN LISTS INPUTS)
    file(READ "${input}" bytes HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${bytes}")
    string(APPEND arrays "inline constexpr char datumGrid${index}[] = {${bytes}};\n")
    string(APPEND views "    std::string_view(datumGrid${index}, sizeof(datumGrid${index})),\n")
    math(EXPR index "${index} + 1")
endforeach()
file(WRITE "${OUTPUT}"
    "#pragma once\n#include <array>\n#include <string_view>\nnamespace chart {\n${arrays}"
    "inline constexpr std::array<std::string_view, ${index}> embeddedDatumGrids{\n${views}};\n}\n")
