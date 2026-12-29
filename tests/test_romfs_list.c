// The game's file index must be the same with the list from tools/m5/sdcard.py and without it.
//   gcc -Iruntime/la -Iruntime/include -o build/romfstest/t tests/test_romfs_list.c runtime/la/os_pc.c -lpthread && build/romfstest/t <folder> <where to write>
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "../runtime/la/romfs.c"
void timing_file_opened(void) {}
void timing_big_read(int c) { (void)c; }
void loading_step(int kind, uint32_t n, uint32_t of, const char *name) { (void)kind; (void)n; (void)of; (void)name; }
void textures_part_opened(const char *path) { (void)path; }
bool heard_on(void) { return false; }
void heard_read(const char *path, uint64_t at, uint64_t size, uint64_t began_ns) { (void)path; (void)at; (void)size; (void)began_ns; }
int main(int argc, char **argv) {
    if (argc < 3 || romfs_open_dir(argv[1]) != 0) return 1;
    FILE *f = fopen(argv[2], "wb");
    fwrite(meta, 1, meta_size, f);
    for (int k = 0; k < nfiles; k++) fprintf(f, "%s\n", files[k].host_path);
    fclose(f);
    printf("%d folders, %d files, %llu bytes\n", ndirs, nfiles, (unsigned long long)image_size);
    return 0;
}
