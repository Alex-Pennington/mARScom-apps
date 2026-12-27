Service tables for the core's tests, in the format of greybeard-ale
`docs/services.md`. `amateur.json` is an exact copy of greybeard-ale's public
`plans/services/amateur.json`. `tests/check_amateur_fixture.cmake` names the source
commit and checks the copy against its SHA-256 (ctest `test_amateur_fixture`).
`mars.json` has the MARS table's structure with made-up values only:
the real MARS values are restricted and never enter a repo. Tests copy these
files into a temporary directory and pass it as `--services-dir`.

`mars.json` carries the two optional identity columns, `messages.originator_prefix`
("MARS STATION") and `messages.channel_designator` ("MMM"), the words of the public
traffic samples. `amateur.json` carries neither, so it is the table that loads
without them (docs/api.md, compose_form, "Where the identity defaults come from").
`mars.json` names `"module": "mars"` in `messages`; `amateur.json` has no
`messages.module`, so it is the table from before the column.
