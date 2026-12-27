/* SPDX-License-Identifier: BSD-2-Clause
 * Round 154: what an app the phone's owner installed may touch. Only rules here: no kernel call, so a computer tries them all
 * (tests/test_fence.py). b2l_sandbox_fence.h asks them for every file such an app opens, makes, moves or deletes.
 *
 * Its own folder (its container) is its own. Of the rest of /private/var, where all that is personal lies, it reads the few
 * things iOS shows every app and writes nothing; what the system hands to it by a sandbox extension (a photograph the owner
 * picked, the folder of its group) is added by the caller. The system's volume is Apple's and has nothing personal.
 */
#ifndef B2L_FENCE_RULES_H
#define B2L_FENCE_RULES_H

/* A web page (WebKit's program for one) is watched until b2l_sandbox_fence.h, asked with the boot-arg b2l_fence_web, puts it inside. */
enum b2l_fence_kind { B2L_FENCE_NONE, B2L_FENCE_APP, B2L_FENCE_WATCHED, B2L_FENCE_WEB };
static inline bool
b2l_fence_inside(enum b2l_fence_kind kind)
{
    return kind == B2L_FENCE_APP || kind == B2L_FENCE_WEB;
}
enum b2l_fence_verdict {
    B2L_FENCE_OPEN,
    B2L_FENCE_NOTED,        /* let through, and said once: not known whether an app needs it */
    B2L_FENCE_SHUT
};
#define B2L_FENCE_ROOM 128u     /* "/private/var/mobile/Containers/Data/PluginKitPlugin/" and 36 more */

/* The kernel's own names of files begin with /private/var; programs say /var. */
static inline const char *
b2l_fence_plain(const char *path)
{
    return strncmp(path, "/private/", 9) == 0 ? path + 8 : path;
}

/* PATH is DIR or lies in it. DIR has no slash at its end. */
static inline bool
b2l_fence_in(const char *path, const char *dir)
{
    const size_t n = strlen(dir);
    return n != 0 && strncmp(path, dir, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

/* "WHERE/" and a UUID: the length of it all in PATH, 0 if it is something else. */
static inline size_t
b2l_fence_uuid_dir(const char *path, const char *where)
{
    const size_t n = strlen(where);
    if (strncmp(path, where, n) != 0) return 0;
    for (unsigned i = 0; i < 36; i++) {
        const char c = path[n + i];
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return path[n + 36] == '\0' || path[n + 36] == '/' ? n + 36 : 0;
}

/* The app's own folder in PATH, which launchd or its launcher names: copied to HOME, or false. */
static inline bool
b2l_fence_home_of(const char *path, char home[B2L_FENCE_ROOM])
{
    static const char *const where[] = {
        "/var/mobile/Containers/Data/Application/", "/var/mobile/Containers/Data/PluginKitPlugin/",
    };
    path = b2l_fence_plain(path);
    for (unsigned i = 0; i < sizeof(where) / sizeof(where[0]); i++) {
        const size_t n = b2l_fence_uuid_dir(path, where[i]);
        if (n != 0 && path[n] == '\0' && n < B2L_FENCE_ROOM) {
            memcpy(home, path, n + 1);
            return true;
        }
    }
    return false;
}

/* The folder installd put it in, from the path of its program (or of an extension's inside it). */
static inline bool
b2l_fence_bundle_of(const char *path, char bundle[B2L_FENCE_ROOM])
{
    path = b2l_fence_plain(path);
    const size_t n = b2l_fence_uuid_dir(path, "/var/containers/Bundle/Application/");
    if (n == 0 || n >= B2L_FENCE_ROOM) return false;
    memcpy(bundle, path, n);
    bundle[n] = '\0';
    return true;
}

/* What of /private/var is read, the first that fits. What fits none is let through and said. */
static const struct { const char *where; enum b2l_fence_verdict read; } b2l_fence_places[] = {
    /* what iOS itself reads inside an app */
    { "/var/mobile/Library/Preferences/.GlobalPreferences.plist", B2L_FENCE_OPEN },
    { "/var/mobile/Library/Preferences/.GlobalPreferences_m.plist", B2L_FENCE_OPEN },
    { "/var/mobile/Library/Preferences/com.apple.Accessibility.plist", B2L_FENCE_OPEN },   /* larger text, less motion */
    { "/var/mobile/Library/UserConfigurationProfiles", B2L_FENCE_OPEN },
    { "/var/mobile/Library/Carrier Bundles", B2L_FENCE_OPEN },
    { "/var/mobile/Library/Caches/com.apple.keyboards", B2L_FENCE_OPEN },
    { "/var/mobile/Library/Caches/b2l-mesa-cache", B2L_FENCE_OPEN },    /* our compiled shaders */
    { "/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache", B2L_FENCE_OPEN },
    { "/var/containers/Shared/SystemGroup/systemgroup.com.apple.configurationprofiles", B2L_FENCE_OPEN },
    { "/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache", B2L_FENCE_OPEN },
    { "/var/MobileAsset", B2L_FENCE_OPEN },                             /* fonts, voices, dictionaries */
    { "/var/staged_system_apps", B2L_FENCE_OPEN },                      /* iOS's own apps */
    { "/var/db/timezone", B2L_FENCE_OPEN },
    { "/var/db/os_eligibility", B2L_FENCE_OPEN },
    { "/var/db/eligibilityd", B2L_FENCE_OPEN },
    { "/var/Managed Preferences/mobile/.GlobalPreferences.plist", B2L_FENCE_OPEN },
    { "/var/run", B2L_FENCE_OPEN },                                     /* the sockets of syslog and of the names' service */
    /* the owner's: photographs, messages, contacts, Safari, the other apps' folders */
    { "/var/mobile", B2L_FENCE_SHUT },
    { "/var/containers/Bundle", B2L_FENCE_SHUT },
    { "/var/containers/Data", B2L_FENCE_SHUT },
    /* the system's secrets, and what others leave behind */
    { "/var/Keychains", B2L_FENCE_SHUT }, { "/var/keybags", B2L_FENCE_SHUT }, { "/var/protected", B2L_FENCE_SHUT },
    { "/var/root", B2L_FENCE_SHUT }, { "/var/wireless", B2L_FENCE_SHUT }, { "/var/networkd", B2L_FENCE_SHUT },
    { "/var/preferences", B2L_FENCE_SHUT }, { "/var/Managed Preferences", B2L_FENCE_SHUT },
    { "/var/MobileDevice", B2L_FENCE_SHUT }, { "/var/installd", B2L_FENCE_SHUT }, { "/var/tmp", B2L_FENCE_SHUT },
    { "/var/log", B2L_FENCE_SHUT }, { "/var/logs", B2L_FENCE_SHUT }, { "/var/vm", B2L_FENCE_SHUT },
    { "/var/db/diagnostics", B2L_FENCE_SHUT }, { "/var/db/uuidtext", B2L_FENCE_SHUT },
    { "/var/hakios", B2L_FENCE_SHUT }, { "/var/.b2l-system-volume", B2L_FENCE_SHUT },
    { "/var/dirs_cleaner", B2L_FENCE_SHUT },
};

/* The devices every program may have. Not the cameras', the microphones', the satellites': those are for iOS's services,
 * which ask the owner first, and the kernel makes them readable by all (0666) because the services are not root. */
static inline bool
b2l_fence_device(const char *name)
{
    static const char *const all[] = {
        "null", "zero", "random", "urandom", "dtracehelper", "console", "tty", "ptmx", "stdin", "stdout", "stderr", "fd",
    };
    for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (b2l_fence_in(name, all[i])) return true;
    }
    return strncmp(name, "ttys", 4) == 0;
}

/*
 * May an app touch PATH, the kernel's whole name of a file, to WRITE (make, change, move, delete) or only to read it?
 * HOME and BUNDLE: its own folders, without /private; HOME is empty when nobody has told which it is.
 */
static inline enum b2l_fence_verdict
b2l_fence_rule(const char *path, bool write, const char *home, const char *bundle)
{
    path = b2l_fence_plain(path);
    if (strncmp(path, "/dev/", 5) == 0) return b2l_fence_device(path + 5) ? B2L_FENCE_OPEN : B2L_FENCE_SHUT;
    if (!b2l_fence_in(path, "/var")) return B2L_FENCE_OPEN;     /* the system's volume: the permissions decide */
    if (b2l_fence_in(path, home)) {
        if (!write) return B2L_FENCE_OPEN;
        /* neither the folder itself nor the label by which iOS knows whose it is */
        const char *rest = path + strlen(home);
        return rest[0] == '\0' || strncmp(rest, "/.com.apple.mobile_container_manager", 36) == 0 ? B2L_FENCE_SHUT : B2L_FENCE_OPEN;
    }
    /* A folder of an app's, and not known whether its own: rather a neighbour's than none. */
    if (home[0] == '\0' && b2l_fence_in(path, "/var/mobile/Containers/Data")) return B2L_FENCE_NOTED;
    if (write) return B2L_FENCE_SHUT;
    if (b2l_fence_in(path, bundle)) return B2L_FENCE_OPEN;
    for (unsigned i = 0; i < sizeof(b2l_fence_places) / sizeof(b2l_fence_places[0]); i++) {
        if (b2l_fence_in(path, b2l_fence_places[i].where)) return b2l_fence_places[i].read;
    }
    return B2L_FENCE_NOTED;
}

/* One path is what a sandbox extension names, or lies in it. */
static inline bool
b2l_fence_given(const char *path, const char *given)
{
    given = b2l_fence_plain(given);
    return given[0] == '/' && given[1] != '\0' && b2l_fence_in(b2l_fence_plain(path), given);
}

/* PATH as the log may say it: the folder, no file of the owner's, no identifier. */
static inline void
b2l_fence_said(const char *path, char *out, size_t room)
{
    unsigned depth = 0, most = 3;
    size_t n = 0;
    path = b2l_fence_plain(path);
    if (b2l_fence_in(path, "/var/mobile")) most = b2l_fence_in(path, "/var/mobile/Library") ? 5 : 3;
    while (*path != '\0' && depth < most) {
        const char *end = path + 1;
        while (*end != '\0' && *end != '/') end++;
        const size_t part = (size_t)(end - path);
        const bool plain = part <= 48;
        if (n + (plain ? part : 4) + 1 > room) break;
        unsigned dashes = 0;
        for (const char *p = path; p < end; p++) dashes += *p == '-';
        if (!plain || (part == 37 && dashes == 4)) {
            memcpy(out + n, "/<>", 3);
            n += 3;
        } else {
            memcpy(out + n, path, part);
            n += part;
        }
        path = end;
        depth++;
    }
    out[n < room ? n : room - 1] = '\0';
}

/* What a service asks the kernel about an app (sandbox_check): the operation's name, as far as files go. */
static inline bool
b2l_fence_file_question(const char *operation, bool *write)
{
    if (strncmp(operation, "file-read", 9) == 0) {
        *write = false;
        /* that a file is there may be known, as by stat() */
        return strncmp(operation + 9, "-metadata", 9) != 0;
    }
    *write = true;
    return strncmp(operation, "file-write", 10) == 0;
}

/* May an app change the settings DOMAIN? Its own, its extensions' and its groups'. */
static inline bool
b2l_fence_own_domain(const char *domain, const char *identifier)
{
    const size_t n = strlen(identifier);
    if (strncmp(domain, "group.", 6) == 0) return true;
    return n != 0 && strncmp(domain, identifier, n) == 0 && (domain[n] == '\0' || domain[n] == '.');
}
#endif /* B2L_FENCE_RULES_H */
