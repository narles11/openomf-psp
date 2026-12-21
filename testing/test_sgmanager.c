#include "common.h"
#include "formats/chr.h"
#include "formats/error.h"
#include "game/utils/settings.h"
#include "resources/resource_files.h"
#include "resources/resource_paths.h"
#include "resources/sgmanager.h"
#include "utils/allocator.h"
#include "utils/log.h"
#include "utils/path.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static path tmp_dir;
static path config_file;

static void set_env(const char *name, const char *value) {
#if defined(_WIN32) || defined(WIN32)
    _putenv_s(name, value); // SDL_setenv() does not change what getenv() returns here.
#else
    setenv(name, value, 1);
#endif
}

static path save_file(const char *name) {
    path p = get_save_directory();
    path_append(&p, name);
    return p;
}

static void write_text(const char *name, const char *text) {
    const path p = save_file(name);
    FILE *fp = fopen(path_c(&p), "wb");
    CU_ASSERT_PTR_NOT_NULL_FATAL(fp);
    fputs(text, fp);
    fclose(fp);
}

static bool exists(const char *name) {
    const path p = save_file(name);
    return path_exists(&p);
}

static bool has_text(const char *name, const char *text) {
    const path p = save_file(name);
    FILE *fp = fopen(path_c(&p), "rb");
    if(fp == NULL) {
        return false;
    }
    char buf[64] = {0};
    const size_t len = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    return len == strlen(text) && memcmp(buf, text, len) == 0;
}

static void remove_saves(void) {
    static const char *names[] = {"TEST.CHR", "TEST.OLD", "TEST.NEW"};
    for(int i = 0; i < 3; i++) {
        const path p = save_file(names[i]);
        if(path_is_directory(&p)) {
            path_rmdir(&p);
        } else if(path_exists(&p)) {
            path_unlink(&p);
        }
    }
}

static int save_test_pilot(void) {
    sd_chr_file chr;
    sd_chr_create(&chr);
    sd_pilot_create(&chr.pilot);
    str_set_c(&chr.pilot.name, "TEST");
    chr.photo = omf_calloc(1, sizeof(sd_sprite));
    sd_sprite_create(chr.photo);
    const int ret = sg_save(&chr);
    sd_pilot_free(&chr.pilot);
    sd_chr_free(&chr);
    return ret;
}

int sgmanager_suite_init(void) {
    log_init();
    if(!path_create_tmpdir(&tmp_dir)) {
        return 1;
    }
    set_env("OPENOMF_STATE_PATH", path_c(&tmp_dir));
    set_env("OPENOMF_CONFIG_PATH", path_c(&tmp_dir));
    // This fails without the game files, but the directory for saved games is set before those are looked up.
    resource_path_init();
    const path state = get_state_dir();
    if(strcmp(path_c(&state), path_c(&tmp_dir)) != 0) {
        return 1;
    }
    config_file = tmp_dir;
    path_append(&config_file, "openomf.conf");
    FILE *fp = fopen(path_c(&config_file), "wb");
    if(fp == NULL) {
        return 1;
    }
    fclose(fp);
    if(settings_init(path_c(&config_file)) != 0) {
        return 1;
    }
    settings_load();
    return 0;
}

int sgmanager_suite_free(void) {
    remove_saves();
    settings_free();
    const path save_dir = get_save_directory();
    path_rmdir(&save_dir);
    path_unlink(&config_file);
    path_rmdir(&tmp_dir);
    log_close();
    return 0;
}

void test_sg_save_replaces(void) {
    remove_saves();
    CU_ASSERT_EQUAL(save_test_pilot(), SD_SUCCESS);
    CU_ASSERT(exists("TEST.CHR"));

    write_text("TEST.CHR", "previous");
    write_text("TEST.OLD", "stale");
    write_text("TEST.NEW", "unfinished");
    CU_ASSERT_EQUAL(save_test_pilot(), SD_SUCCESS);
    CU_ASSERT(exists("TEST.CHR"));
    CU_ASSERT_FALSE(has_text("TEST.CHR", "previous"));
    CU_ASSERT_FALSE(has_text("TEST.CHR", "unfinished"));
    CU_ASSERT_FALSE(exists("TEST.OLD"));
    CU_ASSERT_FALSE(exists("TEST.NEW"));
}

void test_sg_save_failure_keeps_previous(void) {
    remove_saves();
    write_text("TEST.CHR", "previous");
    // A directory in the way makes writing the new save fail.
    const path blocker = save_file("TEST.NEW");
    CU_ASSERT_FATAL(path_mkdir(&blocker));
    CU_ASSERT_NOT_EQUAL(save_test_pilot(), SD_SUCCESS);
    CU_ASSERT(has_text("TEST.CHR", "previous"));
}

void test_sg_recovers_interrupted_save(void) {
    // Power lost while writing the new save.
    remove_saves();
    write_text("TEST.CHR", "previous");
    write_text("TEST.NEW", "unfinished");
    CU_ASSERT_EQUAL(sg_count(), 1);
    CU_ASSERT(has_text("TEST.CHR", "previous"));

    // Power lost between the two renames.
    remove_saves();
    write_text("TEST.OLD", "previous");
    write_text("TEST.NEW", "next");
    CU_ASSERT_EQUAL(sg_count(), 1);
    CU_ASSERT(has_text("TEST.CHR", "previous"));
    CU_ASSERT_FALSE(exists("TEST.OLD"));

    // Power lost before the backup was removed.
    remove_saves();
    write_text("TEST.CHR", "next");
    write_text("TEST.OLD", "previous");
    CU_ASSERT_EQUAL(sg_count(), 1);
    CU_ASSERT(has_text("TEST.CHR", "next"));
    CU_ASSERT_FALSE(exists("TEST.OLD"));
}

void test_sg_delete_removes_backup(void) {
    remove_saves();
    write_text("TEST.CHR", "current");
    write_text("TEST.OLD", "previous");
    CU_ASSERT_EQUAL(sg_delete("TEST"), 0);
    CU_ASSERT_EQUAL(sg_count(), 0);
}

void sgmanager_test_suite(CU_pSuite suite) {
    ADD_TEST("Saving replaces the previous save", test_sg_save_replaces);
    ADD_TEST("A failed save keeps the previous save", test_sg_save_failure_keeps_previous);
    ADD_TEST("An interrupted save is recovered", test_sg_recovers_interrupted_save);
    ADD_TEST("Deleting a save removes its backup", test_sg_delete_removes_backup);
}
