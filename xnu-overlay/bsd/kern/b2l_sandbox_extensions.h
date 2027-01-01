/* SPDX-License-Identifier: BSD-2-Clause */
/* Bookkeeping for the explicitly unconfined B2L development provider.
 * These are private B2L capabilities, not Apple sandbox signatures. They bind
 * an existing file class/path to an optional target and a consumer.
 * No VFS permissions, entitlements or code-signing state are changed here.
 * Caller gates this provider to unsigned B2L development mode. */
/*
 * Round 180: none of the tokens handed out is kept, as the native provider keeps none. A token says by itself what it is for (the
 * kind of resource, whom it is meant for, the class, the resource) and begins with a keyed digest of that; the key is drawn when
 * the first is asked for and never leaves this file. So one can be consumed as often as wanted, after a release and after the end
 * of who issued it too, until the phone restarts, and there is no limit to how many there are. Until then each had a place in a
 * table of 16384, given back when it had been consumed or its issuer had ended: in boot 198 Spotlight's index asked for one for
 * every file it went through, the table was full, and the next ones to ask were told so. tccd made a "no" of that: the camera
 * showed nothing.
 *
 * What a program holds (a handle) is kept, with its resource: until it is released or the program ends.
 */
#define B2L_EXT_CHUNKS 256u
#define B2L_EXT_HANDLE_CHUNK 256u
#define B2L_EXT_HANDLES b2l_ext_handle_capacity
#define B2L_EXT_PATH 1024u
#define B2L_EXT_CLASS 96u
#define B2L_EXT_PREFIX "b2l-dev-"
#define B2L_EXT_HEAD 72u                /* the prefix and the digest's 64 digits; then what it is for */
/* ";K;TTTTTTTTTTTTTTTT;class;resource" and the end */
#define B2L_EXT_TOKEN (B2L_EXT_HEAD + 20u + B2L_EXT_CLASS + 1u + B2L_EXT_PATH)
/* Classes whose requests are traced apart. Round 122: any other well-formed
 * name is issued too, as the native provider does: refusing it made tccd turn
 * an authorization it had just given into a denial (boot 121: the media
 * library, so Music ended at its start), and kept pkd from handing out the
 * share extensions. These are not aliases and do not grant a TCC decision. */
#define B2L_EXT_ADDRESSBOOK_CLASS 7u
#define B2L_EXT_PHOTOS_CLASS 8u
#define B2L_EXT_OTHER_CLASS 9u /* any other name */
#define B2L_EXT_TCC_CLASS 10u  /* com.apple.tcc.kTCCService..., any other service */
#define B2L_EXT_TCC_PREFIX "com.apple.tcc.kTCCService"
/* The resource kinds of libsystem_sandbox: sandbox_extension_issue_file,
 * _mach, _iokit_registry_entry_class and _generic, which has no resource. */
enum { B2L_EXT_FILE, B2L_EXT_MACH, B2L_EXT_IOKIT_CLASS, B2L_EXT_GENERIC, B2L_EXT_TYPES };
static const char *const b2l_ext_classes[] = {
    NULL, "com.apple.app-sandbox.read", "com.apple.app-sandbox.read-write",
    "com.apple.sandbox.container", "com.apple.sandbox.application-group",
    "com.apple.sandbox.system-container", "com.apple.sandbox.system-group",
    "com.apple.tcc.kTCCServiceAddressBook", "com.apple.tcc.kTCCServicePhotos"
};
static unsigned
b2l_ext_class(const char *name)
{
    for (unsigned i = 1; i < sizeof(b2l_ext_classes) / sizeof(b2l_ext_classes[0]); i++)
        if (!strcmp(name, b2l_ext_classes[i])) return i;
    if (!name[0]) return 0;
    for (const char *p = name; *p; p++) if (*p < 33 || *p > 126) return 0;
    const size_t tcc = sizeof(B2L_EXT_TCC_PREFIX) - 1;
    return !strncmp(name, B2L_EXT_TCC_PREFIX, tcc) && name[tcc] ? B2L_EXT_TCC_CLASS : B2L_EXT_OTHER_CLASS;
}
static bool
b2l_ext_root_class(unsigned class_id)
{
    return class_id == B2L_EXT_ADDRESSBOOK_CLASS || class_id == B2L_EXT_PHOTOS_CLASS ||
        class_id == B2L_EXT_TCC_CLASS;
}
static void
b2l_ext_issue_trace(proc_t process, const char *name, uint64_t type, uint64_t flags, int error)
{
    /* Separate the known file classes, the other ones and the other types, so
     * repeated AddressBook calls cannot hide a later Photos or type error. At
     * most 4 * 2 * 15 issuance lines per boot; no paths, names or tokens. */
    enum { class_count = B2L_EXT_TCC_CLASS + 1 };
    static unsigned samples[class_count + B2L_EXT_TYPES][2];
    unsigned slot = type == B2L_EXT_FILE ? (name ? b2l_ext_class(name) : 0) :
        class_count + (type < B2L_EXT_TYPES ? (unsigned)type : 0);
    if (!error) return;         /* (round 136: only the ones refused are said) */
    if (__atomic_fetch_add(&samples[slot][error != 0], 1, __ATOMIC_RELAXED) >= 4) return;
    char text[96];
    size_t n = name ? strlen(name) : 0;
    if (n >= sizeof(text)) n = sizeof(text) - 1;
    for (size_t i = 0; i < n; i++) text[i] = (unsigned char)name[i] >= 32 && (unsigned char)name[i] <= 126 ? name[i] : '?';
    text[n] = 0;
    b2l_diag_record("B2L EXT ISSUE: pid=%d class=%s type=%llu flags=0x%llx error=%d\n",
        proc_pid(process), name ? text : "-", (unsigned long long)type, (unsigned long long)flags, error);
}
struct b2l_ext_issue_args {
    uint64_t class_name, type, resource, flags, token, target_pid, target_version;
};
struct b2l_ext_consume_args { uint64_t token, length, handle; };
struct b2l_ext_release_args { uint64_t handle, reserved, path; };
struct b2l_ext_last_args { uint64_t handle, reserved, path, last; };
_Static_assert(sizeof(struct b2l_ext_issue_args) == 56, "iOS26 issue ABI");
_Static_assert(sizeof(struct b2l_ext_consume_args) == 24, "iOS26 consume ABI");
_Static_assert(sizeof(struct b2l_ext_release_args) == 24, "iOS26 release ABI");
_Static_assert(sizeof(struct b2l_ext_last_args) == 32, "iOS26 release-last ABI");
/* PATH is the resource, in memory of its own (b2l_ext_text). */
struct b2l_ext_handle_entry {
    uint64_t handle, owner;
    char *path;
    uint32_t class_id, type;
    bool used, ready, writable;
};
static struct b2l_ext_handle_entry b2l_ext_initial_handles[B2L_EXT_HANDLE_CHUNK];
static struct b2l_ext_handle_entry *b2l_ext_handle_chunks[B2L_EXT_CHUNKS] = { b2l_ext_initial_handles };
static unsigned b2l_ext_handle_capacity = B2L_EXT_HANDLE_CHUNK;
#define B2L_EXT_HANDLE_AT(i) b2l_ext_handle_chunks[(i) / B2L_EXT_HANDLE_CHUNK][(i) % B2L_EXT_HANDLE_CHUNK]
static uint8_t b2l_ext_key[SHA256_DIGEST_LENGTH];
static bool b2l_ext_keyed;
static LCK_GRP_DECLARE(b2l_ext_lock_group, "b2l_extensions");
static LCK_SPIN_DECLARE(b2l_ext_lock, &b2l_ext_lock_group);

/* Grow outside the spin lock. Chunks are kept until the restart and used again. The ceiling (65536 held at once, 3 MB and what
 * they name) bounds the kernel's memory. OWNER is who asked for one more: said when many are held, as one that never gives back
 * shows itself so. */
static int
b2l_ext_grow(uint64_t owner, int pid)
{
    lck_spin_lock(&b2l_ext_lock);
    unsigned before = b2l_ext_handle_capacity;
    lck_spin_unlock(&b2l_ext_lock);
    if (before / B2L_EXT_HANDLE_CHUNK >= B2L_EXT_CHUNKS) return ENOSPC;
    struct b2l_ext_handle_entry *chunk = kalloc_type(struct b2l_ext_handle_entry, B2L_EXT_HANDLE_CHUNK, Z_WAITOK | Z_ZERO);
    if (!chunk) return ENOMEM;
    bool installed = false;
    unsigned own = 0;
    lck_spin_lock(&b2l_ext_lock);
    if (b2l_ext_handle_capacity == before) {
        b2l_ext_handle_chunks[before / B2L_EXT_HANDLE_CHUNK] = chunk;
        b2l_ext_handle_capacity += B2L_EXT_HANDLE_CHUNK;
        installed = true;
        if (before >= 4096 && !(before & (before - 1))) {
            for (unsigned i = 0; i < before; i++) own += B2L_EXT_HANDLE_AT(i).used && B2L_EXT_HANDLE_AT(i).owner == owner;
        }
    }
    lck_spin_unlock(&b2l_ext_lock);
    if (!installed) kfree_type(struct b2l_ext_handle_entry, B2L_EXT_HANDLE_CHUNK, chunk);
    else if (before >= 4096 && !(before & (before - 1))) {
        b2l_diag_record("B2L EXT: %u extensions are held, %u of them by pid %d\n", before, own, pid);
    }
    return 0;
}

static char *
b2l_ext_text(const char *path)
{
    const size_t size = strlen(path) + 1;
    char *text = kalloc_data(size, Z_WAITOK | Z_ZERO);
    if (text) memcpy(text, path, size);
    return text;
}
static void
b2l_ext_forget_text(char *text)
{
    if (text) kfree_data(text, strlen(text) + 1);
}

/* HMAC with SHA-256 (RFC 2104) of LENGTH bytes at TEXT. */
static void
b2l_ext_digest(const uint8_t key[SHA256_DIGEST_LENGTH], const char *text, size_t length, uint8_t out[SHA256_DIGEST_LENGTH])
{
    uint8_t pad[SHA256_BLOCK_LENGTH];
    SHA256_CTX context;
    for (unsigned turn = 0; turn < 2; turn++) {
        memset(pad, turn ? 0x5c : 0x36, sizeof(pad));
        for (unsigned i = 0; i < SHA256_DIGEST_LENGTH; i++) pad[i] ^= key[i];
        SHA256_Init(&context);
        SHA256_Update(&context, pad, sizeof(pad));
        if (turn) SHA256_Update(&context, out, SHA256_DIGEST_LENGTH);
        else SHA256_Update(&context, text, length);
        SHA256_Final(out, &context);
    }
}

static const char b2l_ext_digits[] = "0123456789abcdef";
static int
b2l_ext_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* The digits of the digest of what follows them in TOKEN, LENGTH characters in all without the end. */
static void
b2l_ext_sign(const char *token, size_t length, char digits[2 * SHA256_DIGEST_LENGTH])
{
    uint8_t key[SHA256_DIGEST_LENGTH], sum[SHA256_DIGEST_LENGTH];
    lck_spin_lock(&b2l_ext_lock);
    bool keyed = b2l_ext_keyed;
    if (keyed) memcpy(key, b2l_ext_key, sizeof(key));
    lck_spin_unlock(&b2l_ext_lock);
    if (!keyed) {
        uint8_t fresh[SHA256_DIGEST_LENGTH];
        read_random(fresh, sizeof(fresh));
        lck_spin_lock(&b2l_ext_lock);
        if (!b2l_ext_keyed) {           /* the first of two that came together */
            memcpy(b2l_ext_key, fresh, sizeof(fresh));
            b2l_ext_keyed = true;
        }
        memcpy(key, b2l_ext_key, sizeof(key));
        lck_spin_unlock(&b2l_ext_lock);
    }
    b2l_ext_digest(key, token + B2L_EXT_HEAD, length - B2L_EXT_HEAD, sum);
    for (unsigned i = 0; i < sizeof(sum); i++) {
        digits[2 * i] = b2l_ext_digits[sum[i] >> 4];
        digits[2 * i + 1] = b2l_ext_digits[sum[i] & 15];
    }
}

/* What a token says. CLASS and PATH lie in the token itself. */
struct b2l_ext_said {
    uint64_t target;
    unsigned type;
    char *class_name;
    const char *path;
};

/* TOKEN, LENGTH characters without the end: EINVAL when it is not made as one of ours, ENOENT when it is none of this start. */
static int
b2l_ext_read(char *token, size_t length, struct b2l_ext_said *said)
{
    char digits[2 * SHA256_DIGEST_LENGTH];
    unsigned wrong = 0;
    if (length < B2L_EXT_HEAD || strlen(token) != length || memcmp(token, B2L_EXT_PREFIX, sizeof(B2L_EXT_PREFIX) - 1)) return EINVAL;
    for (unsigned i = sizeof(B2L_EXT_PREFIX) - 1; i < B2L_EXT_HEAD; i++) if (b2l_ext_digit(token[i]) < 0) return EINVAL;
    b2l_ext_sign(token, length, digits);
    for (unsigned i = 0; i < sizeof(digits); i++) wrong |= (unsigned)(digits[i] ^ token[sizeof(B2L_EXT_PREFIX) - 1 + i]);
    if (wrong) return ENOENT;
    /* from here on it is what b2l_ext_issue wrote */
    char *at = token + B2L_EXT_HEAD;
    if (length < B2L_EXT_HEAD + 21 || at[0] != ';' || at[2] != ';' || at[19] != ';') return EINVAL;
    said->type = (unsigned)(at[1] - '0');
    said->target = 0;
    for (unsigned i = 3; i < 19; i++) said->target = said->target << 4 | (unsigned)b2l_ext_digit(at[i]);
    said->class_name = at + 20;
    char *end = strchr(said->class_name, ';');
    if (!end || said->type >= B2L_EXT_TYPES) return EINVAL;
    *end = 0;
    said->path = end + 1;
    return 0;
}

static bool
b2l_ext_canonical(const char *path)
{
    if (path[0] != '/' || !path[1]) return false;
    const char *part = path + 1;
    for (const char *p = part;; p++) {
        if (*p && (unsigned char)*p < 32) return false;
        if (!*p || *p == '/') {
            size_t n = (size_t)(p - part);
            if (!n || (n == 1 && part[0] == '.') ||
                (n == 2 && part[0] == '.' && part[1] == '.')) return false;
            if (!*p) return true;
            part = p + 1;
        }
    }
}

/* Round 122: the native provider resolves the path of a file request, so a
 * trailing or a double slash is no error there. Dot components stay refused. */
static void
b2l_ext_tidy(char *path)
{
    size_t out = 0;
    for (size_t in = 0; path[in]; in++) {
        if (path[in] == '/' && out && path[out - 1] == '/') continue;
        path[out++] = path[in];
    }
    if (out > 1 && path[out - 1] == '/') out--;
    path[out] = 0;
}
/* A service or a driver class name. */
static bool
b2l_ext_name(const char *name)
{
    if (!name[0]) return false;
    for (const char *p = name; *p; p++) if ((unsigned char)*p < 32 || *p == 127) return false;
    return true;
}

/* Capture target lifetime identity outside the registry spin lock. */
static int
b2l_ext_target(const struct b2l_ext_issue_args *a, uint64_t *identity)
{
    *identity = 0;
    if (a->flags >> 18 || (a->flags & 0x20000u && !(a->flags & 0x10000u))) return EINVAL;
    if (!(a->flags & 0x10000u)) return (a->target_pid || a->target_version) ? EINVAL : 0;
    if (!a->target_pid || a->target_pid > INT32_MAX || a->target_version > UINT32_MAX) return EINVAL;
    proc_t target = proc_find((int)a->target_pid);
    if (!target) return ESRCH;
    int error = 0;
    if ((a->flags & 0x20000u) && proc_pidversion(target) != (uint32_t)a->target_version) error = ESRCH;
    if (!error) *identity = proc_uniqueid(target);
    proc_rele(target);
    return error;
}

/* "...read-write", a container's, a group's; not "...read" nor "...readonly" */
static bool
b2l_ext_writes(const char *class_name)
{
    return !strnstr(class_name, "read", B2L_EXT_CLASS) || strnstr(class_name, "write", B2L_EXT_CLASS);
}

/* The handle's place is free again; what it named, for the caller to give back once the lock is. */
static char *
b2l_ext_drop_handle(unsigned index)
{
    struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(index);
    char *path = h->path;
    memset(h, 0, sizeof(*h));
    return path;
}

static int
b2l_ext_issue(proc_t process, user_addr_t argument)
{
    struct b2l_ext_issue_args a;
    char class_name[B2L_EXT_CLASS];
    size_t n = 0;
    int error = copyin(argument, &a, sizeof(a));
    if (error) return error;
    if (a.type >= B2L_EXT_TYPES) {
        b2l_ext_issue_trace(process, NULL, a.type, a.flags, ENOTSUP);
        return ENOTSUP;
    }
    if (!a.class_name || (!a.resource && a.type != B2L_EXT_GENERIC) || !a.token) {
        b2l_ext_issue_trace(process, NULL, a.type, a.flags, EINVAL);
        return EINVAL;
    }
    error = copyinstr(a.class_name, class_name, sizeof(class_name), &n);
    if (error) {
        b2l_ext_issue_trace(process, NULL, a.type, a.flags, error);
        return error;
    }
    unsigned class_id = b2l_ext_class(class_name);
    if (!class_id || strchr(class_name, ';')) {         /* (what parts a token's words) */
        b2l_ext_issue_trace(process, class_name, a.type, a.flags, EINVAL);
        return EINVAL;
    }
    struct b2l_ext_work { char path[B2L_EXT_PATH], token[B2L_EXT_TOKEN]; } *work;
    work = (struct b2l_ext_work *)kalloc_data(sizeof(*work), Z_WAITOK | Z_ZERO);
    if (!work) return ENOMEM;
    char *path = work->path;
    uint64_t target = 0;
    if (a.type != B2L_EXT_GENERIC) error = copyinstr(a.resource, path, sizeof(work->path), &n);
    if (!error && a.type == B2L_EXT_FILE) {
        b2l_ext_tidy(path);
        /* Native tccd issues its file capabilities for "/". Keep the root
         * resource limited to those classes. */
        if (!b2l_ext_canonical(path) &&
            !(b2l_ext_root_class(class_id) && !strcmp(path, "/"))) error = EINVAL;
        /* Round 154: an app hands on only what it may touch itself (b2l_sandbox_fence.h). */
        if (!error && !B2L_EXT_MAY_ISSUE(process, path, b2l_ext_writes(class_name))) error = EPERM;
    } else if (!error && a.type != B2L_EXT_GENERIC && !b2l_ext_name(path)) error = EINVAL;
    if (!error) error = b2l_ext_target(&a, &target);
    if (!error) {
        char *token = work->token, *at = token + B2L_EXT_HEAD;
        memcpy(token, B2L_EXT_PREFIX, sizeof(B2L_EXT_PREFIX) - 1);
        *at++ = ';';
        *at++ = (char)('0' + a.type);
        *at++ = ';';
        for (int shift = 60; shift >= 0; shift -= 4) *at++ = b2l_ext_digits[(target >> shift) & 15];
        *at++ = ';';
        n = strlen(class_name);
        memcpy(at, class_name, n);
        at += n;
        *at++ = ';';
        n = strlen(path);
        memcpy(at, path, n + 1);
        const size_t length = (size_t)(at - token) + n;
        b2l_ext_sign(token, length, token + sizeof(B2L_EXT_PREFIX) - 1);
        error = copyout(token, a.token, length + 1);
    }
    kfree_data(work, sizeof(*work));
    b2l_ext_issue_trace(process, class_name, a.type, a.flags, error);
    return error;
}

static int
b2l_ext_consume(proc_t process, user_addr_t argument)
{
    struct b2l_ext_consume_args a;
    struct b2l_ext_said said;
    char *token, *path = NULL;
    int error = copyin(argument, &a, sizeof(a));
    if (error) return error;
    if (!a.handle || a.length <= B2L_EXT_HEAD || a.length > B2L_EXT_TOKEN || !a.token) return EINVAL;
    const size_t size = (size_t)a.length;
    token = kalloc_data(size, Z_WAITOK | Z_ZERO);
    if (!token) return ENOMEM;
    error = copyin(a.token, token, size);
    if (!error) error = token[size - 1] ? EINVAL : b2l_ext_read(token, size - 1, &said);
    const uint64_t owner = proc_uniqueid(process);
    unsigned class_id = 0;
    bool writable = false;
    if (!error && said.target && said.target != owner) error = EPERM;
    if (!error) {
        class_id = b2l_ext_class(said.class_name);
        writable = b2l_ext_writes(said.class_name);
        path = b2l_ext_text(said.path);
        if (!path) error = ENOMEM;
    }
    kfree_data(token, size);
    if (error) return error;
    uint64_t handle;
    read_random(&handle, sizeof(handle));
    handle &= INT64_MAX;
    unsigned hi;
    for (;;) {
        lck_spin_lock(&b2l_ext_lock);
        hi = B2L_EXT_HANDLES;
        bool taken = !handle;
        for (unsigned i = 0; i < B2L_EXT_HANDLES && !taken; i++) {
            if (!B2L_EXT_HANDLE_AT(i).used) {
                if (hi == B2L_EXT_HANDLES) hi = i;
            } else taken = B2L_EXT_HANDLE_AT(i).handle == handle;
        }
        if (!taken && hi != B2L_EXT_HANDLES) break;
        lck_spin_unlock(&b2l_ext_lock);
        error = taken ? EAGAIN : b2l_ext_grow(owner, proc_pid(process));
        if (error) {
            b2l_ext_forget_text(path);
            return error;
        }
    }
    B2L_EXT_HANDLE_AT(hi) = (struct b2l_ext_handle_entry){
        .handle = handle, .owner = owner, .path = path, .class_id = class_id, .type = said.type, .used = true, .writable = writable };
    lck_spin_unlock(&b2l_ext_lock);
    error = copyout(&handle, a.handle, sizeof(handle));
    path = NULL;
    lck_spin_lock(&b2l_ext_lock);
    struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(hi);
    if (h->used && h->handle == handle && h->owner == owner) {
        if (error) path = b2l_ext_drop_handle(hi);
        else h->ready = true;
    } else if (!error) error = ESRCH;
    lck_spin_unlock(&b2l_ext_lock);
    b2l_ext_forget_text(path);
    return error;
}

/* Drop the handles of OWNER: HANDLE, or those for the file PATH, or with neither all of them. How many there were. */
static unsigned
b2l_ext_drop(uint64_t owner, uint64_t handle, const char *path)
{
    enum { at_once = 16 };
    char *texts[at_once];
    unsigned n, all = 0, from = 0;
    do {
        n = 0;
        lck_spin_lock(&b2l_ext_lock);
        for (; from < B2L_EXT_HANDLES && n < at_once; from++) {
            struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(from);
            if (!h->used || h->owner != owner) continue;
            if (handle && (!h->ready || h->handle != handle)) continue;
            if (path && (!h->ready || h->type != B2L_EXT_FILE || strcmp(h->path, path) ||
                (!strcmp(path, "/") && !b2l_ext_root_class(h->class_id)))) continue;
            texts[n++] = b2l_ext_drop_handle(from);
            if (handle) from = B2L_EXT_HANDLES - 1;     /* there is no other */
        }
        lck_spin_unlock(&b2l_ext_lock);
        for (unsigned i = 0; i < n; i++) b2l_ext_forget_text(texts[i]);
        all += n;
    } while (n == at_once);
    return all;
}

static int
b2l_ext_release(proc_t process, int operation, user_addr_t argument)
{
    struct b2l_ext_last_args a = {0};
    int error = copyin(argument, &a, operation == 0x50 ? sizeof(a) : sizeof(struct b2l_ext_release_args));
    if (error) return error;
    if (a.reserved || (a.handle && a.path) || (!a.handle && !a.path)) return EINVAL;
    /* The distinct release-last ABI is explicitly unsupported. */
    if (operation == 0x50) return ENOTSUP;
    char path[B2L_EXT_PATH]; size_t n;
    if (a.path) {
        error = copyinstr(a.path, path, sizeof(path), &n);
        if (error) return error;
        b2l_ext_tidy(path);
        if (!b2l_ext_canonical(path) && strcmp(path, "/")) return EINVAL;
    }
    return b2l_ext_drop(proc_uniqueid(process), a.handle, a.path ? path : NULL) ? 0 : ENOENT;
}

/* Round 154: does OWNER hold an extension for PATH, or for a folder it lies in? One for "/" says a TCC answer, not a file. */
static bool
b2l_ext_reaches(uint64_t owner, const char *path, bool write)
{
    bool reaches = false;
    lck_spin_lock(&b2l_ext_lock);
    for (unsigned i = 0; i < B2L_EXT_HANDLES && !reaches; i++) {
        const struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(i);
        if (!h->used || !h->ready || h->owner != owner) continue;
        reaches = h->type == B2L_EXT_FILE && (h->writable || !write) && b2l_fence_given(path, h->path);
    }
    lck_spin_unlock(&b2l_ext_lock);
    return reaches;
}

static int
b2l_extension_syscall(proc_t process, int operation, user_addr_t argument)
{
    if (!b2l_sandbox_development_enabled() || !process || !proc_is64bit(process)) return ENOPOLICY;
    int error;
    switch (operation) {
    case 5: return b2l_ext_issue(process, argument);
    case 6: error = b2l_ext_consume(process, argument); break;
    case 7: case 0x50: error = b2l_ext_release(process, operation, argument); break;
    default: return ENOTSUP;
    }
    static unsigned samples[2][2];
    if (error && __atomic_fetch_add(&samples[operation != 6][error != 0], 1, __ATOMIC_RELAXED) < 8)
        b2l_diag_record("B2L EXT RESULT: pid=%d op=%d error=%d\n", proc_pid(process), operation, error);
    return error;
}

static void
b2l_extension_process_exit(proc_t process)
{
    (void)b2l_ext_drop(proc_uniqueid(process), 0, NULL);
}
