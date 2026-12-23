# tests/fixtures/services/amateur.json is a byte-for-byte copy of the shipped
# amateur table. This compares it with the shipped file's SHA-256, offline.
# To take a newer table, copy the file and change the commit and digest here
# together.
#   repo:   https://github.com/Alex-Pennington/greybeard-ale-public
#   path:   plans/services/amateur.json
#   commit: 76d5c2b940365713f88582571730d332f2f2e8e6
set(shipped d87086ea05538a967c0593c9e0273401db6ebf348d278bf36be2ef433e32ca6f)

file(SHA256 "${FIXTURE}" actual)
if(NOT actual STREQUAL shipped)
  message(FATAL_ERROR "${FIXTURE} is not the shipped amateur table\n"
    "expected SHA-256 ${shipped}\n  actual SHA-256 ${actual}\n"
    "Its source and how to update it are in tests/check_amateur_fixture.cmake.")
endif()
