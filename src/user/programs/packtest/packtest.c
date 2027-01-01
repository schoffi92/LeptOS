/*
 * packtest - a boot self-test for packfs: read the Doom pack mounted at
 * /apps/doom. It checks the manifest is readable, the pack lists as a tree,
 * and the WAD reads correctly at a non-zero offset -- which proves packfs
 * translates a file offset into the right byte of the backing .lapp -- and
 * that files carry the manifest's modes, less write: the program 0555, the
 * WAD and the manifest 0444.
 */

#include "rat.h"
#include "fs.h"

static int contains(const char *hay, const char *needle)
{
    for (const char *p = hay; *p; p++) {
        const char *a = p, *b = needle;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b)
            return 1;
    }
    return 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;
    struct fs_stat st;
    int bad = 0;

    /* 1. The manifest reads and names the app. */
    int64_t m = fs_open("/apps/doom/manifest.json", FS_READ_ACCESS, 0, &st);
    if (m < 0) {
        rat_printf("packtest: cannot open manifest (%ld)\n", m);
        return 1;
    }
    char buf[512] = { 0 };
    int64_t n = fs_read((uint32_t)m, 0, buf, sizeof(buf) - 1);
    fs_close((uint32_t)m);
    if (n <= 0 || !contains(buf, "\"name\": \"doom\"")) {
        print("packtest: manifest did not read as expected\n");
        bad = 1;
    }

    /* 2. The pack lists as a tree: root holds bin, share and manifest.json. */
    int64_t d = fs_open("/apps/doom", FS_READ_ACCESS, 0, &st);
    int saw_bin = 0, saw_share = 0, saw_manifest = 0, count = 0;
    if (d < 0) {
        print("packtest: cannot open /apps/doom\n");
        bad = 1;
    } else {
        char name[FS_NAME_MAX];
        for (int64_t i = 0; (i = fs_list((uint32_t)d, (uint64_t)i, name, &st)) >= 0; i++) {
            count++;
            if (!strcmp(name, "bin")) saw_bin = 1;
            if (!strcmp(name, "share")) saw_share = 1;
            if (!strcmp(name, "manifest.json")) saw_manifest = 1;
        }
        fs_close((uint32_t)d);
    }
    if (!(saw_bin && saw_share && saw_manifest)) {
        rat_printf("packtest: listing incomplete (%d entries, bin=%d share=%d manifest=%d)\n",
                   count, saw_bin, saw_share, saw_manifest);
        bad = 1;
    }

    /* 3. The SoundFont reads with the right magic, and at a non-zero
          offset -- the offset-translation proof. */
    int64_t w = fs_open("/apps/doom/share/doom/TimGM6mb.sf2", FS_READ_ACCESS, 0, &st);
    if (w < 0) {
        rat_printf("packtest: cannot open the SoundFont (%ld)\n", w);
        return bad ? 5 : 2;
    }
    char magic[4] = { 0 };
    int64_t r0 = fs_read((uint32_t)w, 0, magic, 4);
    /* A SoundFont is a RIFF file whose kind, "sfbk", is at byte 8: a
       non-zero offset into the stored entry. */
    uint8_t at8[4] = { 0 };
    int64_t r8 = fs_read((uint32_t)w, 8, at8, 4);
    fs_close((uint32_t)w);
    if (r0 != 4 || memcmp(magic, "RIFF", 4) || r8 != 4 || memcmp(at8, "sfbk", 4)) {
        print("packtest: the SoundFont did not read correctly through packfs\n");
        bad = 1;
    }

    uint64_t font_size = st.size;

    /* 4. Modes from the manifest ("0755" / "0644"), with no write bit. */
    static const struct { const char *path; uint32_t mode; } want[] = {
        { "/apps/doom/bin/doom", 0555 },
        { "/apps/doom/share/doom/TimGM6mb.sf2", 0444 },
        { "/apps/doom/manifest.json", 0444 },
    };
    for (unsigned k = 0; k < sizeof(want) / sizeof(want[0]); k++) {
        if (fs_stat(want[k].path, &st) < 0 || (st.mode & 0777) != want[k].mode) {
            rat_printf("packtest: %s has mode %o, expected %o\n", want[k].path,
                       (unsigned)(st.mode & 0777), (unsigned)want[k].mode);
            bad = 1;
        }
    }

    if (bad)
        return 3;
    rat_printf("packtest: /apps/doom OK -- manifest, %d-entry listing, a %lu-byte "
               "SoundFont read at offset with correct magic, modes 0555/0444\n", count, font_size);
    return 0;
}
