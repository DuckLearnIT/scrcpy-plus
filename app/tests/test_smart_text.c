#include "common.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "smart_input.h"

static void
check(const char *in, const char *expected) {
    char *out = sc_smart_clean_text(in);
    assert(out);
    if (strcmp(out, expected)) {
        fprintf(stderr, "FAIL: got [%s] expected [%s]\n", out, expected);
        abort();
    }
    free(out);
}

int main(int argc, char *argv[]) {
    (void) argc; (void) argv;

    check("a\r\nb\rc\nd", "a\nb\nc\nd");
    check("x\xE2\x80\x8By\xEF\xBB\xBFz", "xyz");
    // "Việt Nam" decomposed (e + U+0323 + U+0302, i, ...) -> NFC
    check("Vie\xCC\xA3\xCC\x82t Nam", "Vi\xE1\xBB\x87t Nam");
    // a + acute, o + horn + grave
    check("a\xCC\x81 o\xCC\x9B\xCC\x80", "\xC3\xA1 \xE1\xBB\x9D");
    // already NFC and plain ASCII untouched
    check("Vi\xE1\xBB\x87t Nam", "Vi\xE1\xBB\x87t Nam");
    check("", "");

    char pkg[64];
    assert(sc_smart_parse_package(
        "  mCurrentFocus=Window{1a2b u0 com.zing.zalo/com.zing.zalo.Main}\n",
        pkg, sizeof(pkg)));
    assert(!strcmp(pkg, "com.zing.zalo"));
    assert(!sc_smart_parse_package("mCurrentFocus=null", pkg, sizeof(pkg)));

    assert(sc_smart_profile_for_package("com.zing.zalo") == SC_PROFILE_CHAT);
    assert(sc_smart_profile_for_package("com.google.android.youtube")
           == SC_PROFILE_VIDEO);
    assert(sc_smart_profile_for_package("com.android.chrome")
           == SC_PROFILE_BROWSER);
    assert(sc_smart_profile_for_package("com.foo") == SC_PROFILE_DEFAULT);
    return 0;
}
