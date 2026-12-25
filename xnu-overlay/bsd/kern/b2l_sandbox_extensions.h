/* SPDX-License-Identifier: BSD-2-Clause */
/* Bookkeeping for the explicitly unconfined B2L development provider.
 * These are private B2L capabilities, not Apple sandbox signatures. They bind
 * an existing file class/path to a real issuer, optional target and consumer.
 * No VFS permissions, entitlements or code-signing state are changed here.
 * Caller gates this provider to unsigned B2L development mode. */
#define B2L_EXT_CHUNKS 256u
#define B2L_EXT_TOKEN_CHUNK 64u
#define B2L_EXT_HANDLE_CHUNK 256u
#define B2L_EXT_TOKENS b2l_ext_token_capacity
#define B2L_EXT_HANDLES b2l_ext_handle_capacity
#define B2L_EXT_PATH 1024u
#define B2L_EXT_TOKEN 73u
/*
 * Round 143 (boot 146): a token is good until the phone restarts. The native
 * provider keeps none: what it hands out carries its own proof, so it can be
 * consumed again after a release and after the end of who issued it. Here it
 * went with either, and "no such token" was the answer to the accessibility
 * assets' extension and to a file WebKit's GPU process was given. Such a token
 * is "spent" now: still there, and its place the first to be taken over once
 * there are this many of them (1.2 MB).
 */
#define B2L_EXT_SPENT 1024u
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
struct b2l_ext_token_entry {
    uint64_t issuer, target, serial;
    uint32_t refs, class_id, type;
    bool used, ready, writable, consumed, spent;
    char token[B2L_EXT_TOKEN], path[B2L_EXT_PATH];
};
struct b2l_ext_handle_entry {
    uint64_t handle, owner, serial;
    unsigned token_index;
    bool used, ready;
};
static struct b2l_ext_token_entry b2l_ext_initial_tokens[B2L_EXT_TOKEN_CHUNK];
static struct b2l_ext_handle_entry b2l_ext_initial_handles[B2L_EXT_HANDLE_CHUNK];
static struct b2l_ext_token_entry *b2l_ext_token_chunks[B2L_EXT_CHUNKS] = { b2l_ext_initial_tokens };
static struct b2l_ext_handle_entry *b2l_ext_handle_chunks[B2L_EXT_CHUNKS] = { b2l_ext_initial_handles };
static unsigned b2l_ext_token_capacity = B2L_EXT_TOKEN_CHUNK;
static unsigned b2l_ext_handle_capacity = B2L_EXT_HANDLE_CHUNK;
#define B2L_EXT_TOKEN_AT(i) b2l_ext_token_chunks[(i) / B2L_EXT_TOKEN_CHUNK][(i) % B2L_EXT_TOKEN_CHUNK]
#define B2L_EXT_HANDLE_AT(i) b2l_ext_handle_chunks[(i) / B2L_EXT_HANDLE_CHUNK][(i) % B2L_EXT_HANDLE_CHUNK]
static uint64_t b2l_ext_serial;
static unsigned b2l_ext_spent;          /* how many are */
static unsigned b2l_ext_free_from;      /* every token slot before this one is used */
static unsigned b2l_ext_spent_from;     /* where to look for the next spent one: they go in turn */
static LCK_GRP_DECLARE(b2l_ext_lock_group, "b2l_extensions");
static LCK_SPIN_DECLARE(b2l_ext_lock, &b2l_ext_lock_group);

/* Grow outside the spin lock. Stable chunks are retained until reboot and
 * reused after release/exit. The hard ceiling bounds kernel memory (~21 MiB),
 * rather than limiting the whole system to 256 live capabilities. */
static int
b2l_ext_grow(bool handles)
{
    unsigned width = handles ? B2L_EXT_HANDLE_CHUNK : B2L_EXT_TOKEN_CHUNK;
    lck_spin_lock(&b2l_ext_lock);
    unsigned before = handles ? b2l_ext_handle_capacity : b2l_ext_token_capacity;
    lck_spin_unlock(&b2l_ext_lock);
    if (before / width >= B2L_EXT_CHUNKS) return ENOSPC;
    size_t bytes = width * (handles ? sizeof(struct b2l_ext_handle_entry) : sizeof(struct b2l_ext_token_entry));
    void *chunk = kalloc_data(bytes, Z_WAITOK | Z_ZERO);
    if (!chunk) return ENOMEM;
    bool installed = false;
    lck_spin_lock(&b2l_ext_lock);
    if (handles && b2l_ext_handle_capacity == before) {
        b2l_ext_handle_chunks[before / width] = chunk;
        b2l_ext_handle_capacity += width;
        installed = true;
    } else if (!handles && b2l_ext_token_capacity == before) {
        b2l_ext_token_chunks[before / width] = chunk;
        b2l_ext_token_capacity += width;
        installed = true;
    }
    lck_spin_unlock(&b2l_ext_lock);
    if (!installed) kfree_data(chunk, bytes);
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

/* A slot is free again. */
static void
b2l_ext_clear_token(unsigned index)
{
    struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(index);
    if (t->spent) b2l_ext_spent--;
    memset(t, 0, sizeof(*t));
    if (index < b2l_ext_free_from) b2l_ext_free_from = index;
}

/* Nobody holds T and nobody is about to: it stays good, and may be taken over. */
static void
b2l_ext_spend_token(struct b2l_ext_token_entry *t)
{
    t->consumed = true;
    if (t->spent) return;
    t->spent = true;
    b2l_ext_spent++;
}

/* A slot for a new token, the capacity when there is none. */
static unsigned
b2l_ext_token_slot(bool take_spent)
{
    const unsigned capacity = B2L_EXT_TOKENS;
    while (b2l_ext_free_from < capacity && B2L_EXT_TOKEN_AT(b2l_ext_free_from).used) b2l_ext_free_from++;
    if (b2l_ext_free_from < capacity) return b2l_ext_free_from;
    if (!b2l_ext_spent || (!take_spent && b2l_ext_spent < B2L_EXT_SPENT)) return capacity;
    for (unsigned n = 0; n < capacity; n++) {
        const unsigned i = (b2l_ext_spent_from + n) % capacity;
        if (B2L_EXT_TOKEN_AT(i).spent) {
            b2l_ext_spent_from = i + 1;
            b2l_ext_clear_token(i);
            return i;
        }
    }
    return capacity;
}

/* The digits of a token after its prefix: the first four are its slot. */
static const char b2l_ext_digits[] = "0123456789abcdef";
_Static_assert(B2L_EXT_CHUNKS * B2L_EXT_TOKEN_CHUNK <= 65536, "a slot is four digits");

static void
b2l_ext_drop_handle(unsigned index, bool retire)
{
    struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(index);
    if (!h->used) return;
    struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(h->token_index);
    if (t->used && t->serial == h->serial && t->refs) {
        t->refs--;
        if (!t->refs && (retire || t->consumed)) b2l_ext_spend_token(t);
    }
    memset(h, 0, sizeof(*h));
}

static int
b2l_ext_issue(proc_t process, user_addr_t argument)
{
    struct b2l_ext_issue_args a;
    char class_name[96], path[B2L_EXT_PATH], token[B2L_EXT_TOKEN];
    uint8_t random[32];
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
    if (!class_id) {
        b2l_ext_issue_trace(process, class_name, a.type, a.flags, EINVAL);
        return EINVAL;
    }
    /* "...read-write", a container's, a group's; not "...read" nor "...readonly" */
    const bool reads = strnstr(class_name, "read", sizeof(class_name)) != NULL;
    bool writable = !reads || strnstr(class_name, "write", sizeof(class_name)) != NULL;
    path[0] = 0;
    if (a.type != B2L_EXT_GENERIC) error = copyinstr(a.resource, path, sizeof(path), &n);
    if (!error && a.type == B2L_EXT_FILE) {
        b2l_ext_tidy(path);
        /* Native tccd issues its file capabilities for "/". Keep the root
         * resource limited to those classes. */
        if (!b2l_ext_canonical(path) &&
            !(b2l_ext_root_class(class_id) && !strcmp(path, "/"))) error = EINVAL;
        /* Round 154: an app hands on only what it may touch itself (b2l_sandbox_fence.h). */
        if (!error && !B2L_EXT_MAY_ISSUE(process, path, writable)) error = EPERM;
    } else if (!error && a.type != B2L_EXT_GENERIC && !b2l_ext_name(path)) error = EINVAL;
    if (error) {
        b2l_ext_issue_trace(process, class_name, a.type, a.flags, error);
        return error;
    }
    uint64_t target;
    error = b2l_ext_target(&a, &target);
    if (error) {
        b2l_ext_issue_trace(process, class_name, a.type, a.flags, error);
        return error;
    }
    uint64_t issuer = proc_uniqueid(process);
    read_random(random, sizeof(random));
    memcpy(token, "b2l-dev-", 8);
    for (unsigned i = 0; i < sizeof(random); i++) {
        token[8 + 2 * i] = b2l_ext_digits[random[i] >> 4];
        token[9 + 2 * i] = b2l_ext_digits[random[i] & 15];
    }
    token[72] = 0;
    unsigned slot;
    uint64_t serial = 0;
    bool take_spent = false;
retry_issue:
    lck_spin_lock(&b2l_ext_lock);
    slot = b2l_ext_token_slot(take_spent);
    if (slot != B2L_EXT_TOKENS) {
        /* its slot among the digits: no other token has the same, and consume finds it at once */
        for (unsigned i = 0; i < 4; i++) token[8 + i] = b2l_ext_digits[(slot >> (12 - 4 * i)) & 15];
        struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(slot);
        serial = ++b2l_ext_serial;
        if (!serial) serial = ++b2l_ext_serial;
        t->issuer = issuer; t->target = target; t->serial = serial;
        t->used = true; t->writable = writable; t->class_id = class_id;
        t->type = (uint32_t)a.type;
        memcpy(t->token, token, sizeof(token));
        memcpy(t->path, path, strlen(path) + 1);
    }
    bool full = slot == B2L_EXT_TOKENS;
    lck_spin_unlock(&b2l_ext_lock);
    if (full) {
        if (take_spent) error = ENOSPC;
        else if ((error = b2l_ext_grow(false)) != 0) {
            lck_spin_lock(&b2l_ext_lock);
            take_spent = b2l_ext_spent != 0;    /* no room: a spent one, however few they are */
            lck_spin_unlock(&b2l_ext_lock);
            if (take_spent) error = 0;
        }
        if (!error) goto retry_issue;
        b2l_ext_issue_trace(process, class_name, a.type, a.flags, error);
        return error;
    }
    error = copyout(token, a.token, sizeof(token));
    /* Exit notification can run between target lookup and publication.
     * Recheck after inserting the pending (not consumable) entry; a later
     * exit will see that entry, and an earlier exit is detected here. */
    if (!error && target) {
        uint64_t current_target = 0;
        error = b2l_ext_target(&a, &current_target);
        if (!error && current_target != target) error = ESRCH;
    }
    lck_spin_lock(&b2l_ext_lock);
    struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(slot);
    if (t->used && t->serial == serial) {
        if (error) b2l_ext_clear_token(slot);
        else t->ready = true;
    } else if (!error) error = ESRCH;
    lck_spin_unlock(&b2l_ext_lock);
    b2l_ext_issue_trace(process, class_name, a.type, a.flags, error);
    return error;
}

static int
b2l_ext_consume(proc_t process, user_addr_t argument)
{
    struct b2l_ext_consume_args a;
    char token[B2L_EXT_TOKEN];
    int error = copyin(argument, &a, sizeof(a));
    if (error) return error;
    if (!a.handle || a.length != sizeof(token) || !a.token) return EINVAL;
    error = copyin(a.token, token, sizeof(token));
    if (error) return error;
    if (token[72] || memcmp(token, "b2l-dev-", 8)) return EINVAL;
    for (unsigned i = 8; i < 72; i++) {
        if (!((token[i] >= '0' && token[i] <= '9') || (token[i] >= 'a' && token[i] <= 'f'))) return EINVAL;
    }
    unsigned named = 0;                 /* the slot it says it is in */
    for (unsigned i = 8; i < 12; i++) named = named << 4 | (unsigned)(token[i] <= '9' ? token[i] - '0' : token[i] - 'a' + 10);
    uint64_t owner = proc_uniqueid(process), handle;
    read_random(&handle, sizeof(handle));
    handle &= INT64_MAX;
    if (!handle) return EAGAIN;
    unsigned ti, hi;
    uint64_t serial = 0;
retry_consume:
    lck_spin_lock(&b2l_ext_lock);
    ti = B2L_EXT_TOKENS; hi = B2L_EXT_HANDLES;
    for (unsigned i = 0; i < B2L_EXT_HANDLES; i++) {
        if (B2L_EXT_HANDLE_AT(i).used && B2L_EXT_HANDLE_AT(i).handle == handle) {
            lck_spin_unlock(&b2l_ext_lock); return EAGAIN;
        }
        if (!B2L_EXT_HANDLE_AT(i).used && hi == B2L_EXT_HANDLES) hi = i;
    }
    if (named < B2L_EXT_TOKENS) {
        const struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(named);
        if (t->used && t->ready && !strcmp(t->token, token)) ti = named;
    }
    if (ti == B2L_EXT_TOKENS) error = ENOENT;
    else if (B2L_EXT_TOKEN_AT(ti).target && B2L_EXT_TOKEN_AT(ti).target != owner) error = EPERM;
    else if (hi == B2L_EXT_HANDLES) {
        lck_spin_unlock(&b2l_ext_lock);
        error = b2l_ext_grow(true);
        if (!error) goto retry_consume;
        return error;
    }
    else {
        struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(ti);
        serial = t->serial; t->refs++;
        if (t->spent) { t->spent = false; b2l_ext_spent--; }
        B2L_EXT_HANDLE_AT(hi) = (struct b2l_ext_handle_entry){handle, owner, serial, ti, true, false};
    }
    lck_spin_unlock(&b2l_ext_lock);
    if (error) return error;
    error = copyout(&handle, a.handle, sizeof(handle));
    lck_spin_lock(&b2l_ext_lock);
    struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(hi);
    if (h->used && h->handle == handle && h->serial == serial) {
        if (error) b2l_ext_drop_handle(hi, false);
        else {
            h->ready = true;
            B2L_EXT_TOKEN_AT(h->token_index).consumed = true;
        }
    } else if (!error) error = ESRCH;
    lck_spin_unlock(&b2l_ext_lock);
    return error;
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
    uint64_t owner = proc_uniqueid(process);
    error = ENOENT;
    lck_spin_lock(&b2l_ext_lock);
    for (unsigned i = 0; i < B2L_EXT_HANDLES; i++) {
        struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(i);
        if (!h->used || !h->ready || h->owner != owner) continue;
        struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(h->token_index);
        if (a.path && (t->type != B2L_EXT_FILE ||
            (!strcmp(path, "/") && !b2l_ext_root_class(t->class_id)))) continue;
        if ((a.handle && h->handle == a.handle) || (a.path && !strcmp(t->path, path))) {
            b2l_ext_drop_handle(i, true); error = 0;
            if (a.handle) break;
        }
    }
    lck_spin_unlock(&b2l_ext_lock);
    return error;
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
        const struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(h->token_index);
        reaches = t->used && t->serial == h->serial && t->type == B2L_EXT_FILE && (t->writable || !write) &&
            b2l_fence_given(path, t->path);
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
    uint64_t identity = proc_uniqueid(process);
    lck_spin_lock(&b2l_ext_lock);
    for (unsigned i = 0; i < B2L_EXT_HANDLES; i++) {
        struct b2l_ext_handle_entry *h = &B2L_EXT_HANDLE_AT(i);
        if (h->used && h->owner == identity) b2l_ext_drop_handle(i, true);
    }
    for (unsigned i = 0; i < B2L_EXT_TOKENS; i++) {
        struct b2l_ext_token_entry *t = &B2L_EXT_TOKEN_AT(i);
        if (!t->used) continue;
        if (t->target == identity) b2l_ext_clear_token(i);              /* nobody else may consume it */
        else if (!t->refs && t->issuer == identity) b2l_ext_spend_token(t);
    }
    lck_spin_unlock(&b2l_ext_lock);
}
