/*
 * pna_form.h: the form part of a service message module, the one file a
 * module author needs. docs/form-module.md is the spec: it gives the input
 * and the output of every op.
 *
 * A form part is a shared library (form.so) with one exported entry point,
 * pna_form_module_v1(), which hands the program a table: the module's name,
 * its version, and one function, call(). The op names the work:
 *
 *   describe   the procedures and templates of the service
 *   form       the fields of one template in one procedure
 *   check      a draft: its problems and, when it has none, the message
 *   write      a message, with the serial numbers the program drew
 *   read       one received message: its fields, digest and key indicator
 *   answer     a receipt, a chat line, an answer to a chat, a repeat request
 *   codress    the layout of an encrypted message, round the cipher's groups
 *
 * The program does everything else: the radio destination, the serial
 * counters, the queue, the signature, the keys and the cipher, the store and
 * the screens. The module never sees a key, a file, a socket or the operator.
 *
 * Plain C, so a module can be written in C, C++, Rust or anything that can
 * export a C function. No C++ type and no exception crosses this interface.
 * Every buffer belongs to the program; a module keeps nothing of a message
 * between calls.
 */
#ifndef PNA_FORM_H
#define PNA_FORM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The interface number. A module built against another number is refused. A
 * new op, or a new JSON key, does not change it. */
#define PNA_FORM_ABI 1

/* What call() returns. */
#define PNA_FORM_OK 0      /* done: out holds the answer */
#define PNA_FORM_SHORT 1   /* the out buffer is too small: *out_len holds the size needed; nothing written */
#define PNA_FORM_NONE 2    /* this module does not do this op, or this type or action of it */
#define PNA_FORM_REFUSED 3 /* the input breaks the form; err says why, for the operator */
#define PNA_FORM_FAILED 4  /* anything else, a fault of the module or of the call; say why in err */

/* Limits. */
#define PNA_FORM_MAX_JSON 16777216 /* the bytes of one input or one output, 16 MiB */
#define PNA_FORM_MAX_ERR 4096      /* the room the program gives in err, the NUL included */
#define PNA_FORM_MAX_NAME 32       /* the longest name and the longest version */

/*
 * call()
 *
 * op: one of the names above, NUL-terminated. An op the module does not know
 * is answered PNA_FORM_NONE, never PNA_FORM_FAILED: a later program may ask it.
 *
 * in: one JSON object in UTF-8, in_len bytes, with no NUL after it. Whole
 * messages are in base64 (keys that end in _b64). Keys the module does not
 * know are ignored.
 *
 * out: one JSON object in UTF-8, with no NUL after it. On the way in *out_len
 * is the room there is; on PNA_FORM_OK it is what was written; on
 * PNA_FORM_SHORT it is what is needed (the program then calls again, once,
 * with the same input). On any other result out is not read.
 *
 * err: on every result but PNA_FORM_OK and PNA_FORM_SHORT, a NUL-terminated
 * reason in plain words, err_cap bytes at most with the NUL.
 *
 * The function:
 *  - gives the same answer to the same input: the time, the numbers and the
 *    names it needs are in the input, and it reads no clock and no random
 *    source;
 *  - is never called from two threads at once;
 *  - does not call back into the program, start a thread, or let an exception
 *    or a signal handler out;
 *  - keeps no message text after it returns. It may keep what does not come
 *    from an input, such as its own tables;
 *  - opens no file, no socket and no device, and starts no program.
 *
 * describe, form, check, write and read are required. A module may answer
 * PNA_FORM_NONE to answer and codress. The program then sends no such answer
 * and no encrypted message in that service, and puts nothing in their place.
 */
typedef struct pna_form_module {
    unsigned abi;        /* PNA_FORM_ABI */
    const char* name;    /* 1 to 32 of a-z, 0-9 and '-'; the name of the module's folder */
    const char* version; /* 1 to 32 printable characters; the version in module.json */

    int (*call)(const char* op, const unsigned char* in, size_t in_len, unsigned char* out, size_t* out_len,
                char* err, size_t err_cap);
} pna_form_module;

/* The one symbol a module exports. The program calls it once, at load. The
 * table and its strings stay valid until the program ends. */
typedef const pna_form_module* (*pna_form_entry)(void);
#define PNA_FORM_ENTRY "pna_form_module_v1"

#ifdef __cplusplus
}
#endif

#endif /* PNA_FORM_H */
