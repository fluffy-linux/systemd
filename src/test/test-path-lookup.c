/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include <stdlib.h>

#include "glob-util.h"
#include "log.h"
#include "mkdir.h"
#include "path-lookup.h"
#include "path-util.h"
#include "rm-rf.h"
#include "string-util.h"
#include "strv.h"
#include "tests.h"
#include "tmpfile-util.h"

static void test_paths_one(RuntimeScope scope) {
        _cleanup_(rm_rf_physical_and_freep) char *tmp = NULL;
        _cleanup_(lookup_paths_done) LookupPaths lp_without_env = {};
        _cleanup_(lookup_paths_done) LookupPaths lp_with_env = {};
        char *systemd_unit_path;

        assert_se(mkdtemp_malloc("/tmp/test-path-lookup.XXXXXXX", &tmp) >= 0);

        assert_se(unsetenv("SYSTEMD_UNIT_PATH") == 0);
        assert_se(lookup_paths_init(&lp_without_env, scope, 0, NULL) >= 0);
        assert_se(!strv_isempty(lp_without_env.search_path));
        lookup_paths_log(&lp_without_env);

        systemd_unit_path = strjoina(tmp, "/systemd-unit-path");
        assert_se(setenv("SYSTEMD_UNIT_PATH", systemd_unit_path, 1) == 0);
        assert_se(lookup_paths_init(&lp_with_env, scope, 0, NULL) == 0);
        assert_se(strv_length(lp_with_env.search_path) == 1);
        ASSERT_STREQ(lp_with_env.search_path[0], systemd_unit_path);
        lookup_paths_log(&lp_with_env);
        assert_se(strv_equal(lp_with_env.search_path, STRV_MAKE(systemd_unit_path)));
}

TEST(paths) {
        test_paths_one(RUNTIME_SCOPE_SYSTEM);
        test_paths_one(RUNTIME_SCOPE_USER);
        test_paths_one(RUNTIME_SCOPE_GLOBAL);
}

TEST(user_and_global_paths) {
        _cleanup_(lookup_paths_done) LookupPaths lp_global = {}, lp_user = {};
        char **u, **g;
        unsigned k = 0;

        assert_se(unsetenv("SYSTEMD_UNIT_PATH") == 0);
        assert_se(unsetenv("XDG_DATA_DIRS") == 0);
        assert_se(unsetenv("XDG_CONFIG_DIRS") == 0);

        assert_se(lookup_paths_init(&lp_global, RUNTIME_SCOPE_GLOBAL, 0, NULL) == 0);
        assert_se(lookup_paths_init(&lp_user, RUNTIME_SCOPE_USER, 0, NULL) == 0);
        g = lp_global.search_path;
        u = lp_user.search_path;

        /* Go over all entries in global search path, and verify
         * that they also exist in the user search path. Skip any
         * entries in user search path which don't exist in the global
         * one, but not vice versa. */
        STRV_FOREACH(p, g) {
                while (u[k] && !streq(*p, u[k])) {
                        log_info("+ %s", u[k]);
                        k++;
                }
                log_info("  %s", *p);
                assert_se(u[k]); /* If NULL, we didn't find a matching entry */
                k++;
        }
        STRV_FOREACH(p, u + k)
                log_info("+ %s", *p);
}

static void test_generator_binary_paths_one(RuntimeScope scope) {
        _cleanup_(rm_rf_physical_and_freep) char *tmp = NULL;
        _cleanup_strv_free_ char **gp_without_env = NULL;
        _cleanup_strv_free_ char **env_gp_without_env = NULL;
        _cleanup_strv_free_ char **gp_with_env = NULL;
        _cleanup_strv_free_ char **env_gp_with_env = NULL;
        char *systemd_generator_path = NULL;
        char *systemd_env_generator_path = NULL;

        assert_se(mkdtemp_malloc("/tmp/test-path-lookup.XXXXXXX", &tmp) >= 0);

        assert_se(unsetenv("SYSTEMD_GENERATOR_PATH") == 0);
        assert_se(unsetenv("SYSTEMD_ENVIRONMENT_GENERATOR_PATH") == 0);

        gp_without_env = generator_binary_paths(scope);
        env_gp_without_env = env_generator_binary_paths(scope);

        log_info("Generators dirs (%s):", runtime_scope_to_string(scope));
        STRV_FOREACH(dir, gp_without_env)
                log_info("        %s", *dir);

        log_info("Environment generators dirs (%s):", runtime_scope_to_string(scope));
        STRV_FOREACH(dir, env_gp_without_env)
                log_info("        %s", *dir);

        assert_se(!strv_isempty(gp_without_env));
        assert_se(!strv_isempty(env_gp_without_env));

        systemd_generator_path = strjoina(tmp, "/systemd-generator-path");
        systemd_env_generator_path = strjoina(tmp, "/systemd-environment-generator-path");
        assert_se(setenv("SYSTEMD_GENERATOR_PATH", systemd_generator_path, 1) == 0);
        assert_se(setenv("SYSTEMD_ENVIRONMENT_GENERATOR_PATH", systemd_env_generator_path, 1) == 0);

        gp_with_env = generator_binary_paths(scope);
        env_gp_with_env = env_generator_binary_paths(scope);

        log_info("Generators dirs (%s):", runtime_scope_to_string(scope));
        STRV_FOREACH(dir, gp_with_env)
                log_info("        %s", *dir);

        log_info("Environment generators dirs (%s):", runtime_scope_to_string(scope));
        STRV_FOREACH(dir, env_gp_with_env)
                log_info("        %s", *dir);

        assert_se(strv_equal(gp_with_env, STRV_MAKE(systemd_generator_path)));
        assert_se(strv_equal(env_gp_with_env, STRV_MAKE(systemd_env_generator_path)));
}

TEST(generator_binary_paths) {
        test_generator_binary_paths_one(RUNTIME_SCOPE_SYSTEM);
        test_generator_binary_paths_one(RUNTIME_SCOPE_USER);
}

TEST(fluffy_sw_unit_discovery) {
        _cleanup_(rm_rf_physical_and_freep) char *tmp = NULL;
        assert_se(mkdtemp_malloc("/tmp/test-fluffy-units-[1].XXXXXXX", &tmp) >= 0);
        _cleanup_free_ char *p1 = path_join(tmp, "sw/pkg1/lib/systemd/system");
        _cleanup_free_ char *p2 = path_join(tmp, "sw/pkg2/lib/systemd/system");
        assert_se(mkdir_p(p1, 0755) >= 0);
        assert_se(mkdir_p(p2, 0755) >= 0);

        _cleanup_free_ char *escaped_tmp = glob_escape(tmp);
        assert_se(escaped_tmp);
        _cleanup_free_ char *unit_pattern = path_join(escaped_tmp, "sw/*/lib/systemd/system");
        assert_se(setenv("SYSTEMD_UNIT_PATH", unit_pattern, 1) == 0);
        _cleanup_(lookup_paths_done) LookupPaths lp = {};
        assert_se(lookup_paths_init(&lp, RUNTIME_SCOPE_SYSTEM, 0, NULL) == 0);
        assert_se(strv_contains(lp.search_path, p1));
        assert_se(strv_contains(lp.search_path, p2));

        _cleanup_free_ char *missing_pattern = path_join(escaped_tmp, "sw/nonexistent_*/lib/systemd/system");
        assert_se(setenv("SYSTEMD_UNIT_PATH", missing_pattern, 1) == 0);
        _cleanup_(lookup_paths_done) LookupPaths lp_empty = {};
        assert_se(lookup_paths_init(&lp_empty, RUNTIME_SCOPE_SYSTEM, 0, NULL) == 0);
        assert_se(strv_isempty(lp_empty.search_path));
        assert_se(unsetenv("SYSTEMD_UNIT_PATH") == 0);

        /* Non-existent literal /etc/systemd/system under a [1]-bracketed root_dir must survive verbatim. */
        _cleanup_(lookup_paths_done) LookupPaths lp_root = {};
        assert_se(lookup_paths_init(&lp_root, RUNTIME_SCOPE_SYSTEM, LOOKUP_PATHS_EXCLUDE_GENERATED, tmp) == 0);
        _cleanup_free_ char *expected_etc = path_join(tmp, "etc/systemd/system");
        assert_se(strv_contains(lp_root.search_path, expected_etc));
}

TEST(fluffy_sw_generator_discovery) {
        _cleanup_(rm_rf_physical_and_freep) char *tmp = NULL;
        assert_se(mkdtemp_malloc("/tmp/test-fluffy-gen.XXXXXXX", &tmp) >= 0);
        _cleanup_free_ char *g1 = path_join(tmp, "sw/pkg1/lib/systemd/system-generators");
        assert_se(mkdir_p(g1, 0755) >= 0);

        _cleanup_free_ char *gen_pattern = path_join(tmp, "sw/*/lib/systemd/system-generators");
        assert_se(setenv("SYSTEMD_GENERATOR_PATH", gen_pattern, 1) == 0);
        _cleanup_strv_free_ char **gp = generator_binary_paths(RUNTIME_SCOPE_SYSTEM);
        assert_se(strv_contains(gp, g1));

        _cleanup_free_ char *missing_gen = path_join(tmp, "sw/nonexistent_*/lib/systemd/system-generators");
        assert_se(setenv("SYSTEMD_GENERATOR_PATH", missing_gen, 1) == 0);
        _cleanup_strv_free_ char **gp_empty = generator_binary_paths(RUNTIME_SCOPE_SYSTEM);
        assert_se(strv_isempty(gp_empty));
        assert_se(unsetenv("SYSTEMD_GENERATOR_PATH") == 0);
}

TEST(fluffy_user_data_dir) {
        ASSERT_TRUE(path_is_user_data_dir(USER_DATA_UNIT_DIR));
        ASSERT_FALSE(path_is_user_data_dir("/tmp"));
#ifdef VENDOR_PKG_PREFIX
        ASSERT_TRUE(path_is_user_data_dir(VENDOR_PKG_PREFIX "/pkg/lib/systemd/user"));
        ASSERT_TRUE(path_is_user_data_dir(VENDOR_PKG_PREFIX "/pkg/etc/systemd/user"));
        ASSERT_FALSE(path_is_user_data_dir(VENDOR_PKG_PREFIX "/pkg/sub/lib/systemd/user"));
#endif
}

DEFINE_TEST_MAIN(LOG_DEBUG);
