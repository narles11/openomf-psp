#include "resources/sgmanager.h"

#include "formats/chr.h"
#include "formats/error.h"
#include "game/utils/settings.h"
#include "resource_files.h"
#include "utils/allocator.h"
#include "utils/c_string_util.h"
#include "utils/log.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

// A save is replaced in steps, so that a complete one exists at every moment, even if the power goes out:
//  1. the new save is written to a .NEW file,
//  2. the current .CHR is renamed to .OLD,
//  3. .NEW is renamed to .CHR,
//  4. .OLD is removed.
// If a .CHR is missing but its .OLD is there, step 3 never happened: put the old save back.
static void recover_saves(void) {
    list old_list;
    list_create(&old_list);
    if(scan_save_directory(&old_list, "*.OLD")) {
        iterator it;
        list_iter_begin(&old_list, &it);
        path *old;
        foreach(it, old) {
            path save = *old;
            path_set_ext(&save, ".CHR");
            if(path_exists(&save)) {
                path_unlink(old);
            } else if(path_rename(old, &save)) {
                log_warn("Saving was interrupted earlier, restored the previous save %s", path_c(&save));
            } else {
                log_error("Unable to restore the previous save %s", path_c(old));
            }
        }
    }
    list_free(&old_list);
}

static int save_replacing(const sd_chr_file *chr, const path *save) {
    path new_save = *save;
    path old_save = *save;
    path_set_ext(&new_save, ".NEW");
    path_set_ext(&old_save, ".OLD");

    const int ret = sd_chr_save(chr, &new_save);
    if(ret != SD_SUCCESS) {
        path_unlink(&new_save);
        return ret;
    }

    const bool had_save = path_exists(save);
    if(had_save) {
        if(path_exists(&old_save)) {
            path_unlink(&old_save);
        }
        if(!path_rename(save, &old_save)) {
            log_error("Unable to rename %s: %s", path_c(save), strerror(errno));
            path_unlink(&new_save);
            return SD_FILE_WRITE_ERROR;
        }
    }
    if(!path_rename(&new_save, save)) {
        log_error("Unable to rename %s: %s", path_c(&new_save), strerror(errno));
        if(had_save && !path_rename(&old_save, save)) {
            log_error("Unable to rename %s: %s", path_c(&old_save), strerror(errno));
        }
        path_unlink(&new_save);
        return SD_FILE_WRITE_ERROR;
    }
    if(had_save) {
        path_unlink(&old_save);
    }
    return SD_SUCCESS;
}

int sg_count(void) {
    recover_saves();
    list dir_list;
    list_create(&dir_list);
    if(!scan_save_directory(&dir_list, "*.CHR")) {
        log_warn("Failed to scan savegame directory!");
    } else {
        log_info("Found %u saved games.", list_size(&dir_list));
    }
    const int size = list_size(&dir_list);
    list_free(&dir_list);
    return size;
}

list *sg_load_all(void) {
    recover_saves();
    const path savegame_path = get_save_directory();
    const char *dirname = path_c(&savegame_path);
    list dir_list;
    list_create(&dir_list);
    if(!scan_save_directory(&dir_list, "*.CHR")) {
        log_error("Failed to scan savegame directory %s!", dirname);
        return NULL;
    }
    log_debug("Found %u saved games", list_size(&dir_list));

    list *chr_list = omf_calloc(1, sizeof(list));
    list_create(chr_list);
    iterator it;
    list_iter_begin(&dir_list, &it);
    path *filename;
    foreach(it, filename) {
        sd_chr_file *chr = omf_calloc(1, sizeof(sd_chr_file));
        if(sg_load(chr, filename) == SD_SUCCESS) {
            list_append(chr_list, chr, sizeof(sd_chr_file));
            log_debug("Loaded %s", path_c(filename));
        } else {
            log_warn("Failed to load save %s", path_c(filename));
        }
        omf_free(chr);
    }

    list_free(&dir_list);
    return chr_list;
}

int sg_load(sd_chr_file *chr, const path *file_name) {
    sd_chr_create(chr);
    const int ret = sd_chr_load(chr, file_name);
    if(ret != SD_SUCCESS) {
        log_error("Loading savegame %s failed: %s", path_c(file_name), sd_get_error(ret));
    } else {
        log_info("Loaded savegame from %s", path_c(file_name));
    }
    return ret;
}

int sg_load_pilot(sd_chr_file *chr, const char *pilot_name) {
    recover_saves();
    path save = get_save_directory();
    path_append(&save, pilot_name);
    path_set_ext(&save, ".CHR");
    path_dossify_filename(&save);
    return sg_load(chr, &save);
}

int sg_save(sd_chr_file *chr) {
    path save = get_save_directory();
    path_append(&save, str_c(&chr->pilot.name));
    path_set_ext(&save, ".CHR");
    path_dossify_filename(&save);

    const int ret = save_replacing(chr, &save);
    if(ret != SD_SUCCESS) {
        log_error("Saving pilot %s to %s failed: %s", str_c(&chr->pilot.name), path_c(&save), strerror(errno));
    } else {
        log_info("Saved pilot %s to %s", str_c(&chr->pilot.name), path_c(&save));
        str stem;
        path_stem(&save, &stem);
        omf_free(settings_get()->tournament.last_name);
        settings_get()->tournament.last_name = omf_strdup(str_c(&stem));
        str_free(&stem);
        settings_save();
    }
    return ret;
}

int sg_delete(const char *pilot_name) {
    path save = get_save_directory();
    path_append(&save, pilot_name);
    path_set_ext(&save, ".CHR");
    path_dossify_filename(&save);

    // Remove any leftover backup first, or it would bring the pilot back.
    path old_save = save;
    path_set_ext(&old_save, ".OLD");
    if(path_exists(&old_save)) {
        path_unlink(&old_save);
    }

    const int ret = remove(path_c(&save));
    if(ret != 0) {
        log_error("Failed to delete %s: %s", path_c(&save), strerror(errno));
    } else {
        log_info("Removed %s", path_c(&save));
    }
    return ret;
}
