# The Python tools carry their own VERSION string; it must be the release
# number in CMakeLists.txt project(VERSION), so a release bump is not
# missed in one of them (docs/RELEASING.md).
file(GLOB tools ${SRC}/tools/*.py)
set(bad "")
foreach(t ${tools})
  file(STRINGS ${t} lines REGEX "^VERSION = \"")
  foreach(l ${lines})
    string(REGEX REPLACE "^VERSION = \"([^\"]*)\".*" "\\1" v "${l}")
    if(NOT v STREQUAL VER)
      string(APPEND bad "  ${t}: ${v}\n")
    endif()
  endforeach()
endforeach()
if(bad)
  message(FATAL_ERROR "tools whose VERSION is not ${VER} (CMakeLists.txt project VERSION):\n${bad}")
endif()
