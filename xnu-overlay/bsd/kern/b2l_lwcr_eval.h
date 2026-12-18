/* SPDX-License-Identifier: BSD-2-Clause */
/* Evaluates a lightweight code requirement against what this kernel knows of
 * a running process: its signing identifier and entitlements, read from its
 * code directory, and whether it comes from the root file system.
 *
 * iOS 26 asked only for the existence of one entitlement (b2l_lwcr.h). iOS 27
 * services ask who their peers are with Swift's ProcessCodeRequirement
 * (identifier, validation category, entitlement values, all of and any of), and
 * end when the kernel says that it cannot evaluate the question ("Peer
 * requirement invalid", boot 120).
 *
 * No signature is checked here, as elsewhere in this development policy. A
 * fact that Apple defines and this kernel has no value for never matches, and
 * there is no negation, so not knowing can only refuse a peer. An operator or
 * a fact that is not in the list stays "not evaluated", as before.
 *
 * The grammar is the public one: Security's LWCRHelper.mm for the fact names,
 * CoreEntitlements/QueryHelpers.h for the query operations. */
#ifndef B2L_LWCR_EVAL_H
#define B2L_LWCR_EVAL_H
#include "b2l_lwcr.h"
#define B2L_LWCR_DEPTH 8u
#define B2L_LWCR_CATEGORY_NONE 0
#define B2L_LWCR_CATEGORY_PLATFORM 1
#define B2L_LWCR_PLATFORM_IOS 2
struct b2l_lwcr_facts {
    const char *identity;           /* signing identifier, NULL if there is none */
    size_t identity_length;         /* without the NUL */
    int64_t category;
    bool init_process;
    const uint8_t *der;             /* DER entitlements, NULL if there are none */
    size_t der_length;
    const void *entitlements;       /* for has_entitlement */
    bool (*has_entitlement)(const void *entitlements, const char *key);
    unsigned without_value;         /* facts asked for that have no value here */
    char first_without_value[40];
};
enum b2l_lwcr_kind { B2L_LWCR_STRING, B2L_LWCR_NUMBER, B2L_LWCR_BOOL };
struct b2l_lwcr_fact {
    enum b2l_lwcr_kind kind;
    bool known;
    const char *string; size_t length;
    int64_t number;
};

static int
b2l_lwcr_signed(struct b2l_lwcr_der v, int64_t *number)
{
    if (!v.n || (v.n > 1 && ((!v.p[0] && !(v.p[1] & 128u)) ||
        (v.p[0] == 255 && (v.p[1] & 128u))))) return EINVAL;
    if (v.n > 8) return ENOTSUP;
    uint64_t bits = v.p[0] & 128u ? UINT64_MAX : 0;
    for (size_t i = 0; i < v.n; i++) bits = (bits << 8) | v.p[i];
    *number = (int64_t)bits;
    return 0;
}
/* One literal against one fact. Another type than the fact's is not a mismatch
 * but a requirement that this code does not understand. */
static int
b2l_lwcr_literal(const struct b2l_lwcr_fact *fact, uint8_t tag, struct b2l_lwcr_der v, bool *match)
{
    int64_t number = 0;
    int error;
    switch (fact->kind) {
    case B2L_LWCR_STRING:
        if (tag != 0x0c) return ENOTSUP;
        *match = fact->known && v.n == fact->length && !memcmp(v.p, fact->string, v.n);
        return 0;
    case B2L_LWCR_NUMBER:
        if (tag != 2) return ENOTSUP;
        if ((error = b2l_lwcr_signed(v, &number))) return error;
        *match = fact->known && number == fact->number;
        return 0;
    case B2L_LWCR_BOOL:
        if (tag != 1) return ENOTSUP;
        if (v.n != 1 || (v.p[0] != 0 && v.p[0] != 255)) return EINVAL;
        *match = fact->known && (v.p[0] != 0) == (fact->number != 0);
        return 0;
    }
    return ENOTSUP;
}
/* A literal, or a dictionary of operators that all have to hold. */
static int
b2l_lwcr_value(const struct b2l_lwcr_fact *fact, struct b2l_lwcr_der encoded, bool *match)
{
    struct b2l_lwcr_der v, name, operand;
    uint8_t tag;
    int error = b2l_lwcr_take(&encoded, &tag, &v);
    if (error || encoded.n) return error ? error : EINVAL;
    if (tag != 0xb0) return b2l_lwcr_literal(fact, tag, v, match);
    if (!v.n) return EINVAL;
    bool all = true;
    while (v.n) {
        struct b2l_lwcr_der inner;
        bool one = false;
        if ((error = b2l_lwcr_member(&v, &name, &operand)) ||
            (error = b2l_lwcr_take(&operand, &tag, &inner))) return error;
        if (b2l_lwcr_text(name, "$in")) {
            if (tag != 0x30) return ENOTSUP;
            while (inner.n) {
                struct b2l_lwcr_der item;
                bool equal = false;
                if ((error = b2l_lwcr_take(&inner, &tag, &item)) ||
                    (error = b2l_lwcr_literal(fact, tag, item, &equal))) return error;
                one |= equal;
            }
        } else if (fact->kind == B2L_LWCR_NUMBER && tag == 2) {
            int64_t bound;
            if ((error = b2l_lwcr_signed(inner, &bound))) return error;
            if (b2l_lwcr_text(name, "$gt")) one = fact->number > bound;
            else if (b2l_lwcr_text(name, "$gte")) one = fact->number >= bound;
            else if (b2l_lwcr_text(name, "$lt")) one = fact->number < bound;
            else if (b2l_lwcr_text(name, "$lte")) one = fact->number <= bound;
            else return ENOTSUP;
            one = one && fact->known;
        } else return ENOTSUP;
        all = all && one;
    }
    *match = all;
    return 0;
}
/* The value of `key` in a DER dictionary's contents; its absence is no error. */
static int
b2l_lwcr_lookup(struct b2l_lwcr_der dict, struct b2l_lwcr_der key, struct b2l_lwcr_der *value, bool *found)
{
    *found = false;
    while (dict.n) {
        struct b2l_lwcr_der name, v;
        int error = b2l_lwcr_member(&dict, &name, &v);
        if (error) return error;
        if (!*found && name.n == key.n && !memcmp(name.p, key.p, key.n)) { *value = v; *found = true; }
    }
    return 0;
}
/* CoreEntitlements' query operations (QueryHelpers.h), on the entitlements of
 * the process. The whole query is read even when an early step fails, so that
 * the answer "not evaluated" does not depend on the process asked about. */
static int
b2l_lwcr_query(struct b2l_lwcr_facts *facts, struct b2l_lwcr_der operations, bool *match)
{
    struct b2l_lwcr_der current = {0}, first = {0};
    bool ok = false;
    unsigned count = 0;
    int error;
    if (facts->der && facts->der_length) {
        struct b2l_lwcr_der blob = {facts->der, facts->der_length}, app;
        /* The signature slot keeps its eight byte header. */
        if (blob.n > 8 && blob.p[0] == 0xfa && blob.p[1] == 0xde && blob.p[2] == 0x71 && blob.p[3] == 0x72) {
            blob.p += 8; blob.n -= 8;
        }
        ok = !b2l_lwcr_expect(&blob, 0x70, &app) && !b2l_lwcr_integer(&app, 1);
        current = app;
    }
    if (!operations.n) return EINVAL;
    while (operations.n) {
        struct b2l_lwcr_der operation, opcode, operand, v = {0};
        uint8_t tag, kind = 0;
        int64_t code, number = 0;
        bool found = false;
        if ((error = b2l_lwcr_expect(&operations, 0x30, &operation)) ||
            (error = b2l_lwcr_expect(&operation, 2, &opcode)) ||
            (error = b2l_lwcr_signed(opcode, &code)) ||
            (error = b2l_lwcr_take(&operation, &tag, &operand))) return error;
        if (operation.n) return ENOTSUP;
        if (tag == 2 && (error = b2l_lwcr_signed(operand, &number))) return error;
        if (++count == 1 && code == 1) first = operand;
        /* An entitlement blob that does not parse satisfies nothing. */
        if (ok && b2l_lwcr_take(&current, &kind, &v)) ok = false;
        switch (code) {
        case 1: /* select a key */
            if (tag != 0x0c || !operand.n) return ENOTSUP;
            if (ok) ok = kind == 0xb0 && !b2l_lwcr_lookup(v, operand, &current, &found) && found;
            break;
        case 2: /* select an index */
            if (tag != 2) return ENOTSUP;
            if (ok) ok = kind == 0x30 && number >= 0;
            for (int64_t i = 0; ok && !found; i++) {
                struct b2l_lwcr_der before = v;
                if (b2l_lwcr_take(&v, &kind, &operand)) ok = false;
                else if (i == number) { before.n -= v.n; current = before; found = true; }
            }
            break;
        case 3: /* a string, equal */
        case 4: /* a string that begins so */
            if (tag != 0x0c) return ENOTSUP;
            if (ok) ok = kind == 0x0c && (code == 3 ? v.n == operand.n : v.n >= operand.n) &&
                !memcmp(v.p, operand.p, operand.n);
            break;
        case 5: /* a truth value, equal */
            if (tag != 1 || operand.n != 1) return ENOTSUP;
            if (ok) ok = kind == 1 && v.n == 1 && !v.p[0] == !operand.p[0];
            break;
        case 7: /* a number, equal */
            if (tag != 2) return ENOTSUP;
            if (ok) { int64_t value; ok = kind == 2 && !b2l_lwcr_signed(v, &value) && value == number; }
            break;
        case 6: /* a string, or an array that has it */
        case 10: /* a number, or an array that has it */
            if (tag != (code == 6 ? 0x0c : 2)) return ENOTSUP;
            if (ok && kind == 0x30) {
                while (!found && v.n) {
                    struct b2l_lwcr_der item;
                    uint8_t type;
                    if (b2l_lwcr_take(&v, &type, &item)) break;
                    found = type == tag && item.n == operand.n && !memcmp(item.p, operand.p, item.n);
                }
                ok = found;
            } else if (ok) ok = kind == tag && v.n == operand.n && !memcmp(v.p, operand.p, v.n);
            break;
        default:
            return ENOTSUP;
        }
        /* A test leaves the value where it is; nothing native tests twice. */
        if (code > 2 && operations.n) return ENOTSUP;
    }
    /* The existence of a key is answered from the same dictionary that the rest
     * of the development policy uses, which does not need the DER slot. */
    if (count == 1 && first.n) {
        char key[B2L_LWCR_KEY_MAX];
        if (first.n >= sizeof(key) || memchr(first.p, 0, first.n)) return ENOTSUP;
        memcpy(key, first.p, first.n); key[first.n] = 0;
        ok = facts->has_entitlement && facts->has_entitlement(facts->entitlements, key);
    }
    *match = ok;
    return 0;
}
static int
b2l_lwcr_dictionary(struct b2l_lwcr_facts *facts, struct b2l_lwcr_der dict, bool any, unsigned depth, bool *match);
static int
b2l_lwcr_entry(struct b2l_lwcr_facts *facts, struct b2l_lwcr_der key, struct b2l_lwcr_der encoded,
    unsigned depth, bool *match)
{
    static const char *const without_value[] = {
        "apple-internal", "cdhash", "code-signing-flags", "developer-mode", "info-plist-hash",
        "in-tc-with-constraint-category", "is-main-binary", "is-sip-protected", "launch-type",
        "on-authorized-authapfs-volume", "on-system-volume", "os-environment", "platform-identifier",
        "team-identifier", "team-identifier-for-current-process",
    };
    struct b2l_lwcr_der value = encoded, v;
    struct b2l_lwcr_fact fact = {0};
    uint8_t tag;
    int error;
    *match = false;
    if (depth > B2L_LWCR_DEPTH) return ENOTSUP;
    if (key.n && key.p[0] == '$') {
        bool any = b2l_lwcr_text(key, "$or") || b2l_lwcr_text(key, "$or-array");
        if ((error = b2l_lwcr_take(&value, &tag, &v))) return error;
        if (value.n) return EINVAL;
        if (b2l_lwcr_text(key, "$and") || b2l_lwcr_text(key, "$or")) {
            return tag == 0xb0 ? b2l_lwcr_dictionary(facts, v, any, depth + 1, match) : ENOTSUP;
        }
        if (!b2l_lwcr_text(key, "$and-array") && !b2l_lwcr_text(key, "$or-array")) return ENOTSUP;
        if (tag != 0x30) return ENOTSUP;
        if (!v.n) return EINVAL;
        /* An array of two element arrays: a key, and what would be its value. */
        bool result = !any;
        while (v.n) {
            struct b2l_lwcr_der pair, name;
            bool one;
            if ((error = b2l_lwcr_expect(&v, 0x30, &pair)) ||
                (error = b2l_lwcr_expect(&pair, 0x0c, &name)) ||
                (error = b2l_lwcr_entry(facts, name, pair, depth + 1, &one))) return error;
            result = any ? result || one : result && one;
        }
        *match = result;
        return 0;
    }
    if (b2l_lwcr_text(key, "entitlements")) {
        struct b2l_lwcr_der query, array;
        if ((error = b2l_lwcr_single(encoded, "$query", &query)) ||
            (error = b2l_lwcr_expect(&query, 0x30, &array))) return error;
        return query.n ? EINVAL : b2l_lwcr_query(facts, array, match);
    }
    if (b2l_lwcr_text(key, "signing-identifier")) {
        fact.kind = B2L_LWCR_STRING;
        fact.known = facts->identity != NULL && facts->identity_length != 0;
        fact.string = facts->identity; fact.length = facts->identity_length;
    } else if (b2l_lwcr_text(key, "validation-category")) {
        fact.kind = B2L_LWCR_NUMBER; fact.known = true; fact.number = facts->category;
    } else if (b2l_lwcr_text(key, "platform")) {
        fact.kind = B2L_LWCR_NUMBER; fact.known = true; fact.number = B2L_LWCR_PLATFORM_IOS;
    } else if (b2l_lwcr_text(key, "is-init-proc")) {
        fact.kind = B2L_LWCR_BOOL; fact.known = true; fact.number = facts->init_process;
    } else {
        for (size_t i = 0; i < sizeof(without_value) / sizeof(without_value[0]); i++) {
            if (!b2l_lwcr_text(key, without_value[i])) continue;
            if (!facts->without_value++) {
                strlcpy(facts->first_without_value, without_value[i], sizeof(facts->first_without_value));
            }
            return 0;
        }
        return ENOTSUP;
    }
    return b2l_lwcr_value(&fact, encoded, match);
}
static int
b2l_lwcr_dictionary(struct b2l_lwcr_facts *facts, struct b2l_lwcr_der dict, bool any, unsigned depth, bool *match)
{
    if (!dict.n) return EINVAL;
    bool result = !any;
    while (dict.n) {
        struct b2l_lwcr_der key, value;
        bool one;
        int error = b2l_lwcr_member(&dict, &key, &value);
        if (error || (error = b2l_lwcr_entry(facts, key, value, depth, &one))) return error;
        result = any ? result || one : result && one;
    }
    *match = result;
    return 0;
}
/* 0 and a verdict, EINVAL for bytes that are not a requirement, ENOTSUP for one
 * that this code does not understand. Facts may be empty (no such process has
 * any): the requirement is read in full all the same. */
static int
b2l_lwcr_evaluate(const void *bytes, size_t length, struct b2l_lwcr_facts *facts, bool *match)
{
    struct b2l_lwcr_der reqs, contents;
    *match = false;
    facts->without_value = 0; facts->first_without_value[0] = 0;
    int error = b2l_lwcr_requirements(bytes, length, &reqs);
    if (error) return error;
    if ((error = b2l_lwcr_expect(&reqs, 0xb0, &contents))) return error;
    if (reqs.n) return EINVAL;
    bool result = false;
    error = b2l_lwcr_dictionary(facts, contents, false, 0, &result);
    *match = !error && result;
    return error;
}
#endif
