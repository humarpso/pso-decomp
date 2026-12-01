# Writes UMD_DATA.BIN: "<disc id with dash>|<16 hex digits>|0001|G", e.g.
# ULUS-99999|0000000000000001|0001|G
# Usage: cmake -DID=ULUS99999 -DOUT=path -P umd_data.cmake
string(SUBSTRING "${ID}" 0 4 prefix)
string(SUBSTRING "${ID}" 4 -1 number)
file(WRITE "${OUT}" "${prefix}-${number}|0000000000000001|0001|G")
