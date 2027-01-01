/*
 * utils/utils.c - platform specific implementation for utils
 * Copyright (C) 2022-2026 H. Thevindu J. Wijesekera
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#define _FILE_OFFSET_BITS 64

#ifdef DEBUG_MODE
#define __STDC_FORMAT_MACROS
#include <inttypes.h>
#endif

#include <dirent.h>
#include <fcntl.h>
#include <globals.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utils/list_utils.h>
#include <utils/utils.h>
#if defined(__linux__) && HEADLESS != 1
#include <X11/Xmu/Atoms.h>
#include <utils/linux_status_icon.h>
#include <xclip/xclip.h>
#include <xscreenshot/xscreenshot.h>
#endif
#if defined(__linux__) || defined(__APPLE__)
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 500
#endif
#define __USE_XOPEN_EXTENDED
#include <ftw.h>
#include <pwd.h>
#include <time.h>
#endif
#ifdef _WIN32
#include <direct.h>
#include <shlobj.h>
#include <userenv.h>
#include <utils/win_image.h>
#include <utils/win_load_lib.h>
#include <windows.h>
#endif

#define MAX(x, y) (x > y ? x : y)

#define MAX_RECURSE_DEPTH 256

#if defined(__linux__) || defined(__APPLE__)

#define TEMP_FILE "/tmp/clipshare-copied"

static inline int8_t hex2char(char h);
static int url_decode(char *, uint32_t *len_p);
#elif defined(_WIN32)
static wchar_t *temp_file = NULL;

static int utf8_to_wchar_str(const char *utf8str, wchar_t **wstr_p, uint32_t *wlen_p);
static inline void _wappend(list2 *lst, const wchar_t *wstr);
static inline BOOL OpenClipboardWrapper(HWND hwnd);
#endif
static inline int milli_sleep(unsigned int millis);

int snprintf_check(char *dest, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(dest, size, fmt, ap);
    va_end(ap);
    return (ret < 0 || ret >= (long)size);
}

#ifdef _WIN32
static inline int milli_sleep(unsigned int millis) {
    Sleep(millis);
    return 0;
}
#else
static inline int milli_sleep(unsigned int millis) {
    struct timespec interval = {.tv_sec = 0, .tv_nsec = (long)millis * 1000000L};
    return nanosleep(&interval, NULL);
}
#endif

void error(const char *msg) {
    if (!error_log_file) return;
#ifdef DEBUG_MODE
    fprintf(stderr, "%s\n", msg);
#endif
    FILE *f = open_file(error_log_file, "a");
    // retry with delays if failed
    for (unsigned int i = 0; i < 4; i++) {
        unsigned int interval = 1 + (i * 50);
        if (f != NULL || milli_sleep(interval)) break;
        f = open_file(error_log_file, "a");
    }
    if (f) {
        fprintf(f, "%s\n", msg);
        fclose(f);
#if defined(__linux__) || defined(__APPLE__)
        chmod(error_log_file, S_IWUSR | S_IWGRP | S_IWOTH | S_IRUSR | S_IRGRP | S_IROTH);
#endif
    }
}

void error_exit(const char *msg) {
    error(msg);
    exit(EXIT_FAILURE);
}

#if defined(__linux__) && (HEADLESS != 1)
typedef struct _DisplayRec {
    struct _DisplayRec *next;
    Display *dpy;
    Atom atom;
} DisplayRec;

struct _AtomRec {
    _Xconst char *name;
    DisplayRec *head;
};

static void freeAtomPtr(AtomPtr atomPtr) {
    if (atomPtr) {
        DisplayRec *next = atomPtr->head;
        atomPtr->head = NULL;
        while (next) {
            DisplayRec *tmp = next->next;
            XtFree((char *)(next));
            next = tmp;
        }
    }
}
#endif

void cleanup(void) {
#ifdef DEBUG_MODE
    puts("Cleaning up resources before exit");
#endif
    if (error_log_file) {
        free(error_log_file);
        error_log_file = NULL;
    }
    if (cwd) {
        free(cwd);
        cwd = NULL;
    }
    clear_config(&configuration);
#ifdef __linux__
#if HEADLESS != 1
#ifndef NO_STATUS_ICON
    cleanup_status_icon();
#endif
    if (_XA_CLIPBOARD) freeAtomPtr(_XA_CLIPBOARD);
    if (_XA_UTF8_STRING) freeAtomPtr(_XA_UTF8_STRING);
#endif
#elif defined(_WIN32)
    WSACleanup();
    if (temp_file) {
        free(temp_file);
        temp_file = NULL;
    }
#ifdef _WIN64
    cleanup_libs();
#endif
#endif
}

void *realloc_or_free(void *ptr, size_t size) {
    void *tmp = realloc(ptr, size);
    if (!tmp) {
        if (ptr) free(ptr);
        error("realloc failed");
    }
    return tmp;
}

int file_exists(const char *file_name) {
    if (file_name[0] == 0) return 0;  // empty path
    int f_ok;
#if defined(__linux__) || defined(__APPLE__)
    f_ok = access(file_name, F_OK);
#elif defined(_WIN32)
    wchar_t *wfname;
    if (utf8_to_wchar_str(file_name, &wfname, NULL) != EXIT_SUCCESS) return -1;
    f_ok = _waccess(wfname, F_OK);
    free(wfname);
#endif
    return f_ok == 0;
}

int64_t get_file_size(FILE *fp) {
    struct stat statbuf;
    if (fstat(fileno(fp), &statbuf)) {
#ifdef DEBUG_MODE
        puts("fstat failed");
#endif
        return -1;
    }
    if (!S_ISREG(statbuf.st_mode)) {
#ifdef DEBUG_MODE
        puts("not a file");
#endif
        return -1;
    }
    fseeko(fp, 0L, SEEK_END);
    int64_t file_size = ftello(fp);
    rewind(fp);
    return file_size;
}

int is_directory(const char *path, int follow_symlinks) {
    if (path[0] == 0) {  // empty path
        return -1;
    }
    int stat_result;
#if defined(__linux__) || defined(__APPLE__)
    struct stat sb;
    if (follow_symlinks) {
        stat_result = stat(path, &sb);
    } else {
        stat_result = lstat(path, &sb);
    }
#elif defined(_WIN32)
    (void)follow_symlinks;
    struct _stat64 sb;
    wchar_t *wpath;
    if (utf8_to_wchar_str(path, &wpath, NULL) != EXIT_SUCCESS) {
        return -1;
    }
    if (wpath[1] == L':' && wpath[2] == 0) {
        wpath = realloc_or_free(wpath, 4 * sizeof(wchar_t));
        if (!wpath) {
            return -1;
        }
        wpath[2] = L'\\';
        wpath[3] = 0;
    }
    stat_result = _wstat64(wpath, &sb);
    free(wpath);
#endif
    if (stat_result != 0) {
        return -1;
    }
    if (S_ISDIR(sb.st_mode)) {
        return 1;
    } else {
        return 0;
    }
}

#if defined(__linux__) && HEADLESS != 1 || defined(_WIN32)

void png_mem_write_data(png_structp png_ptr, png_bytep data, png_size_t length) {
    struct mem_file *p = (struct mem_file *)png_get_io_ptr(png_ptr);
    size_t nsize = p->size + length;

    /* allocate or grow buffer */
    if (p->buffer == NULL) {
        p->capacity = MAX(length, 1024);
        p->buffer = malloc(p->capacity);
    } else if (nsize > p->capacity) {
        p->capacity *= 2;
        p->capacity = MAX(nsize, p->capacity);
        p->buffer = realloc_or_free(p->buffer, p->capacity);
    }

    if (!p->buffer) png_error(png_ptr, "Write Error");

    /* copy new bytes to end of buffer */
    memcpy(p->buffer + p->size, data, length);
    p->size += length;
}

#endif

#ifdef _WIN32
/*
 * Allocate the required capacity for the string with EOL=CRLF including the terminating '\0'.
 * Assign the realloced string to *str_p and the length after conversion to *len_p without the terminating '\0'.
 * Returns 0 if all LF are preceded by CR (i.e. no conversion needed).
 * Returns 1 if conversion is needed and it will increase the length.
 * Returns -1 if realloc failed, and free() the *str_p.
 */
static inline int _realloc_for_crlf(char **str_p, size_t *len_p) {
    char *str = *str_p;
    size_t increase = 0;
    size_t ind;
    for (ind = 0; str[ind]; ind++) {
        if (str[ind] == '\n' && (ind == 0 || str[ind - 1] != '\r')) {
            // needs increasing
            increase++;
        }
    }
    if (!increase) {
        *len_p = ind;
        return 0;
    }
    uint64_t req_len = (uint64_t)ind + increase;
    if (req_len >= 0xFFFFFFFFUL) {
        free(str);
        error("realloc size too large");
        return -1;
    }
    *str_p = realloc_or_free(str, (size_t)req_len + 1);  // +1 for terminating '\0'
    if (!*str_p) return -1;
    *len_p = (size_t)req_len;
    return 1;
}

static inline void _convert_to_crlf(char *str, size_t new_len) {
    // converting to CRLF expands string. Therefore, start from the end to avoid overwriting
    size_t new_ind = new_len - 1;
    str[new_len] = 0;  // terminating '\0'
    for (size_t cur_ind = strnlen(str, new_len + 1) - 1;; cur_ind--) {
        char c = str[cur_ind];
        str[new_ind--] = c;
        if (c == '\n' && (cur_ind == 0 || str[cur_ind - 1] != '\r')) {
            // add the missing \r before \n
            str[new_ind--] = '\r';
        }
        if (cur_ind == 0) break;
    }
}
#endif

static inline int64_t _convert_to_lf(char *str) {
    // converting to CRLF shrinks string. Therefore, start from the begining to avoid overwriting
    const char *old_ptr = str;
    char *new_ptr = str;
    char c;
    while ((c = *old_ptr)) {
        old_ptr++;
        if (c != '\r' || *old_ptr != '\n') {
            *new_ptr = c;
            new_ptr++;
        }
    }
    *new_ptr = '\0';
    return new_ptr - str;
}

int64_t convert_eol(char **str_p, int force_lf) {
#ifdef _WIN32
    if (!force_lf) {  // convert to CRLF
        size_t new_len;
        // realloc if available capacity is not enough
        int status = _realloc_for_crlf(str_p, &new_len);
        if (status == 0) {  // no conversion needed
            return (int64_t)new_len;
        }
        if (status < 0 || !*str_p) {  // realloc failed
            return -1;
        }
        _convert_to_crlf(*str_p, new_len);
        return (int64_t)new_len;
    }
#else
    (void)force_lf;
#endif
    return _convert_to_lf(*str_p);
}

#if PROTOCOL_MIN <= 1

#if defined(__linux__) || defined(__APPLE__)

list2 *get_copied_files(void) {
    int offset = 0;
    char *fnames = get_copied_files_as_str(&offset);
    if (!fnames) {
        return NULL;
    }
    char *file_path = fnames + offset;

    size_t file_cnt = 1;
    for (char *ptr = file_path; *ptr; ptr++) {
        if (*ptr == '\n') {
            file_cnt++;
            *ptr = 0;
        }
    }
    if (file_cnt >= 0xFFFFFFFFUL) {
        free(fnames);
        return NULL;
    }

    list2 *lst = init_list((uint32_t)file_cnt);
    if (!lst) {
        free(fnames);
        return NULL;
    }
    char *fname = file_path;
    for (size_t i = 0; i < file_cnt; i++) {
        size_t off = strnlen(fname, MAX_FILE_NAME_LEN) + 1;
        if (url_decode(fname, NULL) != EXIT_SUCCESS) break;

        struct stat statbuf;
        if (stat(fname, &statbuf)) {
#ifdef DEBUG_MODE
            puts("stat failed");
#endif
            fname += off;
            continue;
        }
        if (!S_ISREG(statbuf.st_mode)) {
#ifdef DEBUG_MODE
            printf("not a file : %s\n", fname);
#endif
            fname += off;
            continue;
        }
        append(lst, strdup(fname));
        fname += off;
    }
    free(fnames);
    return lst;
}

#elif defined(_WIN32)

static inline BOOL OpenClipboardWrapper(HWND hwnd) {
    BOOL res = OpenClipboard(hwnd);
    if (res) {
        return res;
    }
    Sleep(20);  // retry after a short delay
    return OpenClipboard(hwnd);
}

list2 *get_copied_files(void) {
    if (!OpenClipboardWrapper(NULL)) {
        return NULL;
    }
    if (!IsClipboardFormatAvailable(CF_HDROP)) {
        CloseClipboard();
        return NULL;
    }
    HGLOBAL hGlobal = (HGLOBAL)GetClipboardData(CF_HDROP);
    if (!hGlobal) {
        CloseClipboard();
        return NULL;
    }
    HDROP hDrop = (HDROP)GlobalLock(hGlobal);
    if (!hDrop) {
        CloseClipboard();
        return NULL;
    }

    size_t file_cnt = DragQueryFileW(hDrop, (UINT)(-1), NULL, MAX_PATH);

    if (file_cnt <= 0 || file_cnt >= 0xFFFFFFFFUL) {
        GlobalUnlock(hGlobal);
        CloseClipboard();
        return NULL;
    }
    list2 *lst = init_list((uint32_t)file_cnt);
    if (!lst) {
        GlobalUnlock(hGlobal);
        CloseClipboard();
        return NULL;
    }

    wchar_t fileName[MAX_PATH + 1];
    for (size_t i = 0; i < file_cnt; i++) {
        fileName[0] = '\0';
        DragQueryFileW(hDrop, (UINT)i, fileName, MAX_PATH);
        DWORD attr = GetFileAttributesW(fileName);
        DWORD dontWant =
            FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE;
        if (attr & dontWant) {
#ifdef DEBUG_MODE
            wprintf(L"not a file : %s\n", fileName);
#endif
            continue;
        }
        _wappend(lst, fileName);
    }
    GlobalUnlock(hGlobal);
    CloseClipboard();
    return lst;
}

#endif

#endif  // PROTOCOL_MIN <= 1

#if (PROTOCOL_MIN <= 4) && (2 <= PROTOCOL_MAX)

/*
 * Try to create the directory at path.
 * If the path points to an existing directory or a new directory was created successfuly, returns EXIT_SUCCESS.
 * If the path points to an existing file which is not a directory or creating a directory failed, returns
 * EXIT_FAILURE.
 */
static int _mkdir_check(const char *path) {
    if (file_exists(path)) {
        if (is_directory(path, 0) != 1) {
            return EXIT_FAILURE;
        }
    } else {
        int status;  // success=0 and failure=non-zero
#if defined(__linux__) || defined(__APPLE__)
        status = mkdir(path, S_IRWXU | S_IRWXG);
#elif defined(_WIN32)
        wchar_t *wpath;
        if (utf8_to_wchar_str(path, &wpath, NULL) == EXIT_SUCCESS) {
            status = CreateDirectoryW(wpath, NULL) != TRUE;
            free(wpath);
        } else {
            status = 1;
        }
#endif
        if (status) {
#ifdef DEBUG_MODE
            printf("Error creating directory %s\n", path);
#endif
            return EXIT_FAILURE;
        }
    }
    return EXIT_SUCCESS;
}

int mkdirs(const char *dir_path) {
    if (file_exists(dir_path)) {
        if (is_directory(dir_path, 0) == 1) {
            return EXIT_SUCCESS;
        } else {
            return EXIT_FAILURE;
        }
    }

    size_t len = strnlen(dir_path, MAX_FILE_NAME_LEN + 2);
    if (len > MAX_FILE_NAME_LEN) {
        error("Too long file name.");
        return EXIT_FAILURE;
    }
    char path[len + 1];
    strncpy(path, dir_path, sizeof(path));
    if (path[sizeof(path) - 1] != 0) {
        return EXIT_FAILURE;
    }

    for (size_t i = 1; i <= len; i++) {
        if (path[i] != PATH_SEP && path[i] != 0) continue;
        path[i] = 0;
        if (_mkdir_check(path) != EXIT_SUCCESS) {
            return EXIT_FAILURE;
        }
        if (i < len) path[i] = PATH_SEP;
    }
    return EXIT_SUCCESS;
}

list2 *list_dir(const char *dirname) {
#if defined(__linux__) || defined(__APPLE__)
    DIR *d = opendir(dirname);
#elif defined(_WIN32)
    wchar_t *wdname;
    if (utf8_to_wchar_str(dirname, &wdname, NULL) != EXIT_SUCCESS) {
        return NULL;
    }
    _WDIR *d = _wopendir(wdname);
    free(wdname);
#endif
    if (!d) {
#ifdef DEBUG_MODE
        puts("Error opening directory");
#endif
        return NULL;
    }
    list2 *lst = init_list(2);
    if (!lst) return NULL;
    while (1) {
#if defined(__linux__) || defined(__APPLE__)
        const struct dirent *dir = readdir(d);
        const char *filename;
#elif defined(_WIN32)
        const struct _wdirent *dir = _wreaddir(d);
        const wchar_t *filename;
#endif
        if (dir == NULL) break;
        filename = dir->d_name;
#if defined(__linux__) || defined(__APPLE__)
        if (!(strcmp(filename, ".") && strcmp(filename, ".."))) continue;
        append(lst, strdup(filename));
#elif defined(_WIN32)
        if (!(wcscmp(filename, L".") && wcscmp(filename, L".."))) continue;
        _wappend(lst, filename);
#endif
    }
#if defined(__linux__) || defined(__APPLE__)
    (void)closedir(d);
#elif defined(_WIN32)
    (void)_wclosedir(d);
#endif
    return lst;
}

#if defined(__linux__) || defined(__APPLE__)

/*
 * Check if the path is a file or a directory.
 * If the path is a directory, calls _recurse_dir() on that.
 * Otherwise, appends the path to the list
 */
static void _process_path(const char *path, list2 *lst, int depth, int include_leaf_dirs);

/*
 * Recursively append all file paths in the directory and its subdirectories
 * to the list.
 * maximum recursion depth is limited to MAX_RECURSE_DEPTH
 */
static void _recurse_dir(const char *_path, list2 *lst, int depth, int include_leaf_dirs);

static void _process_path(const char *path, list2 *lst, int depth, int include_leaf_dirs) {
    struct stat sb;
    if (lstat(path, &sb) != 0) return;
    if (S_ISDIR(sb.st_mode)) {
        _recurse_dir(path, lst, depth + 1, include_leaf_dirs);
    } else if (S_ISREG(sb.st_mode)) {
        append(lst, strdup(path));
    }
}

static void _recurse_dir(const char *_path, list2 *lst, int depth, int include_leaf_dirs) {
    if (depth > MAX_RECURSE_DEPTH) return;
    DIR *d = opendir(_path);
    if (!d) {
#ifdef DEBUG_MODE
        printf("Error opening directory %s", _path);
#endif
        return;
    }
    size_t p_len = strnlen(_path, MAX_FILE_NAME_LEN + 2);
    if (p_len > MAX_FILE_NAME_LEN) {
        error("Too long file name.");
        (void)closedir(d);
        return;
    }
    char path[p_len + 2];
    strncpy(path, _path, p_len + 1);
    path[p_len + 1] = 0;
    if (path[p_len - 1] != PATH_SEP) {
        path[p_len++] = PATH_SEP;
        path[p_len] = '\0';
    }
    const struct dirent *dir;
    int is_empty = 1;
    while ((dir = readdir(d)) != NULL) {
        const char *filename = dir->d_name;
        if (!(strcmp(filename, ".") && strcmp(filename, ".."))) continue;
        is_empty = 0;
        const size_t _fname_len = strnlen(filename, sizeof(dir->d_name));
        if ((_fname_len + p_len) > MAX_FILE_NAME_LEN) {
            error("Too long file name.");
            (void)closedir(d);
            return;
        }
        char pathname[_fname_len + p_len + 1];
        strncpy(pathname, path, p_len);
        strncpy(pathname + p_len, filename, _fname_len + 1);
        pathname[p_len + _fname_len] = 0;
        _process_path(pathname, lst, depth, include_leaf_dirs);
    }
    if (include_leaf_dirs && is_empty) {
        append(lst, strdup(path));
    }
    (void)closedir(d);
}

void get_copied_dirs_files(dir_files *dfiles_p, int include_leaf_dirs) {
    dfiles_p->lst = NULL;
    dfiles_p->path_len = 0;
    int offset = 0;
    char *fnames = get_copied_files_as_str(&offset);
    if (!fnames) {
        return;
    }
    char *file_path = fnames + offset;

    size_t file_cnt = 1;
    for (char *ptr = file_path; *ptr; ptr++) {
        if (*ptr == '\n') {
            file_cnt++;
            *ptr = 0;
        }
    }
    if (file_cnt >= 0xFFFFFFFFUL) {
        free(fnames);
        return;
    }

    list2 *lst = init_list((uint32_t)file_cnt);
    if (!lst) {
        free(fnames);
        return;
    }
    dfiles_p->lst = lst;
    char *fname = file_path;
    for (size_t i = 0; i < file_cnt; i++) {
        const size_t off = strnlen(fname, MAX_FILE_NAME_LEN) + 1;
        uint32_t fname_len;
        if (url_decode(fname, &fname_len) != EXIT_SUCCESS || fname_len == 0 || fname_len > MAX_FILE_NAME_LEN) break;
        // fname has changed after url_decode
        if (i == 0) {
            if (fname[fname_len - 1] == PATH_SEP) fname[fname_len - 1] = 0;  // if directory, remove ending /
            const char *sep_ptr = strrchr(fname, PATH_SEP);
            if (sep_ptr > fname) {
                dfiles_p->path_len = (size_t)(sep_ptr - fname) + 1;
            }
        }

        struct stat statbuf;
        if (stat(fname, &statbuf)) {
#ifdef DEBUG_MODE
            puts("stat failed");
#endif
            fname += off;
            continue;
        }
        if (S_ISDIR(statbuf.st_mode)) {
            _recurse_dir(fname, lst, 1, include_leaf_dirs);
        } else if (S_ISREG(statbuf.st_mode)) {
            append(lst, strdup(fname));
        }
        fname += off;
    }
    free(fnames);
}

#elif defined(_WIN32)

void create_temp_file(void) {
    if (!temp_file) {
        const char *tmp_dir = getenv("TEMP");
        if (!tmp_dir) {
#ifdef DEBUG_MODE
            puts("getting TEMP failed");
#endif
            return;
        }
        char tmp_path[1024];
        if (snprintf_check(tmp_path, sizeof(tmp_path), "%s%c%s", tmp_dir, PATH_SEP, "clipshare-copied")) {
#ifdef DEBUG_MODE
            puts("TEMP too long");
#endif
            return;
        }
        tmp_path[1023] = 0;
        if ((utf8_to_wchar_str(tmp_path, &temp_file, NULL) != EXIT_SUCCESS) || !temp_file) {
            return;
        }
    }
    int fd = _wopen(temp_file, O_CREAT, _S_IWRITE);
    close(fd);
}

/*
 * Check if the path is a file or a directory.
 * If the path is a directory, calls _recurse_dir() on that.
 * Otherwise, appends the path to the list
 */
static void _process_path(const wchar_t *path, list2 *lst, int depth, int include_leaf_dirs);

/*
 * Recursively append all file paths in the directory and its subdirectories
 * to the list.
 * maximum recursion depth is limited to MAX_RECURSE_DEPTH
 */
static void _recurse_dir(const wchar_t *_path, list2 *lst, int depth, int include_leaf_dirs);

static void _process_path(const wchar_t *path, list2 *lst, int depth, int include_leaf_dirs) {
    struct _stat64 sb;
    if (_wstat64(path, &sb) != 0) return;
    if (S_ISDIR(sb.st_mode)) {
        _recurse_dir(path, lst, depth + 1, include_leaf_dirs);
    } else if (S_ISREG(sb.st_mode)) {
        _wappend(lst, path);
    }
}

static void _recurse_dir(const wchar_t *_path, list2 *lst, int depth, int include_leaf_dirs) {
    if (depth > MAX_RECURSE_DEPTH) return;
    _WDIR *d = _wopendir(_path);
    if (!d) {
#ifdef DEBUG_MODE
        wprintf(L"Error opening directory %s", _path);
#endif
        return;
    }
    size_t p_len = wcsnlen(_path, MAX_FILE_NAME_LEN + 2);
    if (p_len > MAX_FILE_NAME_LEN) {
        error("Too long file name.");
        (void)_wclosedir(d);
        return;
    }
    wchar_t path[p_len + 2];
    wcsncpy(path, _path, p_len + 1);
    path[p_len + 1] = 0;
    if (path[p_len - 1] != PATH_SEP) {
        path[p_len++] = PATH_SEP;
        path[p_len] = '\0';
    }
    const struct _wdirent *dir;
    int is_empty = 1;
    while ((dir = _wreaddir(d)) != NULL) {
        const wchar_t *filename = dir->d_name;
        if (!(wcscmp(filename, L".") && wcscmp(filename, L".."))) continue;
        is_empty = 0;
        const size_t _fname_len = wcslen(filename);
        if (_fname_len + p_len > MAX_FILE_NAME_LEN) {
            error("Too long file name.");
            (void)_wclosedir(d);
            return;
        }
        wchar_t pathname[_fname_len + p_len + 1];
        wcsncpy(pathname, path, p_len);
        wcsncpy(pathname + p_len, filename, _fname_len + 1);
        pathname[p_len + _fname_len] = 0;
        _process_path(pathname, lst, depth, include_leaf_dirs);
    }
    if (include_leaf_dirs && is_empty) {
        _wappend(lst, wcsdup(path));
    }
    (void)_wclosedir(d);
}

void get_copied_dirs_files(dir_files *dfiles_p, int include_leaf_dirs) {
    dfiles_p->lst = NULL;
    dfiles_p->path_len = 0;

    if (!OpenClipboardWrapper(NULL)) {
        return;
    }
    if (!IsClipboardFormatAvailable(CF_HDROP)) {
        CloseClipboard();
        return;
    }
    HGLOBAL hGlobal = (HGLOBAL)GetClipboardData(CF_HDROP);
    if (!hGlobal) {
        CloseClipboard();
        return;
    }
    HDROP hDrop = (HDROP)GlobalLock(hGlobal);
    if (!hDrop) {
        CloseClipboard();
        return;
    }

    size_t file_cnt = DragQueryFileW(hDrop, (UINT)(-1), NULL, MAX_PATH);

    if (file_cnt <= 0 || file_cnt >= 0xFFFFFFFFUL) {
        GlobalUnlock(hGlobal);
        CloseClipboard();
        return;
    }
    list2 *lst = init_list((uint32_t)file_cnt);
    if (!lst) {
        GlobalUnlock(hGlobal);
        CloseClipboard();
        return;
    }
    dfiles_p->lst = lst;
    wchar_t fileName[MAX_PATH + 1];
    for (size_t i = 0; i < file_cnt; i++) {
        fileName[0] = 0;
        DragQueryFileW(hDrop, (UINT)i, fileName, MAX_PATH);
        DWORD attr = GetFileAttributesW(fileName);
        DWORD dontWant = FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE;
        if (attr & dontWant) {
#ifdef DEBUG_MODE
            wprintf(L"not a file or dir : %s\n", fileName);
#endif
            continue;
        }
        if (i == 0) {
            wchar_t *sep_ptr = wcsrchr(fileName, PATH_SEP);
            if (sep_ptr > fileName) {
                dfiles_p->path_len = (size_t)(sep_ptr - fileName + 1);
            }
        }
        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            _recurse_dir(fileName, lst, 1, include_leaf_dirs);
        } else {  // regular file
            _wappend(lst, fileName);
        }
    }
    GlobalUnlock(hGlobal);
    CloseClipboard();
}

int rename_file(const char *old_name, const char *new_name) {
    wchar_t *wold;
    wchar_t *wnew;
    if (utf8_to_wchar_str(old_name, &wold, NULL) != EXIT_SUCCESS) return -1;
    if (utf8_to_wchar_str(new_name, &wnew, NULL) != EXIT_SUCCESS) {
        free(wold);
        return -1;
    }
    int result = _wrename(wold, wnew);
    free(wold);
    free(wnew);
    return result;
}

int remove_directory(const char *path) {
    wchar_t *wpath;
    if (utf8_to_wchar_str(path, &wpath, NULL) != EXIT_SUCCESS) return -1;
    int result = (RemoveDirectoryW(wpath) == FALSE);
    free(wpath);
    return result;
}

#endif

#endif  // (PROTOCOL_MIN <= 4) && (2 <= PROTOCOL_MAX)

#if defined(__linux__) || defined(__APPLE__)

char *get_user_home(void) {
    const char *home = getenv("HOME");
    if (!(home && *home)) {
        struct passwd pw;
        struct passwd *result = NULL;
        char buf[MAX_FILE_NAME_LEN];
        if (getpwuid_r(getuid(), &pw, buf, MAX_FILE_NAME_LEN, &result) || result == NULL) return NULL;
        home = result->pw_dir;
    }
    if (home) return strndup(home, 513);
    return NULL;
}

void create_temp_file(void) {
    int fd = open(TEMP_FILE, O_CREAT, 0666);
    close(fd);
}

static inline int8_t hex2char(char h) {
    if ('0' <= h && h <= '9') return (int8_t)((int)h - '0');
    if ('A' <= h && h <= 'F') return (int8_t)(((int)h - 'A') + 10);
    if ('a' <= h && h <= 'f') return (int8_t)(((int)h - 'a') + 10);
    return -1;
}

static int url_decode(char *str, uint32_t *len_p) {
    if (strncmp("file://", str, 7)) return EXIT_FAILURE;
    char *ptr1 = str;
    const char *ptr2 = str + 7;
    if (!*ptr2) {
        return EXIT_FAILURE;
    }
    do {
        char c;
        if (*ptr2 == '%') {
            ptr2++;
            char tmp = *ptr2;
            int8_t c1 = hex2char(tmp);
            if (c1 < 0) return EXIT_FAILURE;  // invalid url
            c = (char)(c1 << 4);
            ptr2++;
            tmp = *ptr2;
            c1 = hex2char(tmp);
            if (c1 < 0) return EXIT_FAILURE;  // invalid url
#if defined(__CHAR_UNSIGNED__) && __CHAR_UNSIGNED__
            c |= (char)c1;
#else
            c |= c1;
#endif
        } else {
            c = *ptr2;
        }
        *ptr1 = c;
        ptr1++;
        ptr2++;
    } while (*ptr2);
    *ptr1 = 0;
    if (len_p) *len_p = (uint32_t)(ptr1 - str);
    return EXIT_SUCCESS;
}

static int _remove_cb(const char *fpath, const struct stat *sb, int typeflag, struct FTW *ftwbuf) {
    (void)sb;
    (void)typeflag;
    (void)ftwbuf;
    remove(fpath);
    return EXIT_SUCCESS;
}

int recursive_delete(const char *path) {
    struct stat sb;
    if (lstat(path, &sb) == -1) {
        return EXIT_FAILURE;
    }
    if (S_ISDIR(sb.st_mode)) {
        return (nftw(path, _remove_cb, 64, FTW_DEPTH | FTW_MOUNT | FTW_PHYS) == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    return remove(path);
}

#elif defined(_WIN32)

char *get_user_home(void) {
    DWORD pid = GetCurrentProcessId();
    HANDLE procHndl = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    HANDLE token;
    if (!OpenProcessToken(procHndl, TOKEN_QUERY, &token)) {
        CloseHandle(procHndl);
        return NULL;
    }
    DWORD wlen;
    GetUserProfileDirectoryW(token, NULL, &wlen);
    CloseHandle(token);
    if (wlen >= 512) return NULL;
    wchar_t whome[wlen];
    if (!OpenProcessToken(procHndl, TOKEN_QUERY, &token)) {
        CloseHandle(procHndl);
        return NULL;
    }
    if (!GetUserProfileDirectoryW(token, whome, &wlen)) {
        CloseHandle(procHndl);
        CloseHandle(token);
        return NULL;
    }
    CloseHandle(token);
    CloseHandle(procHndl);
    char *home = NULL;
    uint32_t len;
    if (wchar_to_utf8_str(whome, &home, &len) != EXIT_SUCCESS) return NULL;
    if (len >= 512 && home) {
        free(home);
        return NULL;
    }
    return home;
}

int recursive_delete(const char *path) {
    wchar_t *wpath;
    uint32_t wlen;
    if (utf8_to_wchar_str(path, &wpath, &wlen) != EXIT_SUCCESS) {
        return EXIT_FAILURE;
    }
    wlen += 2;
    wpath = realloc_or_free(wpath, wlen * sizeof(wchar_t));
    if (!wpath) {
        return EXIT_FAILURE;
    }
    wpath[wlen - 1] = 0;

    SHFILEOPSTRUCTW file_op = {.hwnd = NULL,
                               .wFunc = FO_DELETE,
                               .pFrom = wpath,
                               .pTo = NULL,
                               .fFlags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT,
                               .fAnyOperationsAborted = FALSE,
                               .hNameMappings = NULL,
                               .lpszProgressTitle = NULL};
    int res = SHFileOperationW(&file_op);
    free(wpath);
    if (res == 0) {
        return EXIT_SUCCESS;
    }
    return EXIT_FAILURE;
}

#endif

#ifdef __linux__

#define MAX_URL_LEN 4096

static unsigned int url_encode(char *str, char **url_p) {
    unsigned int url_len = 8;  // 1 for null terminator and 7 for file://
    char *p = str;
    while (*p) {
        if (('a' <= *p && *p <= 'z') || ('@' <= *p && *p <= 'Z') || ('&' <= *p && *p <= ':') || *p == '_' ||
            *p == '=' || *p == '!' || *p == '~') {
            url_len++;
        } else {
            url_len += 3;
        }
        p++;
    }
    char *url = (char *)malloc(url_len);
    if (!url) {
        return 0;
    }
    p = url;
    strncpy(p, "file://", 8);
    p += 7;
    while (*str) {
        if (('a' <= *str && *str <= 'z') || ('@' <= *str && *str <= 'Z') || ('&' <= *str && *str <= ':') ||
            *str == '_' || *str == '=' || *str == '!' || *str == '~') {
            *p++ = *str;
        } else {
            *p++ = '%';
            unsigned char c = *(unsigned char *)str;
            unsigned a = c >> 4;  // first 4 bits
            if (a < 10) {
                a += '0';
            } else {
                a += 55;  // 55 is 'A' - 10;
            }
            *p++ = (char)a;
            a = c & 0xf;  // last 4 bits
            if (a < 10) {
                a += '0';
            } else {
                a += 55;  // 55 is 'A' - 10;
            }
            *p++ = (char)a;
        }
        str++;
    }
    *p = 0;
    *url_p = url;
    return url_len - 1;  // without null terminator
}

#if HEADLESS == 1

#define MIN(a, b) (a < b ? a : b)

#define CLIPBOARD_DATA_DIR "/tmp/clipshare-data/"
#define CLIPBOARD_FILES_DIR CLIPBOARD_DATA_DIR "files"
#define CLIPBOARD_TYPE_FILE CLIPBOARD_DATA_DIR "type"
#define CLIPBOARD_TEXT_FILE CLIPBOARD_DATA_DIR "text"
#define CLIPBOARD_IMG_FILE CLIPBOARD_DATA_DIR "image"

int8_t get_copied_type(void) {
    FILE *f = fopen(CLIPBOARD_TYPE_FILE, "r");
    if (!f) {
        return COPIED_TYPE_NONE;
    }
    char line[8];
    line[0] = '\0';
    if (fscanf(f, "%7[^\n]%*c", line) < 1) {
        fclose(f);
        return COPIED_TYPE_NONE;
    }
    line[sizeof(line) - 1] = '\0';
    fclose(f);
    if (!strcmp(line, "TEXT")) {
        return COPIED_TYPE_TEXT;
    } else if (!strcmp(line, "FILE")) {
        return COPIED_TYPE_FILE;
    } else if (!strcmp(line, "IMAGE")) {
        return COPIED_TYPE_IMAGE;
    }
    return COPIED_TYPE_NONE;
}

int get_clipboard_text(char **buf_ptr, uint32_t *len_ptr) {
    *len_ptr = 0;
    if (get_copied_type() != COPIED_TYPE_TEXT) {
        return EXIT_FAILURE;
    }
    FILE *f = fopen(CLIPBOARD_TEXT_FILE, "r");
    if (!f) {
        return EXIT_FAILURE;
    }
    int64_t szi = get_file_size(f);
    if (szi <= 0 || szi > configuration.max_text_length) {
        fclose(f);
        return EXIT_FAILURE;
    }
    size_t sz = (size_t)szi;
    char *buf = malloc(sz + 1);
    if (!buf) {
        fclose(f);
        return EXIT_FAILURE;
    }
    buf[0] = '\0';
    size_t rd = fread(buf, 1, sz, f);
    fclose(f);
    if (rd != sz || buf[0] == '\0') {
        return EXIT_FAILURE;
    }
    buf[sz] = '\0';
    *buf_ptr = buf;
    *len_ptr = (uint32_t)strlen(buf);
    return EXIT_SUCCESS;
}

int put_clipboard_text(char *data, uint32_t len) {
    create_temp_file();
    FILE *ft = fopen(CLIPBOARD_TYPE_FILE, "w");
    if (!ft) {
        return EXIT_FAILURE;
    }
    FILE *fd = fopen(CLIPBOARD_TEXT_FILE, "w");
    if (!fd) {
        fclose(ft);
        return EXIT_FAILURE;
    }
    if (fwrite(data, 1, len, fd) != len) {
        fclose(fd);
        fclose(ft);
        return EXIT_FAILURE;
    }
    fclose(fd);
    if (fwrite("TEXT", 1, 4, ft) != 4) {
        fclose(ft);
        return EXIT_FAILURE;
    }
    fclose(ft);
    return EXIT_SUCCESS;
}

int get_image(char **buf_ptr, uint32_t *len_ptr, int mode, uint16_t disp) {
    (void)disp;
    *len_ptr = 0;
    *buf_ptr = NULL;
    if (mode == IMG_SCRN_ONLY) {
        return EXIT_FAILURE;
    }
    if (get_copied_type() != COPIED_TYPE_IMAGE) {
        return EXIT_FAILURE;
    }

    FILE *fd = fopen(CLIPBOARD_IMG_FILE, "r");
    if (!fd) {
        return EXIT_FAILURE;
    }
    char path[MAX_FILE_NAME_LEN];
    if (!fgets(path, sizeof(path), fd)) {
        fclose(fd);
        return EXIT_FAILURE;
    }
    fclose(fd);

    fd = fopen(path, "rb");
    if (!fd) {
        return EXIT_FAILURE;
    }
    int64_t sz = get_file_size(fd);
    if (sz <= 0 || sz > 20000000) {
        fclose(fd);
        return EXIT_FAILURE;
    }
    char *data = malloc((size_t)sz);
    if (!data) {
        fclose(fd);
        return EXIT_FAILURE;
    }
    size_t rd = fread(data, 1, (size_t)sz, fd);
    fclose(fd);
    if (rd != (size_t)sz) {
        return EXIT_FAILURE;
    }
    *buf_ptr = data;
    *len_ptr = (uint32_t)sz;
    return EXIT_SUCCESS;
}

char *get_copied_files_as_str(int *offset) {
    if (get_copied_type() != COPIED_TYPE_FILE) {
        return NULL;
    }
    list2 *files = list_dir(".");
    if ((!files) || files->len == 0) {
        return NULL;
    }
    list2 *urls = init_list(files->len);
    size_t tot_len = 1;
    char path[MAX_FILE_NAME_LEN];
    for (uint32_t i = 0; i < files->len; i++) {
        if (snprintf_check(path, sizeof(path) - 1, "%s%c%s", CLIPBOARD_FILES_DIR, PATH_SEP, (char *)files->array[i])) {
            continue;
        }
        char *url = NULL;
        unsigned int len = url_encode(path, &url);
        if (len == 0 || !url) {
            continue;
        }
        append(urls, url);
        tot_len += len + 1;  // +1 for separator \n
    }
    free_list(files);

    char *all_files = malloc(tot_len);
    if (!all_files) {
        free_list(urls);
        return NULL;
    }
    char *ptr = all_files;
    for (uint32_t i = 0; i < urls->len; i++) {
        const char *url = urls->array[i];
        strncpy(ptr, url, MIN(tot_len, MAX_URL_LEN));
        size_t url_len = strnlen(url, MAX_URL_LEN);
        ptr += url_len;
        *ptr++ = '\n';
        tot_len -= url_len + 1;
    }
    free_list(urls);
    if (ptr > all_files) {
        ptr--;
    }
    *ptr = 0;
    *offset = 0;
    return all_files;
}

int set_clipboard_cut_files(const list2 *paths) {
    create_temp_file();
    FILE *ft = fopen(CLIPBOARD_TYPE_FILE, "w");
    if (!ft) {
        return EXIT_FAILURE;
    }
    const char *type = "FILE";
    if (paths->len == 1) {
        const char *fname = paths->array[0];
        const char *ext = fname + (strlen(fname) - 4);
        if (fname < ext && *(ext - 1) != PATH_SEP && strcmp(ext, ".png") == 0) {
            FILE *fd = fopen(CLIPBOARD_IMG_FILE, "w");
            if (!fd) {
                fclose(ft);
                return EXIT_FAILURE;
            }
            if (fputs(fname, fd) < 0) {
                fclose(ft);
                fclose(fd);
                return EXIT_FAILURE;
            }
            fclose(fd);
            type = "IMAGE";
        }
    }
    if (fputs(type, ft) < 0) {
        fclose(ft);
        return EXIT_FAILURE;
    }
    fclose(ft);
    return EXIT_SUCCESS;
}

void cleanup_cur_dir(void) {
    list2 *files = list_dir(".");
    if ((!files) || files->len == 0) {
        return;
    }
    for (uint32_t i = 0; i < files->len; i++) {
        char path[2048] = "./";
        strncat(path, files->array[i], sizeof(path) - 3);
        recursive_delete(path);
    }
}

char *get_data_dir(void) {
    if (file_exists(CLIPBOARD_FILES_DIR)) {
        if (is_directory(CLIPBOARD_FILES_DIR, 0) == 1) {
            return strdup(CLIPBOARD_FILES_DIR);
        } else {
            return NULL;
        }
    }

    const size_t sz = sizeof(CLIPBOARD_FILES_DIR);
    char path[sz];
    strncpy(path, CLIPBOARD_FILES_DIR, sz);
    if (path[sizeof(path) - 1] != 0) {
        return NULL;
    }

    for (size_t i = 1; i <= sz; i++) {
        if (path[i] != PATH_SEP && path[i] != 0) continue;
        path[i] = 0;
        if (_mkdir_check(path) != EXIT_SUCCESS) {
            return NULL;
        }
        if (i < sz) path[i] = PATH_SEP;
    }

    return strdup(CLIPBOARD_FILES_DIR);
}

#else

int8_t get_copied_type(void) {
    char *targets;
    uint32_t targets_len;
    if (xclip_util(XCLIP_OUT, "TARGETS", &targets_len, &targets) || targets_len <= 0) {  // do not change the order
#ifdef DEBUG_MODE
        printf("xclip read TARGETS. len = %" PRIu32 "\n", targets_len);
#endif
        if (targets) {
            free(targets);
        }
        return COPIED_TYPE_NONE;
    }

    // search for copied files
    const char *token;
    char found = 0;
    char *copy = targets;
    const char *const endptr = targets + targets_len;
    while ((token = strsep(&copy, "\n"))) {
        if (!strncmp(token, "x-special/gnome-copied-files", 28)) {
            found = 1;
            break;
        }
        if (copy < endptr && copy > targets) {
            *(copy - 1) = '\n';  // restore delemeter of targets
        }
    }
    if (found) {
        free(targets);
        return COPIED_TYPE_FILE;
    }

    // search for image
    copy = targets;
    while ((token = strsep(&copy, "\n"))) {
        if (!(strcmp(token, "image/png") && strcmp(token, "image/jpeg"))) {
            found = 1;
            break;
        }
        if (copy < endptr && copy > targets) {
            *(copy - 1) = '\n';  // restore delemeter of targets
        }
    }
    if (found) {
        free(targets);
        return COPIED_TYPE_IMAGE;
    }

    // search for text
    copy = targets;
    while ((token = strsep(&copy, "\n"))) {
        if (!(strncmp(token, "text/plain", 10) && strncmp(token, "text/html", 9) && strcmp(token, "UTF8_STRING") &&
              strcmp(token, "TEXT"))) {
            found = 1;
            break;
        }
    }
    free(targets);
    if (found) {
        return COPIED_TYPE_TEXT;
    }
#ifdef DEBUG_MODE
    puts("No copied files");
#endif
    return COPIED_TYPE_NONE;
}

int get_clipboard_text(char **buf_ptr, uint32_t *len_ptr) {
    if (xclip_util(XCLIP_OUT, NULL, len_ptr, buf_ptr) != EXIT_SUCCESS || *len_ptr <= 0) {  // do not change the order
#ifdef DEBUG_MODE
        printf("xclip read text failed. len = %" PRIu32 "\n", *len_ptr);
#endif
        if (*buf_ptr) free(*buf_ptr);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int put_clipboard_text(char *data, uint32_t len) {
    create_temp_file();
    if (xclip_util(XCLIP_IN, NULL, &len, &data) != EXIT_SUCCESS) {
#ifdef DEBUG_MODE
        fputs("Failed to write to clipboard\n", stderr);
#endif
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

// Wayland-native fallback for reading the copied image, since xclip/xclib only talks to the
// X11 selection, which is not reliably bridged from native Wayland clients on all compositors
// (Sway/wlroots included). Uses the `wl-paste` CLI (from wl-clipboard) if available.
static int get_image_wlpaste(char **buf_ptr, uint32_t *len_ptr) {
    if (!getenv("WAYLAND_DISPLAY")) {
        return EXIT_FAILURE;
    }
    FILE *pp = popen("/usr/bin/wl-paste --no-newline --type image/png 2>/dev/null", "r");
    if (!pp) {
        return EXIT_FAILURE;
    }
    size_t cap = 1 << 18;  // 256 KiB initial buffer
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        pclose(pp);
        return EXIT_FAILURE;
    }
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, pp)) > 0) {
        len += n;
        if (len == cap) {
            cap *= 2;
            char *nbuf = realloc(buf, cap);
            if (!nbuf) {
                free(buf);
                pclose(pp);
                return EXIT_FAILURE;
            }
            buf = nbuf;
        }
    }
    int rc = pclose(pp);
    if (rc != 0 || len <= 8) {
        free(buf);
        return EXIT_FAILURE;
    }
    *buf_ptr = buf;
    *len_ptr = (uint32_t)len;
    return EXIT_SUCCESS;
}

int get_image(char **buf_ptr, uint32_t *len_ptr, int mode, uint16_t disp) {
    *buf_ptr = NULL;

    // Try to get copied image unless the mode is screenshot only
    if (mode != IMG_SCRN_ONLY && get_image_wlpaste(buf_ptr, len_ptr) == EXIT_SUCCESS) {
        return EXIT_SUCCESS;
    }
    if (mode != IMG_SCRN_ONLY && xclip_util(XCLIP_OUT, "image/png", len_ptr, buf_ptr) == EXIT_SUCCESS &&
        *len_ptr > 8) {  // do not change the order
        return EXIT_SUCCESS;
    }
#ifdef DEBUG_MODE
    if (mode != IMG_SCRN_ONLY) {
        printf("xclip failed to get image/png. len = %" PRIu32 "\nCapturing screenshot ...\n", *len_ptr);
    }
#endif
    *buf_ptr = NULL;
    *len_ptr = 0;

    if (disp <= 0 || !configuration.client_selects_display) disp = configuration.display;
    // Try to get screenshot unless the mode is copied image only
    if (mode != IMG_COPIED_ONLY && screenshot_util(disp, len_ptr, buf_ptr) == EXIT_SUCCESS &&
        *len_ptr > 8) {  // do not change the order
        return EXIT_SUCCESS;
    }
#ifdef DEBUG_MODE
    fputs("Get screenshot failed\n", stderr);
#endif
    if (*buf_ptr) free(*buf_ptr);
    *buf_ptr = NULL;
    *len_ptr = 0;
    return EXIT_FAILURE;
}

char *get_copied_files_as_str(int *offset) {
    if (get_copied_type() != COPIED_TYPE_FILE) {  // prevent returning files when a text of the same format is copied
        return NULL;
    }
    char *fnames;
    uint32_t fname_len;
    if (xclip_util(XCLIP_OUT, "x-special/gnome-copied-files", &fname_len, &fnames) ||
        fname_len <= 0) {  // do not change the order
#ifdef DEBUG_MODE
        printf("xclip read copied files. len = %" PRIu32 "\n", fname_len);
#endif
        if (fnames) {
            free(fnames);
        }
        return NULL;
    }
    fnames[fname_len] = 0;

    char *file_path = strchr(fnames, '\n');
    if (!file_path) {
        free(fnames);
        return NULL;
    }
    *file_path = 0;
    if (strcmp(fnames, "copy") && strcmp(fnames, "cut")) {
        free(fnames);
        return NULL;
    }
    *offset = (int)(file_path - fnames) + 1;
    return fnames;
}

int set_clipboard_cut_files(const list2 *paths) {
    list2 *lst_url = init_list(paths->len);
    size_t tot_len = 4;  // "cut" + null terminator
    for (size_t i = 0; i < paths->len; i++) {
        char *url = NULL;
        unsigned int len = url_encode((char *)(paths->array[i]), &url);
        if (len == 0) {
            if (url) free(url);
            continue;
        }
        tot_len += len + 1;  // 1 for \n or \0
        append(lst_url, url);
    }
    if (tot_len >= 0xFFFFFFFFUL) return EXIT_FAILURE;
    char *buf = (char *)malloc(tot_len);
    if (!buf) {
        free_list(lst_url);
        return EXIT_FAILURE;
    }
    strncpy(buf, "cut", 4);
    char *p = buf + 3;
    for (size_t i = 0; i < lst_url->len; i++) {
        *p++ = '\n';
        const char *url = lst_url->array[i];
        size_t len = strnlen(url, MAX_URL_LEN);
        strncpy(p, url, len + 1);
        p += len;
    }
    *p = 0;
    free_list(lst_url);
    uint32_t len32 = (uint32_t)tot_len;
    create_temp_file();
    xclip_util(XCLIP_IN, "x-special/gnome-copied-files", &len32, &buf);
    free(buf);
    return EXIT_SUCCESS;
}
#endif

#elif defined(_WIN32)

static int utf8_to_wchar_str(const char *utf8str, wchar_t **wstr_p, uint32_t *wlen_p) {
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8str, -1, NULL, 0);
    if (wlen <= 0) return EXIT_FAILURE;
    wchar_t *wstr = malloc((size_t)wlen * sizeof(wchar_t));
    if (!wstr) return EXIT_FAILURE;
    MultiByteToWideChar(CP_UTF8, 0, utf8str, -1, wstr, wlen);
    wstr[wlen - 1] = 0;
    *wstr_p = wstr;
    if (wlen_p) *wlen_p = (uint32_t)(wlen - 1);
    return EXIT_SUCCESS;
}

int wchar_to_utf8_str(const wchar_t *wstr, char **utf8str_p, uint32_t *len_p) {
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
    if (len <= 0) return EXIT_FAILURE;
    char *str = malloc((size_t)len);
    if (!str) return EXIT_FAILURE;
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, str, len, NULL, NULL);
    str[len - 1] = 0;
    *utf8str_p = str;
    if (len_p) *len_p = (uint32_t)(len - 1);
    return EXIT_SUCCESS;
}

int chdir_wrapper(const char *path) {
    wchar_t *wpath;
    if (utf8_to_wchar_str(path, &wpath, NULL) != EXIT_SUCCESS) return -1;
    int result = _wchdir(wpath);
    free(wpath);
    return result;
}

char *getcwd_wrapper(void) {
    wchar_t *wcwd = _wgetcwd(NULL, 0);
    if (!wcwd) return NULL;
    char *utf8path;
    uint32_t alloc_len;
    if (wchar_to_utf8_str(wcwd, &utf8path, &alloc_len) != EXIT_SUCCESS) {
        free(wcwd);
        return NULL;
    }
    free(wcwd);
    return utf8path;
}

FILE *open_file(const char *filename, const char *mode) {
    wchar_t *wfname;
    wchar_t *wmode;
    if (utf8_to_wchar_str(filename, &wfname, NULL) != EXIT_SUCCESS) return NULL;
    if (utf8_to_wchar_str(mode, &wmode, NULL) != EXIT_SUCCESS) {
        free(wfname);
        return NULL;
    }
    FILE *fp = _wfopen(wfname, wmode);
    free(wfname);
    free(wmode);
    return fp;
}

int remove_file(const char *filename) {
    wchar_t *wfname;
    if (utf8_to_wchar_str(filename, &wfname, NULL) != EXIT_SUCCESS) return -1;
    int result = _wremove(wfname);
    free(wfname);
    return result;
}

/*
 * A wrapper to append() for wide strings.
 * Convert wchar_t * string to utf-8 and append to list
 */
static inline void _wappend(list2 *lst, const wchar_t *wstr) {
    char *utf8path;
    if (wchar_to_utf8_str(wstr, &utf8path, NULL) != EXIT_SUCCESS) {
#ifdef DEBUG_MODE
        wprintf(L"Error while converting file path: %s\n", wstr);
#endif
        return;
    }
    append(lst, utf8path);
}

int8_t get_copied_type(void) {
    int8_t copied_type = COPIED_TYPE_NONE;
    if (!OpenClipboardWrapper(NULL)) {
        return copied_type;
    }
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        copied_type = COPIED_TYPE_FILE;
    } else if (IsClipboardFormatAvailable(CF_BITMAP)) {
        copied_type = COPIED_TYPE_IMAGE;
    } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        copied_type = COPIED_TYPE_TEXT;
    }
    CloseClipboard();
#ifdef DEBUG_MODE
    printf("Copied type = %hhi\n", copied_type);
#endif
    return copied_type;
}

int get_clipboard_text(char **bufptr, uint32_t *lenptr) {
    if (!OpenClipboardWrapper(NULL)) {
        return EXIT_FAILURE;
    }
    if (!IsClipboardFormatAvailable(CF_TEXT)) {
        CloseClipboard();
        return EXIT_FAILURE;
    }
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    char *data = NULL;
    uint32_t len = 0;
    wchar_t *wstr = (wchar_t *)GlobalLock(h);
    if (wstr) {
        if (wchar_to_utf8_str(wstr, &data, &len) != EXIT_SUCCESS) {
            data = NULL;
            len = 0;
        }
        GlobalUnlock(wstr);
    }
    CloseClipboard();

    if (!data) {
#ifdef DEBUG_MODE
        fputs("clipboard data is null\n", stderr);
#endif
        *lenptr = 0;
        return EXIT_FAILURE;
    }
    *bufptr = data;
    *lenptr = (uint32_t)len;
    data[*lenptr] = 0;
    return EXIT_SUCCESS;
}

int put_clipboard_text(char *data, uint32_t len) {
    wchar_t *wstr;
    uint32_t wlen;
    char prev = data[len];
    data[len] = 0;
    if (utf8_to_wchar_str(data, &wstr, &wlen) != EXIT_SUCCESS) {
        data[len] = prev;
        return EXIT_FAILURE;
    }
    data[len] = prev;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, (size_t)(wlen + 1) * sizeof(wchar_t));
    if (!hMem) {
        free(wstr);
        return EXIT_FAILURE;
    }
    wchar_t *memLock = (wchar_t *)GlobalLock(hMem);
    if (!memLock) {
        GlobalFree(hMem);
        free(wstr);
        return EXIT_FAILURE;
    }
    wcscpy_s(memLock, (rsize_t)(wlen + 1), wstr);
    GlobalUnlock(hMem);
    free(wstr);
    create_temp_file();
    if (!OpenClipboardWrapper(NULL)) {
        GlobalFree(hMem);
        return EXIT_FAILURE;
    }
    if (!EmptyClipboard()) {
        GlobalFree(hMem);
        CloseClipboard();
        return EXIT_FAILURE;
    }
    HANDLE res = SetClipboardData(CF_UNICODETEXT, hMem);
    CloseClipboard();
    if (!res) {
        GlobalFree(hMem);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int get_image(char **buf_ptr, uint32_t *len_ptr, int mode, uint16_t disp) {
    if (mode != IMG_SCRN_ONLY) {
        getCopiedImage(buf_ptr, len_ptr);
        if (*len_ptr > 8) return EXIT_SUCCESS;
    }
    if (mode != IMG_COPIED_ONLY) {
        if (disp <= 0 || !configuration.client_selects_display) disp = configuration.display;
        screenCapture(buf_ptr, len_ptr, disp);
        if (*len_ptr > 8) return EXIT_SUCCESS;
    }
    return EXIT_FAILURE;
}

int set_clipboard_cut_files(const list2 *paths) {
    if (paths->len == 0) return EXIT_SUCCESS;

    list2 *wpaths = init_list(paths->len);
    if (!wpaths) return EXIT_FAILURE;

    // convert paths to wchar*
    size_t tot_sz = sizeof(DROPFILES) + sizeof(wchar_t);  // +sizeof(wchar_t) for the additional null terminator
    for (size_t i = 0; i < paths->len; i++) {
        wchar_t *wpath;
        uint32_t wlen;
        if (utf8_to_wchar_str(paths->array[i], &wpath, &wlen) || wlen <= 0) return EXIT_FAILURE;
        append(wpaths, wpath);
        tot_sz += ((size_t)wlen + 1) * sizeof(wchar_t);
    }

    HGLOBAL hGlobal = GlobalAlloc(GHND | GMEM_SHARE, tot_sz);
    if (!hGlobal) {
        free_list(wpaths);
        return EXIT_FAILURE;
    }
    char *pGlobal = (char *)GlobalLock(hGlobal);
    if (!pGlobal) {
        GlobalFree(hGlobal);
        free_list(wpaths);
        return EXIT_FAILURE;
    }

    DROPFILES *dropFiles = (DROPFILES *)pGlobal;
    dropFiles->pFiles = sizeof(DROPFILES);
    dropFiles->pt.x = 0;
    dropFiles->pt.y = 0;
    dropFiles->fNC = 0;
    dropFiles->fWide = 1;  // for wchar_t

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-align"
#endif
    wchar_t *pFiles = (wchar_t *)(pGlobal + sizeof(DROPFILES));
#ifdef __clang__
#pragma clang diagnostic pop
#endif
    for (size_t i = 0; i < wpaths->len; i++) {
        size_t len = wcsnlen(wpaths->array[i], MAX_FILE_NAME_LEN);
        memcpy(pFiles, wpaths->array[i], len * sizeof(wchar_t));
        pFiles += len;
        *pFiles++ = '\0';
    }
    *pFiles = '\0';  // additional null terminator
    GlobalUnlock(hGlobal);
    free_list(wpaths);

    HGLOBAL hGlobalEffect = GlobalAlloc(GHND | GMEM_SHARE, sizeof(DWORD));
    if (!hGlobalEffect) {
        GlobalFree(hGlobal);
        return EXIT_FAILURE;
    }
    DWORD *pDropEffect = (DWORD *)GlobalLock(hGlobalEffect);
    if (!pDropEffect) {
        GlobalFree(hGlobal);
        GlobalFree(hGlobalEffect);
        return EXIT_FAILURE;
    }
    *pDropEffect = DROPEFFECT_MOVE;
    GlobalUnlock(hGlobalEffect);

    create_temp_file();
    if (!OpenClipboardWrapper(NULL)) {
        GlobalFree(hGlobal);
        GlobalFree(hGlobalEffect);
        return EXIT_FAILURE;
    }
    if (!EmptyClipboard()) {
        GlobalFree(hGlobal);
        GlobalFree(hGlobalEffect);
        CloseClipboard();
        return EXIT_FAILURE;
    }
    if (!SetClipboardData(CF_HDROP, hGlobal)) {
        GlobalFree(hGlobal);
        GlobalFree(hGlobalEffect);
        CloseClipboard();
        return EXIT_FAILURE;
    }
    if (!SetClipboardData(RegisterClipboardFormat(CFSTR_PREFERREDDROPEFFECT), hGlobalEffect)) {
        GlobalFree(hGlobalEffect);
        CloseClipboard();
        return EXIT_FAILURE;
    }
    CloseClipboard();
    return EXIT_SUCCESS;
}
#endif
