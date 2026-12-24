# The guide's pages made into C++ (src/guide.h): PNA_GUIDE_DIR/*.page, and the
# STE cards PNA_GUIDE_DIR/ste/*.page, of which there may be none. A card is
# current when its first line is the mark of the English file of its name
# (Contracts v1/guide.md). CMakeLists.txt includes this file, and
# test_guide_language runs it on made-up cards:
#   cmake -DPNA_GUIDE_DIR=D -DPNA_PAGES_CPP=F -DPNA_GUIDE_H=H -P guide_pages.cmake
cmake_minimum_required(VERSION 3.16)

set(_pna_en_body "")
file(GLOB _pna_files ${PNA_GUIDE_DIR}/*.page)
list(SORT _pna_files)
foreach(_f ${_pna_files})
  file(READ ${_f} _t)
  get_filename_component(_n ${_f} NAME_WE)
  string(APPEND _pna_en_body "        {\"${_n}\", R\"PNAPAGE(${_t})PNAPAGE\"},\n")
endforeach()

set(_pna_ste_body "")
file(GLOB _pna_files ${PNA_GUIDE_DIR}/ste/*.page)
list(SORT _pna_files)
foreach(_f ${_pna_files})
  file(READ ${_f} _t)
  get_filename_component(_n ${_f} NAME_WE)
  set(_current false)
  if(EXISTS ${PNA_GUIDE_DIR}/${_n}.page)
    file(SHA256 ${PNA_GUIDE_DIR}/${_n}.page _sha)
    string(FIND "${_t}" "\n" _eol)
    string(SUBSTRING "${_t}" 0 ${_eol} _mark)
    if(_mark STREQUAL "; EN_SHA256 ${_sha}")
      set(_current true)
    endif()
  endif()
  string(APPEND _pna_ste_body "        {\"${_n}\", R\"PNAPAGE(${_t})PNAPAGE\", ${_current}},\n")
endforeach()

file(WRITE ${PNA_PAGES_CPP}.new "// Made by CMake from guide/*.page and guide/ste/*.page. Don't edit.
#include \"${PNA_GUIDE_H}\"
namespace pna {
namespace guide {
const std::vector<std::pair<std::string, std::string>>& builtin_texts() {
    static const std::vector<std::pair<std::string, std::string>> t = {
${_pna_en_body}    };
    return t;
}
const std::vector<SteCard>& builtin_ste() {
    static const std::vector<SteCard> t = {
${_pna_ste_body}    };
    return t;
}
}  // namespace guide
}  // namespace pna
")
configure_file(${PNA_PAGES_CPP}.new ${PNA_PAGES_CPP} COPYONLY)
