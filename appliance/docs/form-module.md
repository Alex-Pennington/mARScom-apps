# The form part of a service message module

This is the interface of the form part of a service module (roadmap 2.8, issue #43). `sdk/pna_form.h` is the C header.
This page gives the rest: where each present rule goes, the JSON of each op, the loader, the checks and the work plan.
The design is `docs/service-modules.md` in the index repo. Section 9 lists where this page differs from it.

File and line numbers are those of `origin/main` da672a4 (Apps), 3993257 (Network). Paths are under `appliance/` unless a
repo is named.

**Words.** The *program* is `appliance-core`. The *kit* is the ACP code that the program and our modules both compile in:
`acp126`, `acp127`, `acp201`, `compose`, `msg_form`, `received`, the layout half of `codress`, and MD5. The *port* is the
new class through which the program asks for all form work of one service. It has two kinds: *in process* (the ACP rules,
in the kit) and *loaded* (a module, through `call()`).

## 1. The decisions

1. **The boundary is at the draft and the message, not at the rule.** A module does the complete `compose::check`, the
   complete build and the complete read. Thus almost each virtual of `msgform::Rules` stays a C++ virtual inside the
   module and never crosses the interface.
2. **Seven ops:** `describe`, `form`, `check`, `write`, `read`, `answer`, `codress`. `form` is new. `split` is not in
   this version (section 9, items 1 and 2).
3. **A module is a pure function.** The time, the serial numbers and the station book entries are in the input.
4. **The MARS rules are a static library.** `mars/form.so` and `ars/form.so` each compile them in. The program does not.
5. **`mars` is the default module.** It serves a table with no `messages.module` and each caller with no service in hand.
   The install puts `mars` and `ars` on each station.
6. **The cipher part has one published-key declaration in `module.json`.** The program holds no published key.
7. **The program never uses another form in place of a named module to compose or to send.**

## 2. Where each rule goes

"Inside" means: the virtual stays in the kit's C++ and is called only by kit code, which runs in the module. The column
"Replaced by" names the op in which that code runs. The null module (ACP) runs the same kit code in the program.

### 2.1 `acp127::ReadRules` and `acp127::WriteRules`

| Virtual | Declared | Production call sites | Replaced by |
|---|---|---|---|
| `routing_indicator` | acp127.h:140 | acp127.cpp:62, 73, 355, 363 (write); 732, 740 (parse); 129 (`valid_ri`, tests only); compose.cpp:1039, 1066; msg_form.cpp `Rules::read`; modules/mars/read.cpp:151, 161 | Inside: `check`, `write`, `read` |
| `call_sign` | acp127.h:144 | acp126.cpp:28, 69, 72 (write), 251 (`parse`, tests only); compose.cpp:1039; msg_form.cpp `Rules::read` | Inside: `check`, `write`, `read` |
| `line3` | acp127.h:149 | acp127.cpp:743 | Inside: `read` with `as` `acp127` |
| `closing_line` | acp127.h:158 | acp127.cpp:850; msg_form.cpp `Rules::read` | Inside: `read` |
| `text_as_written` | acp127.h:165 | acp127.cpp:451, 821; acp126.cpp:122, 147; msg_form.cpp `Rules::read` | Inside: `write`, `read` |
| `pages` | acp127.h:168 | acp127.cpp:601, 758; acp126.cpp:162; codress.cpp:328; compose.cpp `Rules::codress_pages`; msg_form.cpp `Rules::read` | Inside: `write`, `read`, `codress`. codress.cpp:328 is the cut into sections: it stays in the program, for the null module only (section 3.7) |
| `bare_heading` | acp127.h:172 | acp127.cpp:337, 709; msg_form.cpp `Rules::read` | Inside: `write`, `read` |
| `chat_needs_time` | acp127.h:175 | acp201.cpp:174, through acp127.cpp:212 | Stays in the program: chat is read before its service is known. `acp201::parse` gets a parameter, and each caller passes `true`, the value of today (section 4) |
| `marking_words` | acp127.h:178 | msg_form.cpp:380; modules/mars/read.cpp:107, 430, through acp127.cpp:144 | Inside: `read`. mars/read.cpp calls its own rules in place of the free function |
| `markings` | acp127.h:187 | acp127.cpp:134, 328; compose.cpp:191; acp126.cpp:278 (`parse`, tests only) | Inside: `form`, `check`, `write` |
| `line1_end` | acp127.h:191 | acp127.cpp:347 | Inside: `write` |
| `repeats_routing` | acp127.h:194 | acp127.cpp:357 | Inside: `write` |
| `mixes_designators` | acp127.h:198 | acp127.cpp:421 | Inside: `write` |
| `write_line3` | acp127.h:201 | acp127.cpp:367 | Inside: `write` |
| `service_line3` | acp127.h:209 | api_server.cpp:218; compose.cpp:1640 | `write`, key `line3` of the message. compose.cpp:1640 is inside |

### 2.2 `acp126::WriteRules`

| Virtual | Declared | Production call sites | Replaced by |
|---|---|---|---|
| `opens_transmission` | acp126.h:76 | acp126.cpp:55, 59 | Inside: `write` |
| `line1` | acp126.h:80 | acp126.cpp:57 | Inside: `write` |
| `one_serial_for_all_calls` | acp126.h:88 | acp126.cpp:76, 167; compose.cpp:1694 | Inside: `check`, `write` |
| | | api_server.cpp:304; api_ops.cpp.in:376, 384 | `describe`, key `one_nr`. The net call-up needs it before there is a message, to see if the stations fit on the call line |
| `may_omit_marking` | acp126.h:91 | acp126.cpp:117, 163 | Inside: `write` |
| `joins_address` | acp126.h:94 | acp126.cpp:26 | Inside: `write` |

### 2.3 `msgform::Rules`

| Virtual | Declared | Production call sites | Replaced by |
|---|---|---|---|
| `read` | msg_form.h:60 | received.cpp:76. Its callers with a service: api_inbox.cpp:407, 1054, 1274, 1389; api_server.cpp:925; core.cpp.in:906. With none: section 4 | `read` |
| `procedure` | msg_form.h:62 | received.cpp:23, 82. Callers: api_inbox.cpp:1296, 1395; api_server.cpp:937, 3146 | `read`, key `procedure` |
| `key_indicator` | msg_form.h:68 | codress.cpp:166. Callers: api_inbox.cpp:402, 403, 1231, 1948, 1978, 1983; api_server.cpp:916, 917, 3246; core.cpp.in:438; received.cpp:80; Network forwarding.inc:94, 257 | `read`, key `codress` |
| | | msg_form.cpp `Rules::read` | Inside: `read` |
| `indicator_in_text` | msg_form.h:71 | codress.cpp:322, 367, 412 | Inside: `codress`. For the null module, in the program |
| `digest` | msg_form.h:73 | digest.cpp:23. Callers: api_inbox.cpp:1989; api_server.cpp:922, 923 | `read`, key `digest` |
| | | digest.cpp:12 (`written`, tests only) | Goes: the tests use the rules |
| `digest_of` | msg_form.h:78 | digest.cpp:10 (`compute`, tests only); modules/mars/digest.cpp | Inside: `check`, `write`, `read`, `codress`. `compute` goes |
| `repeat_request` | msg_form.h:84 | api_server.cpp:992 | `answer`, type `repeat` |
| `published_cipher` | msg_form.h:95 | service_cipher.cpp:11 | `module.json`, key `published_key` (section 5) |
| `refusal` | msg_form.h:97 | api_server.cpp:69, 217, 298, 354; api_inbox.cpp:1116; api_ops.cpp.in:374; bbs.cpp.in:780; compose.cpp:1264, 1269, 1274, 1280, 1364, 1420 | Stays in the program: the loader's reason (section 6.4). No module says it |
| `signs` | msg_form.h:102 | api_server.cpp:731 | `describe`, key `signs` |
| `cp_chat` | msg_form.h:105 | api_server.cpp:357 | `answer`, type `chat` |
| | | core.cpp.in:817, 884 | `answer`, types `chat_ack` and `chat_nack` |
| `receipt` | msg_form.h:107 | api_inbox.cpp:1135 | `answer`, type `receipt` |
| `describe` | msg_form.h:110 | compose.cpp:990 | `describe` |
| `envelope` | msg_form.h:112 | compose.cpp:298 | Inside: `form`, `check` |
| `wrap_field` | msg_form.h:119 | compose.cpp:365; modules/mars/compose.cpp | Inside: `form`, `check` |
| `message_procedure` | msg_form.h:121 | compose.cpp:1551 | Inside: `check` |
| `characters_hint` | msg_form.h:124 | compose.cpp:1217 | Inside: `check` |
| `build_hint` | msg_form.h:125 | compose.cpp:1730 | Inside: `check` |
| `check_channel` | msg_form.h:129 | compose.cpp:1546 | Inside: `check` |
| `check_stations` | msg_form.h:131 | compose.cpp:1124 | Inside: `check` |
| `check_heading` | msg_form.h:138 | compose.cpp:1533 | Inside: `check` |
| `write` | msg_form.h:148 | compose.cpp:1666 | Inside: `check`, `write` |
| `codress_line5` | msg_form.h:156 | codress.cpp:375 | Inside: `codress`, action `put` |
| `codress_pages` | msg_form.h:163 | codress.cpp:372 | Inside: `codress`, action `put` |
| `seal` | msg_form.h:167 | compose.cpp:1719, 1722 | Inside: `check`, `write` |
| | | codress.cpp:382 | Inside: `codress`, action `put` |
| | | digest.cpp:31 (`append`, tests only) | Goes: the tests use the rules |

`~ReadRules` (acp127.h:138) is a destructor and has no place in the interface.

### 2.4 The functions that call the rules

These functions keep their names and their `const Service*`. They become the front of the port, so most callers do not
change.

| Function of today | Production callers | In the program afterwards |
|---|---|---|
| `compose::form` | api_server.cpp:557; api_inbox.cpp:1422; `builtin_advice` | `form` |
| `compose::check(d, ctx)` | api_server.cpp:614, 621, 853 | `check` |
| `compose::check(d, ctx, serials)` | api_server.cpp:723 | `write` with a draft |
| `service_has_procedure`, `service_has_template`, `service_template_procedures`, `service_template_usual` | api_server.cpp:482, 530, 539, 562, 3371; api_inbox.cpp:1421 | The kept answer of `describe` |
| `acp127::build`, `acp127::build_sections` with rules | api_server.cpp:73, 80, 233, 248 | `write` with an `acp127` message. The error text of `build` for more than one section stays in the program |
| `acp126::build_sections` with rules | api_server.cpp:300, 315; api_ops.cpp.in:380, 395 | `write` with an `acp126` message |
| `acp127::parse` with rules | api_server.cpp:1010 | `read` with `as` `acp127` |
| `received::parse`, `procedure`, `format_of`; `digest::check`; `codress::is_codress`, `indicator_of` | sections 2.3 and 4 | `read`. The program keeps the last 64 answers, by module and message bytes, because the inbox asks four of these for one row |
| `received::same_message`, `join`, `text_of` | api_server.cpp:3261, 3272 | Stay in the program: they work on what `read` gave |
| `codress::encipher_sections` | api_server.cpp:781; api_inbox.cpp:1284 | `codress` `take`, the cipher, `codress` `put` (section 3.7) |
| `codress::encipher` | cipher_check.cpp:168; Network forwarding.inc:99 | As above |
| `codress::decipher` | core.cpp.in:464; cipher_check.cpp:169 | `codress` `read`, the cipher, `codress` `clear` |
| `acp201::build` | api_server.cpp:363; api_inbox.cpp:1137; Network forwarding.inc:346 | `answer` for a service with a module. In the program for the null module |
| `acp201::build` | compose.cpp:1705 | Inside: `check`, `write` |
| `acp201::build_cp_reply` | core.cpp.in:827, 895 | `answer` |
| `acp201::parse`, `parse_cp_reply`, `looks_like_chat` | core.cpp.in, bbs.cpp.in:803, api_inbox.cpp:1402, api_server.cpp:885, 887; Network dispatch.inc:230, forwarding.inc:298, receipt.inc:3 | Stay in the program (section 9, item 2) |
| `station::sign`, `check_signature` | api_server.cpp:739, 742, 964 | Stay in the program: no module gets a signing key |
| `filemsg::find` | api_server.cpp:3250 | Stays in the program: a file is text in a message, not a form |
| `advice_json`, `builtin_advice` | api_server.cpp:860 | Stay in the program, on `describe` and `form` |

## 3. The ops

### 3.1 Rules for all ops

- **Input and output** are one JSON object each. Unknown keys are ignored on both sides. A missing optional key has the
  default given here. A missing required key is `FAILED`.
- **`bytes`** (keys that end in `_b64`): base64, RFC 4648 section 4, with padding, no line breaks.
- **`wire`**: a string that can come from the air or from the operator. It is a JSON string when each byte is 0x20 to 0x7E,
  tab, CR or LF. If not, it is the object `{"b64": "..."}`. Received traffic can hold bytes that are not UTF-8, and
  nothing may be lost. Each string below is `wire` unless its row says `id`.
- **`id`**: A-Z, a-z, 0-9, `_`, `-`, `.`, 1 to 64 characters.
- **`time`**: seconds since 1970, UTC. It is never 0. The program puts in its clock where the caller gave none.
- **`address`**: `{"ri": wire, "plain": wire}`. Each can be empty.
- **`dtg`**: `{"day","hour","minute","month","year"}` as numbers and `"zone"` as one letter. `year` 0 means not given.
- **The program checks each answer:** the JSON parses, the types are those below, and the size is in the limits. An
  answer that fails is `FAILED`, "the module `NAME` gave an answer that breaks the interface: WHAT".

| Result | Meaning for the program |
|---|---|
| `OK` | Use the answer |
| `SHORT` | Call again one time with the size asked for. A second `SHORT`, or a size over `PNA_FORM_MAX_JSON`, is `FAILED` |
| `NONE` | The module does not do this. Not a fault. From a required op it is `FAILED` |
| `REFUSED` | The input breaks the form. `err` goes to the operator without change. Not a fault |
| `FAILED` | A fault of the module. Section 7 |

The examples below were made by hand from the source, with a script for the base64 and the digests. No program has run
them. Branch 2 (section 8) makes each one a test case, and corrects the example if the program of today gives another
answer.

The first call gives 64 KiB of room, or twice the input if that is more.

**The context**, `ctx`, is in `form`, `check` and `write`:

| Key | Type | What |
|---|---|---|
| `station` | wire | The station's call in this service |
| `originator_prefix` | wire | `messages.originator_prefix`, `""` for none |
| `channel_designator` | wire | `messages.channel_designator`, `""` for none |
| `now` | time | The time of the message |
| `codress_keys` | array of `{"indicator": wire, "net": wire}` | The keys that can send now. Never a key itself |

### 3.2 `describe`

Input: `{}`. The program asks one time, at load, and keeps the answer.

| Output key | Type | What |
|---|---|---|
| `signs` | bool | A composed message takes the station's signature line |
| `one_nr` | bool | One ACP 126 `NR` serves each called station |
| `procedures` | array | In the order shown: `id` (id), `title`, `summary` (wire), `available` (bool), `why_not` (wire), `enciphered` (bool) |
| `templates` | array | In the order shown: `id` (id), `title`, `summary` (wire), `procedure` (id, the usual one), `prec` (Z, O, P or R), `procedures` (array of id) |

Three procedure ids have a fixed meaning in the program: `ACP201_CHAT` (one chat line, never signed), `PLAIN` (the
operator's text alone, never signed), `ACP127_CODRESS` (the program enciphers it). `ACP126_PLAINDRESS`, `ACP126_SIMPLE`
and `ACP127_PLAINDRESS` are the ids that the requests `send_acp126`, `net_callup` and `send_acp127` use. A module
that has none of them gets none of those requests: the program refuses with the text of `format_refusal`.

**Example.** Cut to one procedure and one template.

```json
{}
```

```json
{"signs": true, "one_nr": true, "procedures": [{"id": "16L_P2P_SIMPLE", "title": "16L station to station, simple",
 "summary": "As 16L short, with no precedence prosign at all. Use it only when your instructions ask for it.",
 "available": true, "why_not": "", "enciphered": false}], "templates": [{"id": "FREE_FORM", "title": "Free text",
 "summary": "Plain text with no set format: a net check-in, a note to another operator, or a chat line.",
 "procedure": "16L_P2P_FULL", "prec": "R", "procedures": ["16L_P2P_FULL", "16L_P2P_SIMPLE", "ACP201_CHAT"]}]}
```

### 3.3 `form`

| Input key | Type | What |
|---|---|---|
| `template` | wire | A template id |
| `procedure` | wire | A procedure id, or `""` for the usual one |
| `ctx` | object | Section 3.1 |

| Output key | Type | What |
|---|---|---|
| `procedure` | id | The procedure used |
| `fields` | array | Envelope first, then content. Each has the keys below |

A field: `key` (id), `part` (`envelope` or `content`), `label`, `kind`, `required` (bool), `def`, `hint`, `example`
(wire), `choices` (array of wire). `kind` is one of the names in `compose.h`, `struct Field`. `def` has its `$` names
filled in from `ctx`.

`REFUSED`: an unknown template or procedure, a pair that does not go together, or codress with no key. `err` has the text
of today, for example `There is no template called "X".`

**Example.** Cut to two of its fields.

```json
{"template": "FREE_FORM", "procedure": "16L_P2P_SIMPLE", "ctx": {"station": "QQRAA1", "originator_prefix": "",
 "channel_designator": "", "now": 1795348800, "codress_keys": []}}
```

```json
{"procedure": "16L_P2P_SIMPLE", "fields": [{"key": "originator", "part": "envelope", "label":
 "Your call sign (after DE)", "kind": "call", "required": true, "def": "QQRAA1", "hint":
 "Your own call sign. Your serial numbers count from it.", "example": "AAR4XX", "choices": []}, {"key": "text",
 "part": "content", "label": "Text", "kind": "lines", "required": true, "def": "", "hint":
 "What you want to send. A chat line takes one line only.", "example": "QRU U,A", "choices": []}]}
```

### 3.4 `check`

| Input key | Type | What |
|---|---|---|
| `template`, `procedure` | wire | As in `form` |
| `values` | object of key to wire | The operator's fields. A key that is absent takes its default. A key that is empty is empty |
| `ctx` | object | Section 3.1 |
| `has_book` | bool | The station has a station book. Default false |
| `book` | object of name to entry | The answers of the station book so far. Default `{}` |

An entry is `null` (the book does not have the name) or `{"name", "kind", "ri": wire, "calls", "unknown": array of wire}`.
`kind` is `station` or `collective`.

**The station book.** The interface has no call back into the program. With `has_book`, a module that needs a name that is
not in `book` answers `OK` with only `{"lookup": [names]}`. The program looks the names up, adds them to `book` and calls
again. More than 4 rounds, or a name asked for two times, is `FAILED`. The kit does this with a `Context::lookup` that
notes the names that it does not have. No op but `check` and `write` can answer `lookup`.

| Output key | Type | What |
|---|---|---|
| `ready` | bool | No error: the message is there |
| `issues` | array | `field` (id or `""`), `level` (`error`, `warning`, `tip`), `text`, `fix`, `example` (wire) |
| `procedure` | id or `""` | The procedure used |
| `prec` | string | Z, O, P or R |
| `to_station` | wire | What the operator wrote, or the first station called |
| `to_targets` | array of wire | The calls that it goes to over the air. `ALL` is the broadcast address |
| `message_b64` | bytes | The complete message, the first section if there are more |
| `sections_b64` | array of bytes | Each transmission, when there is more than one. If not, `[]` |
| `serial_numbers`, `channel_numbers` | number | How many of each counter the message takes, 1 to 999 |
| `codress_key` | wire | The key indicator, for `ACP127_CODRESS`. If not, `""` |
| `channel_counter`, `serial_counter` | wire | The counters, `""` for none |
| `serial_wrap` | number | The highest number of `serial_counter` |

When `ready` is false, only `ready`, `issues` and `procedure` are sure to be there. `check` builds with each serial
number set to 1.

**What the program checks in the answer.** Each `to_targets` entry must be a call from a `book` entry that the program
gave, or a word in the operator's values or in the defaults of `form`, without regard to case. `ALL` needs the word `NET`
or `ALL` there. Thus the module cannot send a message to a station that the operator did not name. A counter must be
`acp127.channel.` and 3 letters, or start with `acp127.station.`, `acp126.nr.` or the module's name and a point.
`serial_wrap` is 1 to 999999. If one of these is wrong, the answer is `FAILED`.

**Example.** The first round asks for a name.

```json
{"template": "FREE_FORM", "procedure": "16L_P2P_SIMPLE", "values": {"routing": "QQRBB2", "text": "TEST MESSAGE"},
 "ctx": {"station": "QQRAA1", "originator_prefix": "", "channel_designator": "", "now": 1795348800, "codress_keys":
 []}, "has_book": true, "book": {}}
```

```json
{"lookup": ["QQRBB2"]}
```

The second round has the answer: the book does not have the name.

```json
{"template": "FREE_FORM", "procedure": "16L_P2P_SIMPLE", "values": {"routing": "QQRBB2", "text": "TEST MESSAGE"},
 "ctx": {"station": "QQRAA1", "originator_prefix": "", "channel_designator": "", "now": 1795348800, "codress_keys":
 []}, "has_book": true, "book": {"QQRBB2": null}}
```

```json
{"ready": true, "issues": [], "procedure": "16L_P2P_SIMPLE", "prec": "R", "to_station": "QQRBB2", "to_targets":
 ["QQRBB2"], "message_b64":
 "VlpDWkMNDQpRUVJCQjIgREUgUVFSQUExICMwMDAxIDMyNjEyMDANDQpCVA0NClVOQ0xBUw0NClRFU1QgTUVTU0FHRQ0NCkJUDQ0KW0RJR0VTVDoyQjNDRTY5NTQ4REExMThCRjYxN0JGREQzM0EwNjEwOF0NDQoKCgoKCgoKTk5OTg==",
 "sections_b64": [], "serial_numbers": 1, "channel_numbers": 1, "codress_key": "", "channel_counter": "",
 "serial_counter": "acp127.station.QQRAA1", "serial_wrap": 9999}
```

`message_b64` is, with CR and LF shown as line ends:

```
VZCZC
QQRBB2 DE QQRAA1 #0001 3261200
BT
UNCLAS
TEST MESSAGE
BT
[DIGEST:2B3CE69548DA118BF617BFDD33A06108]
(7 more LF)
NNNN
```

### 3.5 `write`

It has two inputs. **With a draft:** the input of `check`, and `serials`. The output is that of `check`, with the same
code and the same bytes, but with the numbers given.

| `serials` key | Type | What |
|---|---|---|
| `channel_serial`, `station_serial`, `nr` | number | The numbers drawn. Default 1 |
| `more_serial`, `more_channel` | array of number | The further numbers, in order. Default `[]` |

**Example.** The same draft, with the number 42.

```json
{"template": "FREE_FORM", "procedure": "16L_P2P_SIMPLE", "values": {"routing": "QQRBB2", "text": "TEST MESSAGE"},
 "ctx": {"station": "QQRAA1", "originator_prefix": "", "channel_designator": "", "now": 1795348800, "codress_keys":
 []}, "has_book": true, "book": {"QQRBB2": null}, "serials": {"channel_serial": 1, "station_serial": 42, "nr": 42,
 "more_serial": [], "more_channel": []}}
```

```json
{"ready": true, "issues": [], "procedure": "16L_P2P_SIMPLE", "prec": "R", "to_station": "QQRBB2", "to_targets":
 ["QQRBB2"], "message_b64":
 "VlpDWkMNDQpRUVJCQjIgREUgUVFSQUExICMwMDQyIDMyNjEyMDANDQpCVA0NClVOQ0xBUw0NClRFU1QgTUVTU0FHRQ0NCkJUDQ0KW0RJR0VTVDoyQjNDRTY5NTQ4REExMThCRjYxN0JGREQzM0EwNjEwOF0NDQoKCgoKCgoKTk5OTg==",
 "sections_b64": [], "serial_numbers": 1, "channel_numbers": 1, "codress_key": "", "channel_counter": "",
 "serial_counter": "acp127.station.QQRAA1", "serial_wrap": 9999}
```

**With a message:** the input is `{"message": {...}}` and no `template`. The requests `send_acp127`, `send_acp126` and the
net call-up give the fields of a message, not a draft. The output is `{"parts_b64": [...]}`, one for each transmission
section, 1 or more. These parts have no digest line, as today. `REFUSED` gives the builder's error in `err`, without
change.

| Key of an `acp127` message | Type and default |
|---|---|
| `form` | `"acp127"` |
| `automatic` | bool, true |
| `channel`, `transmission_instructions`, `line10`, `correction` | wire, `""` |
| `channel_serial` | number, 1 |
| `prec` | string, `"R"` |
| `routing` | array of wire |
| `line3` | `"service"` or `"edition"`, default `"service"`. ACP rules write the edition's form for each |
| `originator_ri`, `station_serial` | wire |
| `filing` | `{"day","hour","minute","yday"}`, numbers |
| `security_line`, `limit_lines` | bool, true |
| `off_line` | bool, false |
| `dtg` | dtg |
| `from` | address |
| `to`, `info`, `xmt` | array of address, `[]` |
| `text` | wire |
| `marking` | wire, `"UNCLAS"` |
| `more_serials` | array of wire, `[]` |
| `more_channel_serials` | array of number, `[]` |

| Key of an `acp126` message | Type and default |
|---|---|
| `form` | `"acp126"` |
| `procedure` | `"simple"` or `"plaindress"`, default `"simple"` |
| `channel` | wire, `""` |
| `channel_serial`, `serial` | number, 1 |
| `calls` | array of wire |
| `station` | wire |
| `prec` | string, `"R"` |
| `dtg` | dtg |
| `from` | address, empty |
| `to` | array of address, `[]` |
| `unclas_line`, `limit_lines` | bool, true |
| `marking` | wire, `"UNCLAS"` |
| `text` | wire |
| `more_serials`, `more_channel_serials` | array of number, `[]` |

**Example.** A MARS message with the number 7.

```json
{"message": {"form": "acp126", "procedure": "simple", "channel": "", "calls": ["QQRBB2"], "station": "QQRAA1",
 "serial": 7, "prec": "R", "dtg": {"day": 22, "hour": 12, "minute": 0, "zone": "Z", "month": 11, "year": 2026},
 "text": "TEST MESSAGE"}}
```

```json
{"parts_b64":
 ["VlpDWkMNDQpRUVJCQjIgREUgUVFSQUExIE5SIDAwNw0NCkJUDQ0KVU5DTEFTDQ0KVEVTVCBNRVNTQUdFDQ0KQlQNDQoKCgoKCgoKTk5OTg=="]}
```

### 3.6 `read`

| Input key | Type | What |
|---|---|---|
| `message_b64` | bytes | One message, as received or as sent |
| `as` | string | `"any"` (default): each form of the service. `"acp127"`: only ACP 127, with its own fields, for the request `parse_acp127` |

`read` answers `OK` for each message, also for one that it does not know. The program asks for the digest and the key
indicator of messages that the reader cannot place (api_inbox.cpp:1948, 1989), and it uses the originator of a message
that broke off (core.cpp.in:908). A result code could not carry them.

| Output key | Type | What |
|---|---|---|
| `taken` | bool | The reader placed the message |
| `why` | wire | Why not, when `taken` is false. If not, `""` |
| `procedure` | id or `""` | The procedure that it was composed in. `""` when `taken` is false |
| `message` | object | The fields below. When `taken` is false: those read before the error |
| `digest` | `{"state", "value"}` | `state` is `absent`, `malformed`, `unverified`, `wrong` or `correct`. `value` (wire) is as sent |
| `codress` | `{"indicator": wire}` | The key indicator, `""` when the message is not codress |
| `acp127` | object | Only with `as` `acp127` and `taken`: the keys of an `acp127` message (section 3.5). `line3` says which form it had |

| Key of `message` | Type |
|---|---|
| `form` | `"acp127"`, `"acp127-folded"` or `"acp126"`. Another module's own id is permitted, and the program shows it |
| `channel`, `originator`, `serial`, `time_filed`, `security`, `zek_line`, `key_indicator`, `class_line`, `serial_again`, `digest`, `signature`, `correction` | wire, `""` when not there |
| `channel_serial` | number, 0 for none |
| `prec` | string, `""` for none |
| `routing`, `relay`, `text`, `warnings` | array of wire. `text` has one entry for each line |
| `zek`, `enciphered` | bool |
| `dtg` | dtg or `null` |
| `group_count` | number, -1 for none |
| `from` | address |
| `to`, `info`, `xmt` | array of address |
| `section`, `sections`, `part`, `parts` | number, 0 for none |

**Example.** The message of the last draft.

```json
{"message_b64":
 "VlpDWkMNDQpRUVJCQjIgREUgUVFSQUExICMwMDQyIDMyNjEyMDANDQpCVA0NClVOQ0xBUw0NClRFU1QgTUVTU0FHRQ0NCkJUDQ0KW0RJR0VTVDoyQjNDRTY5NTQ4REExMThCRjYxN0JGREQzM0EwNjEwOF0NDQoKCgoKCgoKTk5OTg==",
 "as": "any"}
```

```json
{"taken": true, "why": "", "procedure": "16L_P2P_SIMPLE", "message": {"form": "acp127-folded", "channel": "",
 "channel_serial": 0, "prec": "", "routing": ["QQRBB2"], "originator": "QQRAA1", "relay": [], "serial": "0042",
 "time_filed": "3261200", "security": "", "zek": false, "zek_line": "", "dtg": null, "key_indicator": "",
 "group_count": -1, "from": {"ri": "", "plain": ""}, "to": [], "info": [], "xmt": [], "class_line": "UNCLAS",
 "text": ["TEST MESSAGE"], "enciphered": false, "serial_again": "", "digest": "2B3CE69548DA118BF617BFDD33A06108",
 "signature": "", "correction": "", "section": 0, "sections": 0, "part": 0, "parts": 0, "warnings": []}, "digest":
 {"state": "correct", "value": "2B3CE69548DA118BF617BFDD33A06108"}, "codress": {"indicator": ""}}
```

### 3.7 `codress`

The module does the layout. The program does the cipher, the groups and the keys. Neither gets the other's part. The key
`action` selects one of four actions. They are in the order of a send, then of a reception.

| `action` | Input | Output |
|---|---|---|
| `take` | `message_b64`: the finished plaindress, signed | `dtg` (wire): what the cipher binds. `clear_b64`: what the cipher gets, lines joined with LF |
| `put` | `message_b64`: the same plaindress. `indicator` (wire). `lines` (array of wire): the cipher lines. `groups` (number): the groups in them | `message_b64`: the message to send, with its count and digest |
| `read` | `message_b64`: a received message | `indicator`, `dtg` (wire). `count` (number): from the group count line. `other` (number): counted groups that are not cipher. `lines` (array of wire): the cipher lines, with page lines and headings taken out. `problem`, `tail_problem` (wire), `""` for none |
| `clear` | `message_b64`: the received message. `clear_b64`: what the cipher gave | `message_b64`: the plaindress |

- `take` and `put` are `REFUSED` with the text of today, for example `NNNN missing`.
- `read` gives an indicator also when the groups cannot be read. `problem` is an error before the groups, for example
  `no group count line`. There are then no `lines`. `tail_problem` is an error after them, `no BT after the groups`. The
  program reports it after it has read the groups, so that the log gives the same error first as today.
- The program makes the 8-character groups, 7 to a line, or takes a text cipher's lines as they are. It compares
  `count` with `other` and the groups that it read.
- **One transmission.** In version 1 a module's codress is one transmission. `mars` and `ars` have `pages()` false, so
  they never cut one. The cut into sections (208.e) and the signature of each cryptopart stay in
  `codress::encipher_sections`, for the null module, in the program. A module whose message is too long answers `REFUSED`
  to `put`.
- The plain text of an encrypted message goes to the module. The key does not.

**Example.** An ARS message. The two groups stand for the cipher's, and are not a cipher.

`take`:

```json
{"action": "take", "message_b64":
 "VlpDWkMgICAgIFVVDQ0KUlIgUVFSQkIyDQ0KREUgUVFSQUExICMwMDAxIDMyNjEyMDANDQpaTlIgVVVVVVUNDQpSIDIyMTIwMFogTk9WIDIwMjYNDQpGTSBRUVJBQTENDQpUTyBRUVJCQjINDQpCVA0NClVOQ0xBUw0NClRFU1QgTUVTU0FHRQ0NCkJUDQ0KW0RJR0VTVDoyQjNDRTY5NTQ4REExMThCRjYxN0JGREQzM0EwNjEwOF0NDQoKCgoKCgoKTk5OTg=="}
```

```json
{"dtg": "R 221200Z NOV 2026", "clear_b64":
 "Rk0gUVFSQUExClRPIFFRUkJCMgpCVApVTkNMQVMKVEVTVCBNRVNTQUdFCkJUCltESUdFU1Q6MkIzQ0U2OTU0OERBMTE4QkY2MTdCRkREMzNBMDYxMDhd"}
```

`put`:

```json
{"action": "put", "message_b64":
 "VlpDWkMgICAgIFVVDQ0KUlIgUVFSQkIyDQ0KREUgUVFSQUExICMwMDAxIDMyNjEyMDANDQpaTlIgVVVVVVUNDQpSIDIyMTIwMFogTk9WIDIwMjYNDQpGTSBRUVJBQTENDQpUTyBRUVJCQjINDQpCVA0NClVOQ0xBUw0NClRFU1QgTUVTU0FHRQ0NCkJUDQ0KW0RJR0VTVDoyQjNDRTY5NTQ4REExMThCRjYxN0JGREQzM0EwNjEwOF0NDQoKCgoKCgoKTk5OTg==",
 "indicator": "ARS00", "lines": ["AAAAAAAA BBBBBBBB"], "groups": 2}
```

```json
{"message_b64":
 "VlpDWkMgICAgIFVVDQ0KUlIgUVFSQkIyDQ0KREUgUVFSQUExICMwMDAxIDMyNjEyMDANDQpaTlIgVVVVVVUNDQpSIDIyMTIwMFogTk9WIDIwMjYgQVJTMDANDQpHUiAyDQ0KQlQNDQpBQUFBQUFBQSBCQkJCQkJCQg0NCkJUDQ0KW0RJR0VTVDpCODQ1MDhCMDcyNTQ3NjZERkY0RTc2MEVDOThDRDYwNV0NDQoKCgoKCgoKTk5OTg=="}
```

`read`:

```json
{"action": "read", "message_b64":
 "VlpDWkMgICAgIFVVDQ0KUlIgUVFSQkIyDQ0KREUgUVFSQUExICMwMDAxIDMyNjEyMDANDQpaTlIgVVVVVVUNDQpSIDIyMTIwMFogTk9WIDIwMjYgQVJTMDANDQpHUiAyDQ0KQlQNDQpBQUFBQUFBQSBCQkJCQkJCQg0NCkJUDQ0KW0RJR0VTVDpCODQ1MDhCMDcyNTQ3NjZERkY0RTc2MEVDOThDRDYwNV0NDQoKCgoKCgoKTk5OTg=="}
```

```json
{"indicator": "ARS00", "dtg": "R 221200Z NOV 2026", "count": 2, "other": 0, "lines": ["AAAAAAAA BBBBBBBB"],
 "problem": "", "tail_problem": ""}
```

`clear`:

```json
{"action": "clear", "message_b64":
 "VlpDWkMgICAgIFVVDQ0KUlIgUVFSQkIyDQ0KREUgUVFSQUExICMwMDAxIDMyNjEyMDANDQpaTlIgVVVVVVUNDQpSIDIyMTIwMFogTk9WIDIwMjYgQVJTMDANDQpHUiAyDQ0KQlQNDQpBQUFBQUFBQSBCQkJCQkJCQg0NCkJUDQ0KW0RJR0VTVDpCODQ1MDhCMDcyNTQ3NjZERkY0RTc2MEVDOThDRDYwNV0NDQoKCgoKCgoKTk5OTg==",
 "clear_b64":
 "Rk0gUVFSQUExClRPIFFRUkJCMgpCVApVTkNMQVMKVEVTVCBNRVNTQUdFCkJUCltESUdFU1Q6MkIzQ0U2OTU0OERBMTE4QkY2MTdCRkREMzNBMDYxMDhd"}
```

```json
{"message_b64":
 "VlpDWkMgICAgIFVVDQ0KUlIgUVFSQkIyDQ0KREUgUVFSQUExICMwMDAxIDMyNjEyMDANDQpaTlIgVVVVVVUNDQpSIDIyMTIwMFogTk9WIDIwMjYNDQpGTSBRUVJBQTENDQpUTyBRUVJCQjINDQpCVA0NClVOQ0xBUw0NClRFU1QgTUVTU0FHRQ0NCkJUDQ0KW0RJR0VTVDoyQjNDRTY5NTQ4REExMThCRjYxN0JGREQzM0EwNjEwOF0NDQoKCgoKCgoKTk5OTg=="}
```

### 3.8 `answer`

| `type` | Input | Output | `mars` and `ars` |
|---|---|---|---|
| `receipt` | `chat` | `line_b64` | The `QSL _R_...` line |
| `chat` | `chat`, `plain_link` (bool), `unix_ms` (number) | `line_b64` | A chat line. With `plain_link`: the `chat\|ID\|` form, with the ID from the call and `unix_ms` |
| `chat_ack`, `chat_nack` | `id` (wire): the ID of the chat | `line_b64` | `ack\|ID`, `nack\|ID` |
| `repeat` | `message`: the object that `read` gave. `id` (wire): the program's name for the message, for one with no serial | `template` (id), `refs`, `text` (wire) | The `SVC` template |

`chat` is `{"to", "from", "text": wire, "day", "hour", "minute": number, "prec": string, "receipt_of", "receipt_serial",
"receipt_time": wire, "receipt_by": array of wire}`. The text keys are for `chat`, the `receipt_` keys for `receipt`.

`NONE` means that the service has no such answer, and the program sends nothing. The program decides if an answer is
permitted, before it asks, with the checks of today. `REFUSED` gives the error of `acp201::build`. A `line_b64` with a
CR or LF is permitted only for `chat`.

**Example.** The receipt line of `golden-ars/station.txt`.

```json
{"type": "receipt", "chat": {"to": "QQRBB2-CM", "from": "QQRAA1-CM", "text": "", "day": 22, "hour": 12, "minute": 0,
 "prec": "R", "receipt_of": "QQRBB2", "receipt_serial": "0031", "receipt_time": "3261200", "receipt_by":
 ["QQRAA1"]}}
```

```json
{"line_b64": "UVFSQkIyLUNNIERFIFFRUkFBMS1DTS8vUVNMIF9SX1FRUkJCMiAjMDAzMSAzMjYxMjAwL1FRUkFBMSAgLy8xMjAwSw=="}
```

An answer to a chat, then the `mars` repeat request for the message above (its `message` object is cut here):

```json
{"type": "chat_ack", "id": "QQRBB222120000000"}
```

```json
{"line_b64": "YWNrfFFRUkJCMjIyMTIwMDAwMDAw"}
```

```json
{"type": "repeat", "id": "QQRAA1-1", "message": {"serial": "0042", "dtg": null}}
```

```json
{"template": "SVC", "refs": "#0042", "text": "REQUEST REPEAT, DIGEST FAILED"}
```

## 4. The callers with no service, and a table with no column

**The default module.** `rules_for(nullptr)` and a table with no `messages.module` give the MARS rules today
(msg_form.cpp:51). Afterwards they give the port of the module `mars`. The name is in one place, `kDefaultModule` in
`src/form_port.cpp`. The default is loaded at each start, also when no table names it, and the install always puts it in
place (section 8, branch 4). Thus the bytes and the read results do not change.

If `mars` is not there, a table with no column is a table whose module is missing (section 7). It never becomes ACP
without a message to the operator.

| Caller of `rules_for(nullptr)` | Who uses it in production | Afterwards |
|---|---|---|
| acp126.cpp:38 `build(m, error)` | Nobody. Tests only | Goes. The tests give the rules |
| acp126.cpp:251, 278 `parse` | Nobody. Tests only | `parse` gets a `Rules` parameter. The tests give the MARS rules |
| acp127.cpp:129 `valid_ri` | Nobody. Tests only | Goes |
| acp127.cpp:131 `markings` | acp126.cpp:278 only | Goes |
| acp127.cpp:141 `find_marking(name)` | Nobody | Goes |
| acp127.cpp:144 `marking_words` | modules/mars/read.cpp:107, 430 | Goes. The reader calls `marking_words` of its own rules. `ars` calls the reader of its `mars::Rules`, so the result is the same |
| acp127.cpp:212 `chat_needs_time` | acp201.cpp:174, for each chat line of each service | Goes. `acp201::parse` gets a `timed` parameter and production gives `true`. This is the value of today for each service, also for `null` (section 9, item 12) |
| acp127.cpp:307 `build(m, error)` | Nobody. Tests only | Goes |
| acp127.cpp:678 `parse(raw, m, error)` | Nobody. Tests only | Goes |
| digest.cpp:10, 12 `compute`, `written` | Nobody. Tests only | Go |
| compose.cpp:996 `station_catalog` | See the next table | The station catalog |

**The station catalog** is the list of `describe` of the default module, then each procedure and template of another
loaded module that is not yet in it, then those of ACP. `mars` has all of ACP's and all of `ars`'s, so with `mars`
loaded the list and its order are those of today.

| User of the station catalog | Afterwards |
|---|---|
| `procedures`, `templates`, `find_procedure`, `find_template` (api_server.cpp:494, 516, 559; api_guide.cpp:99, 102; api_inbox.cpp:1426) | The station catalog |
| `needs_encipherment` (`format_refusal`; Network admission.inc:108) | The station catalog, key `enciphered` |
| The format validator (core_startup.cpp:10; Network services.cpp:214) | It gets the table's module as a second argument, and looks in that module's list. For a module that is not usable each well-formed id is accepted: that service composes nothing |
| `advice_json` | The template's title and summary from the station catalog. The field from `form`, only when its `part` is `content`, as today |

| Production caller that passes no service | What it gets |
|---|---|
| bbs.cpp.in:155, 700, 877; api_server.cpp:3254, 3261; training.cpp:67; Network forwarding.inc:276, 319 and receipt.inc:45 (`received::parse`) | `read` of the default module |
| Network forwarding.inc:94, 257 (`is_codress`), 99 (`encipher`) | `read` and `codress` of the default module |
| codress.cpp:522, 527 (`decipher_sections`) | No production caller. The function keeps the ACP rules of the kit, and its tests give the rules |
| A stored message whose `world` is empty, or names no table: api_inbox.cpp, api_server.cpp, core.cpp.in | `read` of the default module |
| `send_rules`, `submit_acp127` and the net call-up, when the route gives no service | `write` of the default module |

To give these callers the service of their message is a correct change, but it changes what a `null` service reads. It is
not part of this work (section 9, item 13).

## 5. How `ars` gets the MARS code, and its cipher

### 5.1 The code

`modules/mars/*.cpp` becomes a static library, `pna_mars_rules`, on the kit, `pna_form_kit`. `mars/form.so` and
`ars/form.so` each link both. `ars::Rules` keeps its private `mars::Rules` and does not change by one line. The program
links the kit only. There is no dependency between the two installed modules, and a change of one file on a station does
not change the other.

The two libraries and the program hold the same C++ symbols. To keep them apart:

- compile the kit and the rules for a module with `-fvisibility=hidden -fvisibility-inlines-hidden -fno-gnu-unique`, and
  link with `-Wl,-Bsymbolic -Wl,--exclude-libs,ALL`. The only exported symbol is `pna_form_module_v1`. A test reads the
  dynamic symbol table and fails on a second one;
- load with `RTLD_NOW | RTLD_LOCAL`;
- the kit has no `rules_for`. Each kit function gets its `Rules` as an argument.

The kit must not have `json.cpp`'s users, `run_program`, the store or the modem in it. The advisor part of `compose.cpp`
(`ProgramAdvisor` to `builtin_advice`) moves to `src/compose_advice.cpp`, in the program only.

### 5.2 The published key

`ars/cipher.so` is `ars-null`: `modules/ars/cipher.cpp` without `published()`, on `sdk/pna_cipher.h` with no change, with
`pna_aes.cpp` compiled in. The key goes into `ars/module.json` as text:

```json
"published_key": {"indicator": "ARS00", "key": "0000000000000000000000000000000000000000000000000000000000000000",
                  "net": "PUBLISHED KEY NOT SECRET"}
```

The loader makes a `cipher::Published` from it. All users of `published_for` stay as they are, and the notice
"This key is published. The message is not secret." stays in the program.

**The guards on the all-zero key.** Each one of today stays:

| Guard | Where |
|---|---|
| `pna-aes` refuses an all-zero key | modules/pna_aes.cpp, no change |
| `ars-null` refuses each other key | modules/ars/cipher.cpp `load_key`, no change |
| The loader tries it: the published key must load, and each key that differs in one bit, and 8 random keys, must be `PNA_CIPHER_BAD_KEY`. If not, the cipher part is refused | New, at each start. The code is that of `run_published_checks` (cipher_check.cpp:234) |
| `pna-cipher-check` tests such a module fully | It gets the key from `module.json` when it is given a module folder |
| No key tape can name `ARS00` | keys.h: numbers on a tape start at 01. The loader refuses a `published_key` indicator that is not 3 letters and `00` |
| The keyring never gives a key to a published cipher, and that cipher never gets a keyring key | service_cipher.cpp `send_key_for`, `receive_key_for`, no change |
| No installed cipher can take the name `ars-null` or `pna-aes` | cipher_slot.cpp `install`, no change for a handout. In the loader: `pna-aes` is refused always, and `ars-null` is refused when the folder has no `published_key` |
| Each reply says that the key is published | The program sets `notice` for each `published_key`. `module.json` cannot turn it off |

`replace_published_for_test` moves to `cipher::` in `src/service_cipher.h`, with the module name as an argument. No call
of the program or its API reaches it. The golden files of `ars` need it, because `ars-null` uses a random nonce.

### 5.3 One cipher for each service

`cipher::slot_for(service, station)` selects in this order:

1. The cipher part of the service's module. It is the only cipher of that service. If it is not usable, codress is off
   for the service.
2. The station's slot: the module from the net's handout, or `pna-aes`. This is the rule of today.

Step 2 differs from the design, which gives `pna-aes` (section 9, item 8). A keyring key has the name of its cipher
already (keys.h:92). `Keyring::set_cipher` becomes `set_ciphers`, with one entry for the station slot and one for each
loaded cipher part without a published key. A tape is accepted when it names one of them. `for_sending`, `send_key` and
`receive_key` get the cipher's name and give only keys for it.

`messages.encryption` stays the only switch. With `false`, the program checks the hash of `cipher.so` with the folder but
does not load it.

## 6. The folder and the loader

### 6.1 `module.json`

`/usr/local/lib/greybeard-ale/modules/<name>/` holds `module.json`, `form.so`, `cipher.so` and `lib/`, as in the design.

| Key | Type | Rule |
|---|---|---|
| `module` | string, required | 1 to 32 of a-z, 0-9 and `-`. The name of the folder. Not `pna-aes` |
| `version` | string, required | 1 to 32 printable characters |
| `title` | string, required | 1 to 80 printable characters, for people |
| `form` | string | `"form.so"`, when there is a form part |
| `cipher` | string | `"cipher.so"`, when there is a cipher part. One part at least must be there |
| `published_key` | object | Only with `cipher`. `indicator`, `key` (hex), `net` (1 to 40 printable characters). Section 5.2 |
| `files` | object | Each file in the folder but `module.json`, by its path in the folder, with its SHA-256 in lower-case hex |

```json
{"module": "ars", "version": "1", "title": "Amateur Radio Service message forms",
 "form": "form.so", "cipher": "cipher.so",
 "published_key": {"indicator": "ARS00", "key": "0000000000000000000000000000000000000000000000000000000000000000",
                   "net": "PUBLISHED KEY NOT SECRET"},
 "files": {"form.so": "<64 hex>", "cipher.so": "<64 hex>"}}
```

`module.json` is not a signature. Root's ownership gives the trust. The hashes find a damaged or half-finished copy, and
the record keeps them.

### 6.2 What is checked, in order

1. The folder is there.
2. Each folder from `/` to the module folder, the module folder, `lib/` and each file: owned by root, not writable by
   group or others, and not a symbolic link. A file is a regular file.
3. `module.json` parses, is 64 KiB at most, and obeys section 6.1.
4. The files in the folder and the list `files` are the same set, and each SHA-256 agrees.
5. `dlopen` with `RTLD_NOW | RTLD_LOCAL`. The path is that of the file: there is no temporary link in this folder. A
   module's own libraries are found by its RUNPATH, `$ORIGIN/lib`.
6. The entry point is there and gives a table. `abi` is right, `name` and `version` agree with `module.json`, `call` is
   set.
7. `describe` answers `OK`, and its answer obeys section 3.2.
8. For a cipher part: the checks of `Slot::from_table`, the reserved names, and the guard of section 5.2.

It is done one time, at start, before a station starts. A module is never loaded again or unloaded while the program
operates. A new module needs a restart.

The program loads the default module, and each module that a table names. It does not look at other folders.

### 6.3 The two trust modes

`form_port.h` has `enum class Trust { Installed, Developer }`. It is an argument of the loader, and there is no default.

| | `Installed` | `Developer` |
|---|---|---|
| Folder | `/usr/local/lib/greybeard-ale/modules`, a constant | Given by the caller |
| Owner of step 2 | root | The user of the process. That user must not be root |
| Parents of step 2 | From `/` | From the given folder |
| All other checks | Yes | Yes, the same code |

- `appliance-core --modules DIR` selects `Developer`. It is refused without `--services-unlocked`, the flag of a test
  stand, with `--modules needs --services-unlocked: it is for a test stand`. There is no environment variable and no
  setting for it.
- `api_station.cpp:129` reports `services_unlocked` now. It gets `modules_unlocked` beside it, and each start writes one
  log line for it.
- A test program calls the loader directly with `Developer` and `PNA_BUILD_DIR "/modules"`.
- CMake makes `<build>/modules/mars` and `<build>/modules/ars` with `tools/make_module.py`, which writes `module.json` and
  sets the modes 755 and 644. Without that, a umask of 002 would make the files writable by the group, and step 2 would
  refuse them.
- A test runs the `Installed` checks on a folder in the build directory that the test user owns, and must get the refusal
  "not owned by root". This proves that the developer path did not weaken them.

### 6.4 The refusals

The text for the operator is `the S service's table names the module `N`, which cannot be used: WHY, so it composes
nothing for that service`. For a table with no column: `the S service's table names no module, and the default module
`mars` cannot be used: WHY, so ...`. For a missing folder the text of today stays: `the S service's table names the
module `N`, which this program does not have, so it composes nothing for that service`.

| Step | WHY |
|---|---|
| 1 | (the text of today) |
| 2 | `PATH is not owned by root`; `PATH can be written by others than its owner`; `PATH is a symbolic link`; `PATH is not a plain file` |
| 3 | `its module.json cannot be read: DETAIL`; `its module.json has no KEY`; `its module.json has a bad KEY`; `its folder is N, but its module.json names M` |
| 4 | `PATH is not in its module.json`; `PATH is missing`; `PATH changed since the module was made (its SHA-256 differs)` |
| 5 | `FILE will not load: DLERROR` |
| 6 | `form.so has no pna_form_module_v1(): it is not a form module`; `it gave no table`; `it was built for form interface A; this program takes B`; `form.so calls itself NAME VERSION, but its module.json says NAME VERSION`; `its table has no call` |
| 7 | `it cannot describe its forms: DETAIL` |
| 8 | The texts of `Slot::from_table`; `a module may not take the name pna-aes`; `ars-null needs its published key in module.json`; `its cipher does not take its published key`; `its cipher takes a key other than the published one`; `the published key's indicator must be 3 letters and 00` |

A failure in step 8 stops only the cipher part. A failure in steps 1 to 4 stops both parts. A failure in steps 5 to 7
for `form.so` stops all composed sends of the service.

### 6.5 What `pna-form-check` verifies

`pna-form-check DIR [--developer]` is for the author, the install script and the setup tool. It prints one line for each
check, as `pna-cipher-check` does, and ends with 0 when none failed, 1 when one failed, 2 when it was used wrongly. It
keys no radio and needs no station.

1. The loader's checks, sections 6.2 and 6.3, with the same code.
2. **The table.** An unknown op gives `NONE`. Input that is not JSON gives `FAILED` and a reason. `form.so` exports one
   symbol of its own.
3. **The buffers.** For each op: with 0 bytes and with one byte too few, the answer is `SHORT` with the right size, and
   the guard bytes after the buffer are not changed. A small `err_cap` is not overrun, and there is a NUL.
4. **Pure.** The same call two times, and again after other calls, gives the same bytes.
5. **`describe`.** Each id has the right form and occurs one time. Each template's `procedure` is in its `procedures`,
   and each of those is in the list.
6. **Each pair of template and procedure:** `form` answers. The examples of its fields, or its defaults, go through
   `check`. Each pair must become `ready` or give an error that names a field. A pair that never became `ready` is a
   warning.
7. **Write and read.** For each `ready` message but a chat line, `PLAIN` and codress: `write` with the same numbers gives
   the bytes of `check`. `read` takes them, gives the same procedure, and a digest that is `correct` or `absent`. A
   changed letter in the text gives `wrong`, where there is a digest.
8. **`write` with a message:** `acp127`, `acp126` simple and plaindress. An answer `REFUSED` is a warning.
9. **`read` of bad input:** no bytes, random bytes, and each sample cut at 20 places. The answer is `OK` with `taken`
   false, or a message. It is never `FAILED`.
10. **`codress`:** `take`, `put`, `read`, `clear` with groups that are not a cipher give the plaindress again. `NONE` is
    reported and is no failure.
11. **`answer`:** each type gives one line or `NONE`.
12. **The time.** Each call has 2 seconds. A slower one is a failure.
13. For a cipher part: all checks of `pna-cipher-check`.

It does not prove that a module is safe. A module has all the rights of the program (design, section 7).

## 7. When a module is missing, wrong or fails

The port has one state for each module: *good*, *failed once*, *unusable*. `FAILED`, and an answer that breaks the
interface, count as a failure. `REFUSED` and `NONE` do not. After the second failure since the start, the module is
unusable until the next start, with the reason `it failed two times, the last in OP: WHY`. A crash in a module ends the
program, and a call that does not return stops it: there is no helper process in this version.

*Good, this call failed* gives the column "One failure". *Unusable* gives the column "Unusable".

| Call site | One failure | Unusable |
|---|---|---|
| compose.cpp `form`, `check` (api_server.cpp:557, 614, 621, 853) | An issue `error` for the complete message: `The service's module could not do this: WHY`. Nothing is sent | The refusal of section 6.4, as compose.cpp:1364, 1420 today |
| api_server.cpp:723 (compose send) | Error reply. The serial numbers are used up, and nothing is queued | Stopped before, at `check` |
| api_server.cpp:73, 233, 300 (first build) | Error reply. No serial number is used | `refused: ` and the refusal |
| api_server.cpp:80, 248, 315; api_ops.cpp.in:395 (build with numbers) | Error reply. The numbers are used up, and nothing is queued | As above |
| api_ops.cpp.in:380 (net call-up) | Error reply, no serial number used | `refused: ` and the refusal |
| api_server.cpp:357 to 363 (`answer` `chat`) | Error reply | `refused: ` and the refusal. The program does not build the line itself |
| api_inbox.cpp:1135 (`receipt`) | `no receipt could be made: WHY` | `receipt refused: ` and the refusal |
| Network forwarding.inc:346 (BBS receipt) | A note: `BBS: no QSL for ID: WHY` | The same |
| core.cpp.in:817, 884 (`chat_ack`, `chat_nack`) | No answer. A log line. The chat is stored | The same |
| bbs.cpp.in:780 (machine answer) | Does not call the module | `BBS: not answering ...`, as today |
| api_server.cpp:992 (`repeat`) | The reply has `possibly_garbled` and no `repeat_request` | Not reached: no digest state |
| api_server.cpp:925 (`parse_traffic`) | Error reply: `not read: WHY` | The ACP reader of the program tries, and the warning is `read as ACP as written: WHY`, as today. If it does not take the message: `not read: WHY` |
| api_server.cpp:1010 (`parse_acp127`) | Error reply | As above |
| core.cpp.in:906 (`plain_unit`) | Stored as `received` with no address, log `not read: WHY`. It is not `garbled`, and no repeat is asked for | The ACP reader tries. If it does not take the message, as at the left |
| api_inbox.cpp:402 to 407, 1948 to 1989 (lists) | The row shows its text, with no fields, checksum `none`, and the mark `not read` | The ACP reader tries. If not, as at the left |
| api_inbox.cpp:1231 to 1296 (send again) | Refused: `not read: WHY` | `refused: ` and the refusal. The stored bytes are not sent |
| api_inbox.cpp:1389 (reply) | The reply starts as free text, to the station that sent it | The refusal, from `form` |
| api_server.cpp:3146 (raw send, `format_of`) | Refused: the format is not known, so the table cannot permit it | `refused: ` and the refusal |
| bbs.cpp.in:155, 700, 877; forwarding.inc:276, 319; receipt.inc:45; training.cpp:67 | "Did not parse", as those sites do now: not held, not forwarded, no receipt | The ACP reader tries, then the same |
| api_server.cpp:781; api_inbox.cpp:1284; forwarding.inc:99 (`take`, `put`) | That copy is refused with WHY. It never goes in clear | `refused: ` and the refusal |
| core.cpp.in:438 to 464 (`read`, `clear`) | Log: `codress in key K could not be read: WHY`. The message stays as received | The ACP reader finds an indicator only where ACP places it. If not, no log |
| Cipher part unusable: core.cpp.in:443, api_server.cpp:781 | Codress is off in that service, with the reason. Plain forms go out | The same. No other cipher is used |

**Before a send** the program checks: there are bytes, they are within `kMaxBody` of the core, and the targets and
counters obey section 3.4.

A failure in one module does not touch the others. The program holds `Core`'s lock in core.cpp.in:817, 884 and 906. This
is safe, because a module cannot call back.

## 8. The work plan

Six branches, in this order. **Each one keeps every file in `tests/golden`, `golden-acp`, `golden-ars` and `golden-mars`
unchanged.** A branch that changes one is wrong. "Goldens" below means `test_golden`, `test_service_rules`,
`test_form_rules` and `test_ars_cipher`.

`check_layers.py` in Contracts refuses a source file in `src/` that `v1/P.layers.json` does not list, and a listed file
that is not there. Thus each branch that adds a file to `src/` needs a Contracts branch, and their pins move together.

| No. | Branch | Work | Files | Tests that prove it |
|---|---|---|---|---|
| 1 | `form-port` | The rules become an argument of each kit function. The no-service functions of section 4 go. The port, in process only, behind the functions of section 2.4. The advisor gets its own file. The read cache | Apps: `src/{acp126,acp127,acp201,compose,received,digest,codress,msg_form}.{h,cpp}`, new `src/form_port.{h,cpp}`, new `src/compose_advice.cpp`, `src/{api_server,api_inbox}.cpp`, `src/{api_ops,core,bbs}.cpp.in`, `modules/mars/read.cpp`, `CMakeLists.txt`, the tests that use a function that goes. Contracts: `v1/P.layers.json`. Network: `host/forwarding.inc` (the receipt), and the `acp201::parse` calls in `host/{dispatch,forwarding,receipt}.inc` | Goldens. `grep` finds no `rules_for(nullptr)` in `src/` |
| 2 | `form-json` | The JSON of section 3, both sides: encode and decode, and `form_dispatch(rules, op, in)`. The library targets `pna_form_kit` and `pna_mars_rules` | Apps: new `src/form_json.{h,cpp}`, new `modules/form_dispatch.{h,cpp}`, `CMakeLists.txt`, new `tests/test_form_json.cpp`. Contracts: `v1/P.layers.json` | Goldens run two times: direct, and with each port call through JSON and `form_dispatch` in process. Each example on this page is a test case. A message with all 256 byte values comes back the same |
| 3 | `form-loader` | The loader, `form.so` for `mars` and `ars`, their folders in the build tree, `pna-form-check`, `--modules`. The program still has the built-in rules, and uses them when no folder is given | Apps: new `src/module_set.{h,cpp}`, new `modules/{mars,ars}/entry.cpp`, new `tools/{form_check.cpp,make_module.py}`, `src/{main,form_port,api_station}.cpp`, `CMakeLists.txt`, new `tests/test_module_set.cpp`, new `tests/modules/bad_form.c`. Contracts: `v1/P.layers.json`, `v1/core-api.json` (`modules_unlocked`, the module list) | Goldens a third time, through the two `form.so`. One case for each refusal of section 6.4, and for each row of section 7 with `bad_form.c`. `pna-form-check` passes on both. The one-symbol test |
| 4 | `module-install` | The install puts `mars` and `ars` in place, always both. It copies as root to a new folder beside the old one, runs `pna-form-check`, then renames. The validator gets the module | Station: `scripts/install.sh` (the core stage), `scripts/{install_fresh.sh,fresh_records.py}`, `integration/tests/test_install_core.py`, `tests/test_fresh_station.py`, the station maps in `examples/deploy`. Network: `src/services.{h,cpp}` (`set_format_validator`). Apps: `CMakeLists.txt` (`install`), `src/core_startup.cpp` | The install tests. A second install changes nothing. A damaged copy is refused, and the old folder stays |
| 5 | `form-cut` | The MARS and ARS rules leave the program. A missing folder is now a refusal | Apps: `modules/registry.cpp` goes, `src/{form_port,msg_form,service_cipher}`, `CMakeLists.txt`, each test that needs MARS forms (one shared `tests/use_build_modules.cpp`), `README.md`. Harness: the station checks that name the modules | Goldens, through `form.so` only. A run with no module folder: ACP sends as `golden-acp`, each other service is refused. The program file has no `[DIGEST:` and no `16L_` text. Then both setups and T6 |
| 6 | `cipher-part` | Section 5: `ars/cipher.so`, `published_key`, one cipher for each service, the keyring | Apps: `modules/ars/cipher.{h,cpp}`, new `modules/ars/cipher_entry.cpp`, `src/{service_cipher,cipher_slot,cipher_check,keys,module_set}`, `tools/{cipher_check,make_module}`, `src/{api_server,main,training}.cpp`, `docs/{cipher-slot,ars-published-key,cipher-adapter-guide}.md`. Network: `host/src/core.h` (`set_cipher`). Station: `scripts/install.sh` (one more file in the `ars` folder) | Goldens, with `replace_published_for_test`. `test_cipher_slot`, `test_codress`, `test_key_cnsa`, and `test_ars_cipher` through the loaded part. One case for each guard of section 5.2. Two services with two ciphers: no key and no groups cross |

Between branches 5 and 6 the program keeps `ars-null` and selects it by the module name, as now.

**Order across the repos.** Branch 4 must be on a station before branch 5 is. A program of branch 5 without the folders
sends nothing for `mars` and `ars`. The pins of Station and Apps for branch 5 move in one index change, and the install
puts the folders in place before it restarts the core.

**What changes in the other repos, in short**

- *Station:* the install of the two folders as root, the check, the records of a fresh setup. Service tables: none.
- *Network:* the validator's second argument, the calls in `host/*.inc`, later the keyring in `host/src/core.h`. The
  column `messages.module` does not change.
- *Contracts:* the layer list, and two new keys in the status reply.

## 9. Where the design document does not work as written

| No. | Design | Why it does not work | My choice |
|---|---|---|---|
| 1 | 2.3: `describe` gives the fields of each form | The fields depend on the procedure, the template, the call and the time. All pairs in one answer are large, and the defaults would be old | A new op, `form` |
| 2 | 2.3, 3.1: `split`, and the chat stream forms move into the module | The program cuts the stream before it knows the service: `rx_service_` can be empty (core.cpp.in:817). `chat\|`, `ack\|` and the receipt are read for each service, also `null`. The transport uses them to match an answer to a message | No `split` in this version. Reading chat stays in the program. *Writing* `chat\|`, `ack\|`, `nack\|` and the receipt goes through `answer`. A later `split` needs no new interface number (2.5) |
| 3 | 2.3: `check` has only the draft as input | The present check looks names up in the station book in the middle of its work (compose.cpp, `ctx.lookup`). A C table with no callback cannot | The `lookup` answer, section 3.4 |
| 4 | 2.3: `write` has a template and fields | `send_acp127`, `send_acp126` and the net call-up build from message fields with no template, and with no digest line | A second input of `write` |
| 5 | 2.3: `NOT_MINE` from `read` | The program needs the digest state, the key indicator and the originator of messages that the reader does not place | `OK` with `taken` false. There is no `NOT_MINE` |
| 6 | 2.3: `codress` puts the groups in place | The cipher binds the date-time group and gets exact lines of the message. The program must have both before there are groups | Four actions, section 3.7 |
| 7 | 2.7: a message that `read` does not give back "with the same procedure and a correct digest" does not go out | A message of `send_acp127` has no digest. A chat line and `PLAIN` have no form that `read` knows. A message that goes out today and that our reader does not place would be stopped, and that changes what is on the air | The test is in `pna-form-check`. On a send the program checks the size, the targets and the counters |
| 8 | 2.2: a module with no cipher part uses `pna-aes` | A station with a cipher from a handout would change to `pna-aes` with no message. The two ends could not read each other | The station's slot, as today. It goes when the setup tool installs cipher modules (roadmap 2.9) |
| 9 | 2.2: `null` gives `pna-aes` | The same | The same |
| 10 | Section 6, step 9: installed cipher modules move to the new folder | The new folder is root's. The core is a user's program and cannot write there | No move in this work. The setup tool does it (roadmap 2.9) |
| 11 | 2.1: `module.json` has the SHA-256 "of each file" | It cannot have its own | Each file but itself |
| 12 | 1.2, and `ReadRules::chat_needs_time` | The rule is there, but `acp201::parse` asks the default rules, not those of the service. A `null` service reads chat by the MARS rule. ACP 201(A) 316.a permits a line with no time | The behaviour stays. It is a separate issue |
| 13 | Section 6, step 6: "All call sites get the service" | The callers in section 4 have none | The default module. It is a separate issue |
| 14 | 2.7 and 2.8: with an unusable module, received traffic is "not read" | The program today reads it by ACP and says so (msg_form.cpp, `Missing`) | The behaviour of today. Only a message that ACP does not place is "not read". This is reading only: nothing is composed |
| 15 | 3.1: the program keeps no MARS form | The chat reader, the training samples (`tests/fixtures/mars-samples`, built in) and the stream cut stay | They stay. They write no message. Training gets the samples only if `mars` is loaded |
| 16 | 3.3: "The program gets no special case for ARS" | True for the forms. For the cipher, the reserved name `ars-null` stays in the program as a guard | The guard stays |
| 17 | 2.7: "Folder missing ... The station stays usable" | A table lists formats that only its module knows. The loader of tables would refuse the table, and the service would be gone | The validator accepts each well-formed id for a module that is not usable |
| 18 | 2.7: with a missing module nothing composed goes out | A raw send (api_server.cpp:3146, Network admission.inc:108) looks only at `messages.formats` today, and does not ask for `refusal()` | Branch 1 adds the refusal there. It changes no send of a service whose module is good |

**Inference, not read in a source:** that a hidden, `-Bsymbolic` library keeps the function-local statics of the kit apart
from those of the program. The one-symbol test and the third golden run of branch 3 examine it.

**NOT DETERMINABLE here:** the time that one `read` through JSON takes on a station's computer. The golden run of
branch 3 on such a computer, with the time of `api_inbox` for 1000 rows, gives the answer. The cache of section 2.4 is
the first measure.
