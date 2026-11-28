/* SPDX-License-Identifier: LGPL-2.1-or-later */

/* Tests vconsole-setup.c's own functions: it is included whole, with its
 * main() renamed. */
int vconsole_setup_main(int argc, char *argv[]);
#define main vconsole_setup_main
#include "vconsole-setup.c"
#undef main

#include <sys/stat.h>

#include "rm-rf.h"
#include "tests.h"
#include "tmpfile-util.h"

/* Writes the arguments it is given, one per line, to "args" beside itself. */
static const char fake_tool[] =
        "#!/sw/bash/bin/bash\n"
        "printf '%s\\n' \"$@\" >\"${0%/*}/args\"\n";

TEST(kbd_tools_from_path) {
        _cleanup_(rm_rf_physical_and_freep) char *t = NULL;
        _cleanup_free_ char *saved_path = NULL, *argsfile = NULL, *args = NULL;
        _cleanup_close_ int fd = -EBADF;
        Context c = {
                .keymap = (char*) "us",
                .font = (char*) "lat0-16",
        };

        if (is_path(KBD_LOADKEYS) || is_path(KBD_SETFONT))
                return (void) log_tests_skipped("loadkeys and setfont are configured with paths");

        ASSERT_OK(mkdtemp_malloc("/tmp/test-vconsole-setup.XXXXXX", &t));
        const char *e = getenv("PATH");
        if (e)
                ASSERT_NOT_NULL(saved_path = strdup(e));
        ASSERT_OK_ERRNO(setenv("PATH", t, /* overwrite= */ true));
        ASSERT_OK(fd = open("/dev/null", O_RDWR|O_CLOEXEC));

        /* Neither tool in PATH: both steps are skipped. */
        ASSERT_OK_ZERO(keyboard_load_and_wait("/dev/tty1", &c, /* utf8= */ true));
        ASSERT_OK_ZERO(font_load_and_wait(fd, "/dev/tty1", &c));

        FOREACH_STRING(tool, KBD_LOADKEYS, KBD_SETFONT) {
                _cleanup_free_ char *p = path_join(t, tool);
                ASSERT_NOT_NULL(p);
                ASSERT_OK(write_string_file(p, fake_tool, WRITE_STRING_FILE_CREATE|WRITE_STRING_FILE_AVOID_NEWLINE));
                ASSERT_OK_ERRNO(chmod(p, 0755));
        }

        /* Found in PATH, loadkeys runs with the keymap... */
        ASSERT_OK_POSITIVE(keyboard_load_and_wait("/dev/tty1", &c, /* utf8= */ true));
        ASSERT_NOT_NULL(argsfile = path_join(t, "args"));
        ASSERT_OK(read_full_file(argsfile, &args, /* ret_size= */ NULL));
        ASSERT_STREQ(args, "-q\n-C\n/dev/tty1\n-u\nus\n");

        /* ... and setfont is found too, though /dev/null has no font to set. */
        ASSERT_OK_ZERO(font_load_and_wait(fd, "/dev/tty1", &c));

        if (saved_path)
                ASSERT_OK_ERRNO(setenv("PATH", saved_path, /* overwrite= */ true));
        else
                ASSERT_OK_ERRNO(unsetenv("PATH"));
}

DEFINE_TEST_MAIN(LOG_DEBUG);
