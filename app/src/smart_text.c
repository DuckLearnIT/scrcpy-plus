#include "smart_input.h"

#include <stdlib.h>
#include <string.h>

struct nfc_entry {
    uint32_t base;
    uint32_t mark;
    uint32_t composed;
};

static const struct nfc_entry nfc_table[] = {
#include "smart_nfc.inc"
};

// ---- text cleaning ------------------------------------------------------

static int
nfc_cmp(const void *a, const void *b) {
    const struct nfc_entry *x = a, *y = b;
    if (x->base != y->base) return x->base < y->base ? -1 : 1;
    if (x->mark != y->mark) return x->mark < y->mark ? -1 : 1;
    return 0;
}

static uint32_t
nfc_compose(uint32_t base, uint32_t mark) {
    struct nfc_entry key = {base, mark, 0};
    const struct nfc_entry *e = bsearch(&key, nfc_table,
                                        sizeof(nfc_table) / sizeof(*nfc_table),
                                        sizeof(*nfc_table), nfc_cmp);
    return e ? e->composed : 0;
}

// returns number of bytes consumed, 0 on invalid sequence
static size_t
utf8_decode(const unsigned char *s, uint32_t *cp) {
    if (s[0] < 0x80) { *cp = s[0]; return 1; }
    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        return 2;
    }
    if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80
            && (s[2] & 0xC0) == 0x80) {
        *cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        return 3;
    }
    if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80
            && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12)
            | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        return 4;
    }
    return 0;
}

static size_t
utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80) { out[0] = cp; return 1; }
    if (cp < 0x800) {
        out[0] = 0xC0 | (cp >> 6); out[1] = 0x80 | (cp & 0x3F); return 2;
    }
    if (cp < 0x10000) {
        out[0] = 0xE0 | (cp >> 12); out[1] = 0x80 | ((cp >> 6) & 0x3F);
        out[2] = 0x80 | (cp & 0x3F); return 3;
    }
    out[0] = 0xF0 | (cp >> 18); out[1] = 0x80 | ((cp >> 12) & 0x3F);
    out[2] = 0x80 | ((cp >> 6) & 0x3F); out[3] = 0x80 | (cp & 0x3F);
    return 4;
}

static bool
is_invisible(uint32_t cp) {
    return (cp >= 0x200B && cp <= 0x200D) || cp == 0x2060 || cp == 0xFEFF
        || cp == 0x00AD;
}

char *
sc_smart_clean_text(const char *text) {
    size_t len = strlen(text);
    // output is never longer than input (composition and removal only shrink,
    // CRLF -> LF shrinks, lone CR -> LF keeps the size)
    char *out = malloc(len + 1);
    if (!out) {
        return NULL;
    }

    size_t o = 0;
    uint32_t pending = 0; // last emitted code point, not yet written
    bool has_pending = false;

#define FLUSH() do { \
        if (has_pending) { o += utf8_encode(pending, out + o); \
                           has_pending = false; } \
    } while (0)

    const unsigned char *s = (const unsigned char *) text;
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        size_t n = utf8_decode(s + i, &cp);
        if (!n) {
            // invalid byte: copy as is
            FLUSH();
            out[o++] = s[i++];
            continue;
        }
        i += n;

        if (cp == '\r') {
            if (i < len && s[i] == '\n') {
                ++i;
            }
            cp = '\n';
        }
        if (is_invisible(cp)) {
            continue;
        }
        if (has_pending && cp >= 0x300 && cp <= 0x36F) {
            uint32_t c = nfc_compose(pending, cp);
            if (c) {
                pending = c;
                continue;
            }
        }
        FLUSH();
        pending = cp;
        has_pending = true;
    }
    FLUSH();
#undef FLUSH
    out[o] = '\0';
    return out;
}

// ---- profiles -----------------------------------------------------------

static const char *const chat_pkgs[] = {
    "com.zing.zalo", "com.facebook.orca", "org.telegram", "com.whatsapp",
    "com.viber.voip", "com.discord", "org.thoughtcrime.securesms",
};
static const char *const video_pkgs[] = {
    "com.ss.android.ugc", "com.zhiliaoapp.musically", "com.google.android.youtube",
    "com.facebook.katana", "com.instagram.android",
};
static const char *const browser_pkgs[] = {
    "com.android.chrome", "org.mozilla", "com.microsoft.emmx",
    "com.brave.browser", "com.sec.android.app.sbrowser",
};

static bool
has_prefix_in(const char *pkg, const char *const *list, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (!strncmp(pkg, list[i], strlen(list[i]))) {
            return true;
        }
    }
    return false;
}
#define IN(list) has_prefix_in(pkg, list, sizeof(list) / sizeof(*list))

enum sc_app_profile
sc_smart_profile_for_package(const char *pkg) {
    if (IN(chat_pkgs)) return SC_PROFILE_CHAT;
    if (IN(video_pkgs)) return SC_PROFILE_VIDEO;
    if (IN(browser_pkgs)) return SC_PROFILE_BROWSER;
    return SC_PROFILE_DEFAULT;
}

bool
sc_smart_parse_package(const char *line, char *out, size_t out_size) {
    const char *slash = strchr(line, '/');
    if (!slash) {
        return false;
    }
    const char *start = slash;
    while (start > line && start[-1] != ' ' && start[-1] != '{') {
        --start;
    }
    size_t n = slash - start;
    if (!n || n >= out_size) {
        return false;
    }
    memcpy(out, start, n);
    out[n] = '\0';
    return true;
}

