# The published key of the amateur service (ars-null)

The amateur service (`messages.module` = `ars`) enciphers codress with a key
that everyone knows. This page publishes it.

**An ARS codress message is not secret.** Each person can read it with the key
on this page. It gives the group form on the air, and it gives no protection.

## Key and indicator

| Item | Value |
| --- | --- |
| Cipher | `ars-null`, built into the program |
| Key | 32 bytes, all zero: `0000000000000000000000000000000000000000000000000000000000000000` |
| Key indicator | `ARS00` |
| Key check | `8Y3M` |

A key tape cannot hold `ARS00`, because key numbers on a tape start at `01`.
No operator loads, changes or zeroizes this key. `ars-null` takes no other key.

`messages.encryption` in the service file is the only switch. With `false`, the
station enciphers nothing. It still reads a received codress message in
`ARS00`, as each service reads received codress.

A service without `messages.module` = `ars` never uses this key, and the ARS
service never uses the station's cipher slot or keyring.

## Method

The method is that of `pna-aes` (docs/cipher-slot.md):

1. Message key: HKDF-SHA256 (RFC 5869). Input key: the 32 zero bytes. Salt: the
   12-byte nonce. Info: the ASCII text `PNA CODRESS 2 AES-256-GCM ARS00`.
   Length: 32 bytes.
2. Associated data: the ASCII text `PNA CODRESS 2|ARS00|` followed by the
   date-time group of format line 5, without the key indicator.
3. AES-256-GCM of the message text, with that key, nonce and associated data.
4. Output: nonce, cipher text, 16-byte tag.
5. On the air: the output, then one byte `0x80` and zero bytes to a multiple of
   5 bytes. Each 5 bytes are one group: the 40-bit number, most significant
   byte first, as 8 digits of base 36 with the digits A to Z, then 0 to 9.
   Seven groups a line.

The plain text is all that follows format line 5 up to `NNNN`, without the
blank lines before `NNNN`, each line ending in one newline (`0x0A`).

## Worked example

The call signs are invented. A real message has a random nonce.

Date-time group: `R 281200Z DEC 2026`

Text (two lines, each ends in a newline):

    UNCLAS
    WORKED EXAMPLE FROM QQRAA1 TO QQRBB2

Nonce:

    000102030405060708090a0b

Message key (step 1):

    e7dead96baab000428e60933c1c712889f212f1e16e7414e8fc9f6d5beb298b6

Output (step 4), 72 bytes:

    000102030405060708090a0bcc7df02e3bd09e9d47337b16122656ff6b24b37e
    5a958ad9fd8d5dac97ddcd3d9b29ee45ab02b7fbea6fa0179406c344741847b4
    baa0f16ab9c5c219

Groups (step 5):

    AAAKCPEE AJ631Z0R AT3U9LY6 CTIAXV6N D6RRIC9G CDXLJ78M J4FVJ6QK
    L8ECD1BY ILXHS4P5 CK0NXRBO KDAT7PRM BKS2GYB6 GNCLVMMK I3T7Q4GN
    KW9CUKQ6

To check it with Python and the `cryptography` package:

    import hashlib, hmac
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    nonce = bytes(range(12))
    prk = hmac.new(nonce, bytes(32), hashlib.sha256).digest()
    key = hmac.new(prk, b"PNA CODRESS 2 AES-256-GCM ARS00\x01", hashlib.sha256).digest()
    text = b"UNCLAS\nWORKED EXAMPLE FROM QQRAA1 TO QQRBB2\n"
    aad = b"PNA CODRESS 2|ARS00|R 281200Z DEC 2026"
    print((nonce + AESGCM(key).encrypt(nonce, text, aad)).hex())

`test_ars_cipher` computes this example again and compares it with this page.

## The codress form

The layout on the air is the one the program sent for this service before:
format lines 1 to 4 in the clear, the date-time group and the key indicator on
format line 5, `GR n`, `BT`, the groups and `BT`. ACP 127(G) 146.a defines
codress traffic as traffic that carries its address inside the encrypted text.
The place of the key indicator and the `[DIGEST:]` line are this program's
own; no publication on file defines them.
